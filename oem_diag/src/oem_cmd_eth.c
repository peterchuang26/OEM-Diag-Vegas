/*
 * Copyright (C) 2026
 * OEM Factory CLI - Network interface command handler
 *
 * Purpose : Show/configure network interfaces via ifconfig
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <poll.h>
#include <fcntl.h>
#include <errno.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <net/ethernet.h>
#include <common/sdk_autoconf.h>
#include <common/rt_type.h>
#include <common/rt_error.h>
#include <rtk/vlan.h>
#include <rtk/l2.h>
#include <rtk/phy.h>
#include <rtk/sds.h>
#include <diag_util.h>
#include <diag_om.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <osal/print.h>
#include <parser/oem_cparser_tree.h>
#include <oem_cmd_eth.h>
#include <common.h>

#define OEM_ETH_CMD_MAX  128
#define OEM_ETH_LINE_MAX 256

#if defined(CONFIG_SDK_RTL8382B)
#define CPU_PORT 28
#elif defined(CONFIG_SDK_RTL9310)
#define CPU_PORT 56
#endif
#define CPU_PORT_INTERFACE "eth1"

#define DBG_ETH 1
#if DBG_ETH
#define DBG_ETH_PRINT(fmt, ...) printf(fmt, ##__VA_ARGS__)
#else
#define DBG_ETH_PRINT(fmt, ...)                                                                                        \
    do {                                                                                                               \
    } while (0)
#endif

#define ETH_TYPE_BYTES       0x88, 0xB5
#define LOOP_COUNT_MAX       99999
#define PKT_SIZE_MIN         64
#define PKT_SIZE_MAX         1514
#define PKT_SIZE_DEFAULT     64
#define PKT_BUFFER_SIZE_MAX  9230              // Max jumbo frame size 9216 bytes + Ethernet header (14 bytes)
#define SEQ_OFFSET           14                // payload[0..1] = sequence number (2 bytes, big-endian)
#define SEQ_LEN              2                 // sequence number length 2 bytes, supports up to 65,535
#define PATTERN_OFFSET       16                // payload[2..] = 0xA5 pattern
#define RX_RECEV_BUFFER_SIZE (4 * 1024 * 1024) // 4 MB
#define RX_DRAIN_TIMEOUT_MS                                                                                            \
    200 // TX complete, wait for remaining RX timeout (stop if no new packets after RX_DRAIN_TIMEOUT_MS)
#define TX_POLL_TIMEOUT_MS 10 // 10ms TX poll timeout
#define STALL_TIMEOUT_MS   50 // in-flight packets but no RX for 50ms → consider packet loss stopped
#define TX_WINDOW          64 // sliding window: up to 64 packets in-flight
#define TX_BATCH           8  // each poll cycle, send up to 8 packets

#define OEM_MAX_PORT 64

#define OEM_SNAKE_TEST_VLAN_INDEX         0
#define OEM_SNAKE_TEST_VLAN_INDEX_REVERSE 3

#define OEM_WAIT_PORT_MAX_TIMEOUT_MS 10000 // 10000ms for port state change

#define OEM_SOCK_MODE_BLOCKING            0 // Blocking mode
#define OEM_SOCK_MODE_NONBLOCKING         1 // Non-blocking mode
#define OEM_SOCK_MODE_NONBLOCKING_TIMEOUT 0 // No timeout for non-blocking mode, return immediately if no data available
#define OEM_SOCK_MODE_BLOCKING_TIMEOUT    2 // Blocking mode timeout 2s

volatile sig_atomic_t oem_eth_stop_flag = 0;
static void sigint_handler(int signum) { oem_eth_stop_flag = 1; }
int get_oem_eth_stop_flag(void) { return oem_eth_stop_flag; }

typedef enum {
    OEM_SNAKE_PORT_CLEANUP_RESTORE = 0,
    OEM_SNAKE_PORT_CLEANUP_DISABLE_ALL = 1,
} oem_snake_port_cleanup_mode_t;

/* Default cleanup mode: restore original port states.
 * Switch to OEM_SNAKE_PORT_CLEANUP_DISABLE_ALL for aggressive post-test cleanup. */
#define OEM_SNAKE_PORT_CLEANUP_MODE OEM_SNAKE_PORT_CLEANUP_RESTORE

#define DEST_MAC_BYTES 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
#define SRC_MAC_BYTES  0x00, 0x11, 0x22, 0x33, 0x44, 0x55
static unsigned char DEST_MAC[6] = {DEST_MAC_BYTES};

typedef struct oem_sfp_sds_map_s {
    uint32 mac_port;
    uint32 sds_id;
} oem_sfp_sds_map_t;

/* SFP(SerDes) mapping table: MAC port -> SerDes ID. */
static const oem_sfp_sds_map_t g_oem_sfp_sds_map[] = {
    {52, 10}, // MACID 52 -> SerDes ID 10
    {53, 11}, // MACID 53 -> SerDes ID 11
};

/* =========================================================================
 * Snake VLAN configuration
 * ========================================================================= */
#if defined(CONFIG_SDK_RTL8382B)
/* Config: 24 port + 2 WAN port , CPU_PORT mode
 *    CPU Port -[Vlan]- P0 -[wire]- P1 -[Vlan]- ... -[wire]- P25 -[Vlan]-  CPU Port
 */
static const oem_snake_segment_t _snake_cpu_segs[] = {
    {.port_a = CPU_PORT, .port_b = 0, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 100},
    {.port_a = 0, .port_b = 1, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 1, .port_b = 2, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 101},
    {.port_a = 2, .port_b = 3, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 3, .port_b = 4, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 102},
    {.port_a = 4, .port_b = 5, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 5, .port_b = 6, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 103},
    {.port_a = 6, .port_b = 7, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 7, .port_b = 8, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 104},
    {.port_a = 8, .port_b = 9, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 9, .port_b = 10, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 105},
    {.port_a = 10, .port_b = 11, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 11, .port_b = 12, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 106},
    {.port_a = 12, .port_b = 13, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 13, .port_b = 14, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 107},
    {.port_a = 14, .port_b = 15, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 15, .port_b = 16, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 108},
    {.port_a = 16, .port_b = 17, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 17, .port_b = 18, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 109},
    {.port_a = 18, .port_b = 19, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 19, .port_b = 20, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 110},
    {.port_a = 20, .port_b = 21, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 21, .port_b = 22, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 111},
    {.port_a = 22, .port_b = 23, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 23, .port_b = 24, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 112},
    {.port_a = 24, .port_b = 25, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0}, // WAN Port
    {.port_a = 25, .port_b = CPU_PORT, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 113},

};
#elif defined(CONFIG_SDK_RTL9310)
/* Config: 48 ports + 2 SFP port, CPU_PORT mode
 *   CPU Port -[Vlan]- P0 - [wire]- P1 -[Vlan]- P2 -[wire]- P3
 *            -[Vlan]- P4 - [wire]- P5 -[Vlan]- P6 -[wire]- P7
 *              ...
 *            -[Vlan]- P52- [wire]- P53-[Vlan]- CPU Port
 */
/* Base on HW limitation, the mac port is not sequential */
static const oem_snake_segment_t _snake_cpu_segs[] = {
    {.port_a = CPU_PORT, .port_b = 0, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 100},
    {.port_a = 0, .port_b = 1, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 1, .port_b = 2, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 101},
    {.port_a = 2, .port_b = 3, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 3, .port_b = 4, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 102},
    {.port_a = 4, .port_b = 5, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 5, .port_b = 6, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 103},
    {.port_a = 6, .port_b = 7, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 7, .port_b = 8, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 104},
    {.port_a = 8, .port_b = 9, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 9, .port_b = 10, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 105},
    {.port_a = 10, .port_b = 11, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 11, .port_b = 12, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 106},
    {.port_a = 12, .port_b = 13, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 13, .port_b = 14, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 107},
    {.port_a = 14, .port_b = 15, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 15, .port_b = 16, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 108},
    {.port_a = 16, .port_b = 17, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 17, .port_b = 18, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 109},
    {.port_a = 18, .port_b = 19, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 19, .port_b = 20, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 110},
    {.port_a = 20, .port_b = 21, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 21, .port_b = 22, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 111},
    {.port_a = 22, .port_b = 23, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 23, .port_b = 24, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 112},
    {.port_a = 24, .port_b = 25, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 25, .port_b = 26, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 113},
    {.port_a = 26, .port_b = 27, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 27, .port_b = 28, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 114},
    {.port_a = 28, .port_b = 29, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 29, .port_b = 30, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 115},
    {.port_a = 30, .port_b = 31, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 31, .port_b = 32, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 116},
    {.port_a = 32, .port_b = 33, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 33, .port_b = 36, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 117},
    {.port_a = 36, .port_b = 37, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 37, .port_b = 40, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 118},
    {.port_a = 40, .port_b = 41, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 41, .port_b = 44, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 119},
    {.port_a = 44, .port_b = 45, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 45, .port_b = 48, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 120},
    {.port_a = 48, .port_b = 49, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 49, .port_b = 50, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 121},
    {.port_a = 50, .port_b = 51, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 51, .port_b = 42, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 122},
    {.port_a = 42, .port_b = 43, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 43, .port_b = 46, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 123},
    {.port_a = 46, .port_b = 47, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 47, .port_b = 52, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 124},
    {.port_a = 52, .port_b = 53, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0}, // SFP Port
    {.port_a = 53, .port_b = CPU_PORT, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 125},

};
#endif

/* Config: 10 ports, EXTERNAL mode
 *   Ext -[wire]- P0 -[Vlan]- P1 -[wire]- P2 -[Vlan]- P3 -[wire]- P4
 *               -[Vlan]- P5 -[wire]- P6 -[Vlan]- P7 -[wire]- P8
 *               -[Vlan]- P9 -[wire]- Ext
 *
 * WIRE segments at both ends represent the external cable connection;
 * no VLAN programming is needed for them.
 */
static const oem_snake_segment_t _snake_10p_ext_segs[] = {
    {.port_a = 0, .port_b = 1, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 300},
    {.port_a = 1, .port_b = 2, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 2, .port_b = 3, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 301},
    {.port_a = 3, .port_b = 4, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 4, .port_b = 5, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 302},
    {.port_a = 5, .port_b = 6, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 6, .port_b = 7, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 303},
    {.port_a = 7, .port_b = 8, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 8, .port_b = 9, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 304},
};

/* Config: 4 ports CPU_PORT mode
 *   CPU Port -[Vlan]- P0 -[wire]- P1 -[Vlan]- P2 -[wire]- P3 -[Vlan]- CPU Port
 */
static const oem_snake_segment_t _snake_4p_cpu_segs[] = {
    {.port_a = CPU_PORT, .port_b = 0, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 1000},
    {.port_a = 0, .port_b = 1, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 1, .port_b = 2, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 1001},
    {.port_a = 2, .port_b = 3, .link_type = OEM_SNAKE_LINK_WIRE, .vlan_id = 0},
    {.port_a = 3, .port_b = CPU_PORT, .link_type = OEM_SNAKE_LINK_VLAN, .vlan_id = 1002},
};

/* Reverse-direction segment buffer — populated at runtime by
 * oem_snake_build_reverse_config() before each bidirectional test run.   */
static oem_snake_segment_t _snake_reverse_segs[OEM_SNAKE_MAX_SEGMENTS];

/* -------------------------------------------------------------------------
 * Global config set
 * ------------------------------------------------------------------------- */
static oem_snake_config_set_t g_snake_configs = {
    .config_count = 4,
    .current_index = -1,
    .configs =
        {
            {
                .name = "snake_cpu",
                .mode = OEM_SNAKE_MODE_CPU_PORT,
                .segment_count = ARRAY_SIZE(_snake_cpu_segs),
                .segments = _snake_cpu_segs,
                .is_applied = 0,
            },
            {
                .name = "snake_ext",
                .mode = OEM_SNAKE_MODE_EXTERNAL,
                .segment_count = ARRAY_SIZE(_snake_10p_ext_segs),
                .segments = _snake_10p_ext_segs,
                .is_applied = 0,
            },
            {
                .name = "snake_4p_cpu_mode",
                .mode = OEM_SNAKE_MODE_CPU_PORT,
                .segment_count = ARRAY_SIZE(_snake_4p_cpu_segs),
                .segments = _snake_4p_cpu_segs,
                .is_applied = 0,
            },
            {
                /* Slot OEM_SNAKE_TEST_VLAN_INDEX_REVERSE (3).
                 * segment_count=0 until oem_snake_build_reverse_config() is called. */
                .name = "snake_cpu_reverse",
                .mode = OEM_SNAKE_MODE_CPU_PORT,
                .segment_count = 0,
                .segments = _snake_reverse_segs,
                .is_applied = 0,
            },
        },
};

/* =========================================================================
 * Internal helpers
 * ========================================================================= */

/* Helper: validate interface name (prevent command injection) */
static int oem_eth_validate_ifname(const char *ifname)
{
    int i;

    if (NULL == ifname || '\0' == ifname[0])
        return OEM_ERR_FAIL;
    if (strlen(ifname) > 15) /* IFNAMSIZ - 1 */
        return OEM_ERR_FAIL;
    for (i = 0; ifname[i] != '\0'; i++) {
        char c = ifname[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-' ||
              c == '_'))
            return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}

/* Helper: validate IP/netmask format (basic check) */
static int oem_eth_validate_ip(const char *ip)
{
    int dots = 0;
    int i;

    if (NULL == ip || '\0' == ip[0])
        return OEM_ERR_FAIL;
    if (strlen(ip) > 15) /* max "255.255.255.255" */
        return OEM_ERR_FAIL;
    for (i = 0; ip[i] != '\0'; i++) {
        char c = ip[i];
        if (c == '.')
            dots++;
        else if (c < '0' || c > '9')
            return OEM_ERR_FAIL;
    }
    return (3 == dots) ? OEM_ERR_OK : OEM_ERR_FAIL;
}

/* Collect every unique port that appears in any VLAN segment of *config*.
 * Returns the count of ports written into out_ports[]. */
static uint32 _snake_collect_vlan_ports(const oem_snake_config_t *config, uint32 *out_ports, uint32 max_ports)
{
    uint32 i, j, count = 0;
    uint32 port;

    for (i = 0; i < config->segment_count; i++) {
        if (config->segments[i].link_type != OEM_SNAKE_LINK_VLAN)
            continue;

        port = config->segments[i].port_a;
        for (j = 0; j < count; j++)
            if (out_ports[j] == port)
                break;
        if (j == count && count < max_ports)
            out_ports[count++] = port;

        port = config->segments[i].port_b;
        for (j = 0; j < count; j++)
            if (out_ports[j] == port)
                break;
        if (j == count && count < max_ports)
            out_ports[count++] = port;
    }
    return count;
}

/* Collect every unique port that appears in any segment (VLAN/WIRE). */
static uint32 _snake_collect_all_ports(const oem_snake_config_t *config, uint32 *out_ports, uint32 max_ports)
{
    uint32 i, j, count = 0;
    uint32 port;

    for (i = 0; i < config->segment_count; i++) {
        port = config->segments[i].port_a;
        for (j = 0; j < count; j++)
            if (out_ports[j] == port)
                break;
        if (j == count && count < max_ports)
            out_ports[count++] = port;

        port = config->segments[i].port_b;
        for (j = 0; j < count; j++)
            if (out_ports[j] == port)
                break;
        if (j == count && count < max_ports)
            out_ports[count++] = port;
    }

    return count;
}

static int _snake_lookup_sfp_sds_id(uint32 mac_port, uint32 *sds_id)
{
    uint32 i;

    if (NULL == sds_id)
        return OEM_ERR_FAIL;

    for (i = 0; i < ARRAY_SIZE(g_oem_sfp_sds_map); i++) {
        if (g_oem_sfp_sds_map[i].mac_port == mac_port) {
            *sds_id = g_oem_sfp_sds_map[i].sds_id;
            return OEM_ERR_OK;
        }
    }

    return OEM_ERR_FAIL;
}

static int _snake_port_is_sfp(uint32 mac_port)
{
    uint32 i;

    for (i = 0; i < ARRAY_SIZE(g_oem_sfp_sds_map); i++) {
        if (g_oem_sfp_sds_map[i].mac_port == mac_port)
            return 1;
    }

    return 0;
}

static int _snake_sds_status_is_up(const rtk_sds_linkSts_t *info)
{
    uint32 ch;

    if (NULL == info)
        return 0;

    if (info->sts || info->sts1)
        return 1;

    for (ch = 0; ch < RTK_SDS_EXT_CHANNEL_MAX; ch++) {
        if (info->sts_ch_ext[ch])
            return 1;
    }

    return 0;
}

static int port_is_link_up(uint32 port)
{
    uint32 i;
    rtk_port_linkStatus_t macLinkSts;
    rtk_port_linkStatus_t phyLinkSts;
    rtk_sds_linkSts_t sdsInfo;
    rtk_port_media_t media;
    uint32 sds_id;
    int sds_up = 0;
    int32 ret;
    rtk_enable_t enabled = 0;

    /* Check port is link up procedure:
     * 1. Check admin state is enable.
     * 2. Check Physical link status is up.
     * 2-1. If media is copper, check PHY link status is up.
     * 2-2. If media is fiber, check SerDes link status is up
     * 3. Check MAC link status is up.
    */

    /* Check admin state */
    ret = rtk_port_adminEnable_get(OEM_MAC_UNIT, (rtk_port_t)port, &enabled);
    if (RT_ERR_OK != ret) {
        printf("Error: rtk_port_adminEnable_get(port=%u) failed: 0x%x\n", port, ret);
        return OEM_ERR_FAIL;
    }

    if (!enabled) {
        printf("Error: port=%u admin state is disabled\n", port);
        return OEM_ERR_FAIL;
    }

    /* Note: rtk_port_linkMedia_get describe that ignoring media type if link status is down.
    *       so we can not use rtk_port_linkMedia_get to check media type when status is link down.
    *       change to use _snake_port_is_sfp to check media type
    */
    media = _snake_port_is_sfp(port) ? PORT_MEDIA_FIBER : PORT_MEDIA_COPPER;

    /* Check physical link status */
    switch (media) {
        case PORT_MEDIA_COPPER:
            /* Note: read phy page 0 register 1 bit 2 to get phy link status*/
            ret = rtk_phy_port_linkStatus_get(OEM_MAC_UNIT, (rtk_port_t)port, &phyLinkSts);
            if (RT_ERR_OK != ret) {
                printf("Error: rtk_phy_port_linkStatus_get(port=%u) failed: 0x%x\n", port, ret);
                return OEM_ERR_FAIL;
            }
            break;

        case PORT_MEDIA_FIBER:
            if (OEM_ERR_OK != _snake_lookup_sfp_sds_id(port, &sds_id)) {
                printf("Error: no SFP SerDes map for MAC port %u\n", port);
                return OEM_ERR_FAIL;
            }
            ret = rtk_sds_linkSts_get(OEM_MAC_UNIT, sds_id, &sdsInfo);
            if (RT_ERR_OK != ret) {
                printf("Error: rtk_sds_linkSts_get(sds=%u, port=%u) failed: 0x%x\n", sds_id, port, ret);
                return OEM_ERR_FAIL;
            }

            DBG_ETH_PRINT("port=%u sds=%u raw sts=0x%x sts1=0x%x latch=0x%x latch1=0x%x\n", port, sds_id, sdsInfo.sts,
                      sdsInfo.sts1, sdsInfo.latch_sts, sdsInfo.latch_sts1);
            for (i = 0; i < RTK_SDS_EXT_CHANNEL_MAX; i++) {
                DBG_ETH_PRINT("port=%u sds=%u ext[%u]=0x%x latch_ext[%u]=0x%x\n", port, sds_id, i, sdsInfo.sts_ch_ext[i], i,
                          sdsInfo.latch_sts_ext[i]);
            }

            sds_up = _snake_sds_status_is_up(&sdsInfo);
            if (!sds_up) {
                printf("Error: port=%u sds=%u link is down\n", port, sds_id);
                return OEM_ERR_FAIL;
            }
            break;

        default:
            printf("Error: port %u media=%d unsupported for snake link check\n", port, media);
            return OEM_ERR_FAIL;
    }

    /* Check MAC link status */
    /* Note: rtk_port_linkMedia_get read MAC_LINK_STS register */
    ret = rtk_port_linkMedia_get(OEM_MAC_UNIT, (rtk_port_t)port, &macLinkSts, &media);
    if (RT_ERR_OK != ret) {
        printf("Error: rtk_port_linkMedia_get(port=%u) failed: 0x%x\n", port, ret);
        return OEM_ERR_FAIL;
    }

    if (PORT_LINKDOWN == macLinkSts) {
        printf("Error: port=%u mac link is down\n", port);
        return OEM_ERR_FAIL;
    } else if (PORT_LINKUP == macLinkSts) {
        DBG_ETH_PRINT("port=%u media=%s mac=%s\n", port, (media == PORT_MEDIA_COPPER) ? "COPPER" : "FIBER",
                  (PORT_LINKDOWN == macLinkSts) ? "DOWN" : "UP");
    }
    return OEM_ERR_OK;
}

static int oem_snake_wait_ports_link_up(uint64 port_mask, uint32 timeout_ms)
{
    uint32 elapsed_ms = 0;
    uint32 port;
    uint32 down_count;
    uint64 port_mask_not_linkup = 0;

    while (elapsed_ms < timeout_ms) {
        down_count = 0;

        for (port = 0; port < OEM_MAX_PORT; port++) {
            if (!((port_mask >> port) & 0x1ULL))
                continue;
            if (port == CPU_PORT)
                continue;

            if (OEM_ERR_OK != port_is_link_up(port))
                down_count++;
        }

        if (down_count == 0)
            return OEM_ERR_OK;

        usleep(1000 * 1000);
        elapsed_ms += 1000;
    }

    printf("Error: some snake ports are still link-down after %u ms: \n", timeout_ms);
    for (port = 0; port < OEM_MAX_PORT; port++) {
        if (!((port_mask >> port) & 0x1ULL))
            continue;
        if (port == CPU_PORT)
            continue;

        if (OEM_ERR_OK != port_is_link_up(port)) {
            port_mask_not_linkup |= (1ULL << port);
        }
    }
    if (port_mask_not_linkup) {
        DBG_ETH_PRINT("port mask not link-up: 0x%016llx\n", port_mask_not_linkup);
        return OEM_ERR_FAIL;
    } else {
        return OEM_ERR_OK;
    }
}

static int oem_snake_collect_setup_ports(uint32 config_index, uint32 *config_ports, uint32 max_ports,
                                         uint32 *port_count, uint64 *snake_port_mask)
{
    uint32 port;
    uint32 i;
    const oem_snake_config_t *config;

    if (NULL == config_ports || NULL == port_count || NULL == snake_port_mask)
        return OEM_ERR_FAIL;

    if (config_index >= g_snake_configs.config_count) {
        printf("Error: config index %u out of range\n", config_index);
        return OEM_ERR_FAIL;
    }

    *snake_port_mask = 0;
    config = &g_snake_configs.configs[config_index];
    *port_count = _snake_collect_all_ports(config, config_ports, max_ports);
    for (i = 0; i < *port_count; i++) {
        port = config_ports[i];
        if (port >= OEM_MAX_PORT) {
            printf("Error: port %u for bitmask (>=%u) is invalid\n", port, OEM_MAX_PORT);
            return OEM_ERR_FAIL;
        }
        *snake_port_mask |= (1ULL << port);
    }

    return OEM_ERR_OK;
}

static int oem_snake_ports_prepare(uint64 snake_port_mask, const uint32 *config_ports, uint32 port_count,
                                   uint64 *changed_enable_mask)
{
    uint32 i;
    uint32 port;
    int32 ret;
    rtk_enable_t enabled;

    if (NULL == config_ports || NULL == changed_enable_mask)
        return OEM_ERR_FAIL;

    *changed_enable_mask = 0;

    for (i = 0; i < port_count; i++) {
        port = config_ports[i];
        if (port >= OEM_MAX_PORT) {
            printf("Error: port %u for bitmask (>=%u) is invalid\n", port, OEM_MAX_PORT);
            return OEM_ERR_FAIL;
        }

        /* Enable port admin status */
        ret = rtk_port_adminEnable_get(OEM_MAC_UNIT, (rtk_port_t)port, &enabled);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_port_adminEnable_get(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }

        if (enabled != ENABLED) {
            ret = rtk_port_adminEnable_set(OEM_MAC_UNIT, (rtk_port_t)port, ENABLED);
            if (RT_ERR_OK != ret) {
                printf("Error: rtk_port_adminEnable_set(port=%u, enable) failed: 0x%x\n", port, ret);
                return OEM_ERR_FAIL;
            }
            *changed_enable_mask |= (1ULL << port);
        }
    }

    /* Give PHY/autoneg time to settle before starting packet test. */
    DBG_ETH_PRINT("[DEBUG] Waiting up to %u ms for snake ports to link-up...\n", OEM_WAIT_PORT_MAX_TIMEOUT_MS);
    if (OEM_ERR_OK != oem_snake_wait_ports_link_up(snake_port_mask, OEM_WAIT_PORT_MAX_TIMEOUT_MS))
        return OEM_ERR_FAIL;

    return OEM_ERR_OK;
}

static int oem_snake_setup(uint32 config_index, uint64 *snake_port_mask)
{
    uint32 i;
    uint32 port_count;
    uint32 config_ports[OEM_SNAKE_MAX_SEGMENTS * 2];
    int32 ret;
    const oem_snake_config_t *config;

    if (NULL == snake_port_mask)
        return OEM_ERR_FAIL;

    if (config_index >= g_snake_configs.config_count) {
        printf("Error: config index %u out of range\n", config_index);
        return OEM_ERR_FAIL;
    }

    ret = oem_snake_collect_setup_ports(config_index, config_ports, ARRAY_SIZE(config_ports), &port_count,
                                        snake_port_mask);
    if (OEM_ERR_OK != ret)
        return OEM_ERR_FAIL;

    config = &g_snake_configs.configs[config_index];

    printf("Snake setup config[%u]=%s, ports:", config_index, config->name);
    for (i = 0; i < port_count; i++)
        printf(" %u", config_ports[i]);
    printf("\n");
    printf("Snake setup mask: 0x%016llx\n", (unsigned long long)*snake_port_mask);

    ret = oem_snake_config_set_apply(&g_snake_configs, config_index);
    if (OEM_ERR_OK != ret) {
        printf("Error: failed to apply snake VLAN config index %u\n", config_index);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

static int oem_snake_cleanup_ports(uint64 snake_port_mask, uint64 changed_enable_mask)
{
    uint32 port;
    uint64 mask;
    int32 ret;

    if (OEM_SNAKE_PORT_CLEANUP_MODE == OEM_SNAKE_PORT_CLEANUP_DISABLE_ALL)
        mask = snake_port_mask;
    else
        mask = changed_enable_mask;

    for (port = 0; port < OEM_MAX_PORT; port++) {
        if (!((mask >> port) & 0x1ULL))
            continue;

        ret = rtk_port_adminEnable_set(OEM_MAC_UNIT, (rtk_port_t)port, DISABLED);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_port_adminEnable_set(port=%u, disable) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }
    }
    return OEM_ERR_OK;
}

static int oem_snake_teardown_config(void)
{
    if (g_snake_configs.current_index >= 0) {
        if (OEM_ERR_OK != oem_snake_config_set_remove_current(&g_snake_configs)) {
            printf("Error: failed to remove active snake VLAN config\n");
            return OEM_ERR_FAIL;
        }
    }
    return OEM_ERR_OK;
}

static int oem_snake_finalize_ports(uint64 snake_port_mask, uint64 changed_enable_mask)
{
    return oem_snake_cleanup_ports(snake_port_mask, changed_enable_mask);
}

/*
 * oem_snake_build_reverse_config
 *
 * Populate g_snake_configs.configs[rev_index] from configs[fwd_index] by:
 *   - reversing the segment order
 *   - swapping port_a and port_b in every segment
 *
 * Effect on CPU_PORT PVID (CPU-port mode chains):
 *   Forward config: last VLAN segment sets CPU_PORT PVID → packet enters
 *     the chain at the far end (PN direction).
 *   Reverse config: last VLAN segment sets CPU_PORT PVID to the first
 *     forward VLAN → packet enters the chain at P0 direction.
 * Together the two passes cover every port in both TX and RX.
 *
 * The result is written into the pre-allocated _snake_reverse_segs[] buffer
 * already pointed to by configs[rev_index].segments.
 */
static void oem_snake_build_reverse_config(uint32 fwd_index, uint32 rev_index)
{
    oem_snake_config_t *fwd = &g_snake_configs.configs[fwd_index];
    oem_snake_config_t *rev = &g_snake_configs.configs[rev_index];
    uint32 i, seg_count;

    seg_count = fwd->segment_count;
    for (i = 0; i < seg_count; i++) {
        uint32 src = seg_count - 1 - i;
        _snake_reverse_segs[i].link_type = fwd->segments[src].link_type;
        _snake_reverse_segs[i].vlan_id = fwd->segments[src].vlan_id;
        _snake_reverse_segs[i].port_a = fwd->segments[src].port_b;
        _snake_reverse_segs[i].port_b = fwd->segments[src].port_a;
    }

    snprintf(rev->name, sizeof(rev->name), "%.24s_rev", fwd->name);
    rev->mode = fwd->mode;
    rev->segment_count = seg_count;
    rev->segments = _snake_reverse_segs;
    rev->is_applied = 0;
}

void oem_hexdump(const char *label, const unsigned char *data, int len)
{
    int i;
    printf("[%s] %d bytes:\n", label, len);
    for (i = 0; i < len; i++) {
        printf("%02x ", data[i]);
        if ((i + 1) % 16 == 0)
            printf("\n");
    }
    if (i % 16 != 0)
        printf("\n");
}

static int handle_rx(const unsigned char *buf, int recv_len, const struct sockaddr_ll *rx_addr, int *rx_count,
                     int *rx_unique, int *rx_seq_min, int *rx_seq_max, int *rx_dup, int *rx_ooo, int *rx_last_seq,
                     unsigned char *seen, int max_seq)
{

    /* Ignore TX loopback packets */
    if (rx_addr->sll_pkttype == PACKET_OUTGOING) {
        DBG_ETH_PRINT("RX #%d: TX loopback packet ignored (len=%d)\n", *rx_count, recv_len);
        return 0;
    }

    if (memcmp(buf, DEST_MAC, 6) == 0) {
        int seq = ((int)buf[SEQ_OFFSET] << 8) | (int)buf[SEQ_OFFSET + 1];
        (*rx_count)++;

        DBG_ETH_PRINT("RX #%d: seq=%d len=%d type=%d\n", *rx_count, seq, recv_len, rx_addr->sll_pkttype);

#if DBG_ETH
        oem_hexdump("RX packet", buf, recv_len);
#endif

        /* bitmap tracking: detect all duplicates (including non-consecutive) */
        if (seq >= 0 && seq < max_seq) {
            if (seen[seq])
                (*rx_dup)++;
            else
                (*rx_unique)++;
            seen[seq]++;
        }

        /* Sequence range and out-of-order analysis */
        if (*rx_seq_min < 0 || seq < *rx_seq_min)
            *rx_seq_min = seq;
        if (seq > *rx_seq_max)
            *rx_seq_max = seq;
        if (*rx_last_seq >= 0 && seq < *rx_last_seq)
            (*rx_ooo)++; // count out-of-order packets
        *rx_last_seq = seq;
        return 1;
    }
    return 0;
}

static int oem_eth_validate_lpk_args(uint32 pkt_size, uint32 loop_count)
{
    if (loop_count < 1 || loop_count > LOOP_COUNT_MAX) {
        printf("Error: loop count %u out of range (1-%d)\n", loop_count, LOOP_COUNT_MAX);
        return OEM_ERR_FAIL;
    }

    if (pkt_size < PKT_SIZE_MIN || pkt_size > PKT_SIZE_MAX) {
        printf("Error: packet size %u out of range (%d-%d)\n", pkt_size, PKT_SIZE_MIN, PKT_SIZE_MAX);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

static void oem_eth_packet_init_template(unsigned char *tx_buf, uint32 pkt_size, unsigned char pattern)
{
    int idx;
    static const unsigned char header[] = {DEST_MAC_BYTES, SRC_MAC_BYTES, ETH_TYPE_BYTES};

    memset(tx_buf, 0, pkt_size);
    memcpy(tx_buf, header, sizeof(header));

    for (idx = PATTERN_OFFSET; idx < (int)pkt_size; idx++)
        tx_buf[idx] = pattern;
}

static void oem_eth_packet_set_seq(unsigned char *tx_buf, uint32 seq)
{
    tx_buf[SEQ_OFFSET] = (unsigned char)((seq >> 8) & 0xFF);
    tx_buf[SEQ_OFFSET + 1] = (unsigned char)(seq & 0xFF);
}

static int oem_eth_rawsock_init(int *sock_ptr, struct sockaddr_ll *addr, int nonblock, int timeout_sec)
{
    int flags;
    int rcvbuf = RX_RECEV_BUFFER_SIZE;
    int sock = -1;
    struct timeval tv;
    struct sockaddr_ll bind_addr;

    if (NULL == sock_ptr || NULL == addr)
        return OEM_ERR_FAIL;

    sock = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (sock < 0) {
        printf("Error: cannot create raw socket\n");
        return OEM_ERR_FAIL;
    }

    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, &rcvbuf, sizeof(rcvbuf));

    /* Set receive timeout*/
    if (timeout_sec > 0) {
        tv.tv_sec = timeout_sec;
        tv.tv_usec = 0;
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }

    if (nonblock) {
        flags = fcntl(sock, F_GETFL, 0);
        if (flags < 0 || fcntl(sock, F_SETFL, flags | O_NONBLOCK) < 0) {
            printf("Error: cannot set non-blocking mode\n");
            close(sock);
            return OEM_ERR_FAIL;
        }
    }

    memset(addr, 0, sizeof(*addr));
    addr->sll_ifindex = if_nametoindex(CPU_PORT_INTERFACE);
    if (addr->sll_ifindex == 0) {
        printf("Error: cannot find interface index for %s\n", CPU_PORT_INTERFACE);
        close(sock);
        return OEM_ERR_FAIL;
    }
    addr->sll_halen = ETH_ALEN;
    memcpy(addr->sll_addr, DEST_MAC, ETH_ALEN);

    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sll_family = AF_PACKET;
    bind_addr.sll_protocol = htons(ETH_P_ALL);
    bind_addr.sll_ifindex = addr->sll_ifindex;
    if (bind(sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
        printf("Error: cannot bind raw socket to interface %s\n", CPU_PORT_INTERFACE);
        close(sock);
        return OEM_ERR_FAIL;
    }

    *sock_ptr = sock;
    return OEM_ERR_OK;
}

static int oem_eth_send_recv_verify_once(int sock, struct sockaddr_ll *addr, const unsigned char *tx_buf,
                                         unsigned char *rx_buf, uint32 pkt_size)
{
    int recv_len;
    struct sockaddr_ll rx_addr;
    socklen_t rx_addr_len;

    if (sendto(sock, tx_buf, pkt_size, 0, (struct sockaddr *)addr, sizeof(*addr)) < 0) {
        printf("Error: failed to send packet\n");
        return OEM_ERR_FAIL;
    }

#if DBG_ETH
    oem_hexdump("TX packet", tx_buf, pkt_size);
#endif

    /* Loop until we receive our own test packet (DEST_MAC match, not TX loopback).
     * The socket has SO_RCVTIMEO set, so recvfrom will eventually return EAGAIN/ETIMEDOUT. */
    while (1) {
        if (get_oem_eth_stop_flag()) {
            printf("Stop from interrupt signal\n");
            return OEM_ERR_FAIL;
        }

        rx_addr_len = sizeof(rx_addr);
        recv_len = recvfrom(sock, rx_buf, PKT_BUFFER_SIZE_MAX, 0, (struct sockaddr *)&rx_addr, &rx_addr_len);
        if (recv_len < 0) {
            printf("Error: failed to receive packet (timeout or error)\n");
            return OEM_ERR_FAIL;
        }

        /* Skip TX loopback */
        if (rx_addr.sll_pkttype == PACKET_OUTGOING) {
            DBG_ETH_PRINT("Warning: RX: TX loopback packet ignored (len=%d)\n", recv_len);
#if DBG_ETH
            oem_hexdump("RX loopback packet", rx_buf, recv_len);
#endif
            continue;
        }

        /* Skip packets that are not our test packet */
        if (recv_len < (int)ETH_ALEN || memcmp(rx_buf, DEST_MAC, ETH_ALEN) != 0) {
            DBG_ETH_PRINT("Warning: RX: non-test packet ignored (len=%d)\n", recv_len);
#if DBG_ETH
            oem_hexdump("RX non-test packet", rx_buf, recv_len);
#endif
            continue;
        }

#if DBG_ETH
        oem_hexdump("RX packet", rx_buf, recv_len);
#endif

        break;
    }

    if (recv_len != (int)pkt_size) {
        printf("Error: packet length mismatch, expected %u, got %d\n", pkt_size, recv_len);
        return OEM_ERR_FAIL;
    }

    if (memcmp(tx_buf, rx_buf, pkt_size) != 0) {
        printf("Error: packet not match\n");
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * oem_snake_do_burst_internal
 *
 * Run one burst TX/RX verification pass on an already-configured snake chain.
 *   sock   – non-blocking raw socket, bound to CPU_PORT_INTERFACE
 *   addr   – destination sockaddr_ll (filled by oem_eth_rawsock_init)
 *   tx_buf – packet template (header + pattern, size = pkt_size)
 *   rx_buf – scratch buffer for recvfrom (must be >= PKT_BUFFER_SIZE_MAX)
 *   seen   – caller-allocated byte array [loop_count]; zeroed here
 *
 * Returns OEM_ERR_OK if every packet was received exactly once.
 */
static int oem_snake_do_burst_internal(int sock, struct sockaddr_ll *addr, unsigned char *tx_buf, unsigned char *rx_buf,
                                       uint32 pkt_size, uint32 loop_count, unsigned char *seen)
{
    struct sockaddr_ll rx_addr;
    socklen_t rx_addr_len;
    struct timeval last_rx_tv, now_tv;
    struct pollfd pfd;
    int timeout_ms;
    int pkt_seq = 0;
    int in_flight;
    int tx_done = 0, rx_count = 0, rx_unique = 0;
    int recv_len;
    uint32 elapsed_ms, stall_detected = 0;
    int rx_seq_min = -1, rx_seq_max = -1;
    int rx_dup = 0, rx_ooo = 0;
    int rx_last_seq = -1;
    int batch = 0;
    int tx_complete = 0;
    int poll_ret;

    memset(seen, 0, loop_count);

    DBG_ETH_PRINT("Sending %d packets of size %d bytes on %s\n", loop_count, pkt_size, CPU_PORT_INTERFACE);

    gettimeofday(&last_rx_tv, NULL);
    pfd.fd = sock;

    while (1) {
        if (get_oem_eth_stop_flag()) {
            printf("Stop from interrupt signal\n");
            return OEM_ERR_FAIL;
        }
        in_flight = tx_done - rx_count;
        pfd.events = POLLIN;
        if (tx_done < (int)loop_count && in_flight < TX_WINDOW)
            pfd.events |= POLLOUT;

        timeout_ms = (tx_done < (int)loop_count) ? TX_POLL_TIMEOUT_MS : RX_DRAIN_TIMEOUT_MS;

        poll_ret = poll(&pfd, 1, timeout_ms);
        if (poll_ret < 0) {
            printf("Error: poll() failed\n");
            return OEM_ERR_FAIL;
        }

        if (poll_ret == 0) {
            gettimeofday(&now_tv, NULL);
            if (tx_done >= (int)loop_count) {
                printf("RX drain timeout reached\n");
                break;
            }
            if (tx_done > 0 && (tx_done - rx_count) > 0) {
                elapsed_ms = (now_tv.tv_sec - last_rx_tv.tv_sec) * 1000 + (now_tv.tv_usec - last_rx_tv.tv_usec) / 1000;
                if (elapsed_ms > STALL_TIMEOUT_MS) {
                    printf("Stall detected: %d packets in flight for %d ms\n", tx_done - rx_count, elapsed_ms);
                    stall_detected = 1;
                    break;
                }
            }
        }

        if (pfd.revents & POLLIN) {
            while (1) {
                rx_addr_len = sizeof(rx_addr);
                recv_len = recvfrom(sock, rx_buf, PKT_BUFFER_SIZE_MAX, MSG_DONTWAIT, (struct sockaddr *)&rx_addr,
                                    &rx_addr_len);
                if (recv_len <= 0)
                    break;

                if (handle_rx(rx_buf, recv_len, &rx_addr, &rx_count, &rx_unique, &rx_seq_min, &rx_seq_max, &rx_dup,
                              &rx_ooo, &rx_last_seq, seen, loop_count)) {
                    gettimeofday(&last_rx_tv, NULL);
                }
            }
            if (tx_done >= (int)loop_count && rx_unique >= (int)loop_count)
                break;
        }

        in_flight = tx_done - rx_count;
        if ((pfd.revents & POLLOUT) && tx_done < (int)loop_count && in_flight < TX_WINDOW) {
            batch = 0;
            while (tx_done < (int)loop_count && batch < TX_BATCH && (tx_done - rx_count) < TX_WINDOW) {
                oem_eth_packet_set_seq(tx_buf, tx_done);
#if DBG_ETH
                if (tx_done == 0)
                    oem_hexdump("TX packet #0", tx_buf, pkt_size);
#endif
                poll_ret = sendto(sock, tx_buf, pkt_size, MSG_DONTWAIT, (struct sockaddr *)addr, sizeof(*addr));
                if (poll_ret < 0) {
                    if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        printf("TX buffer full, will retry\n");
                        break;
                    }
                    printf("Error: sendto() failed at packet #%d\n", tx_done);
                    return OEM_ERR_FAIL;
                }
                tx_done++;
                batch++;
            }

            if (tx_done >= (int)loop_count && !tx_complete) {
                DBG_ETH_PRINT("TX completed: sent %d packets\n", tx_done);
                tx_complete = 1;
                DBG_ETH_PRINT("Waiting for snake return packets (%dms timeout)...\n", RX_DRAIN_TIMEOUT_MS);
            }
        }
    }

    if (!tx_complete)
        DBG_ETH_PRINT("TX: sent %d packets\n", tx_done);

    DBG_ETH_PRINT("RX: received %d packets (%d unique)\n", rx_count, rx_unique);

    if (rx_count > 0)
        DBG_ETH_PRINT("  seq range: %d~%d, dup=%d, ooo=%d\n", rx_seq_min, rx_seq_max, rx_dup, rx_ooo);

    if (rx_unique == (int)loop_count && rx_dup == 0)
        return OEM_ERR_OK;

    printf("FAIL: sent %d, unique=%d, dup=%d, ooo=%d%s\n", loop_count, rx_unique, rx_dup, rx_ooo,
           stall_detected ? " (stall detected)" : "");
    if (rx_unique < (int)loop_count) {
        int missing = 0;
        DBG_ETH_PRINT("  Missing (up to 20): ");
        for (pkt_seq = 0; pkt_seq < (int)loop_count && missing < 20; pkt_seq++) {
            if (!seen[pkt_seq]) {
                DBG_ETH_PRINT("%d ", pkt_seq);
                missing++;
            }
        }
        if (missing < (int)(loop_count - rx_unique))
            DBG_ETH_PRINT("... (%d more)\n", loop_count - rx_unique - missing);
        else
            DBG_ETH_PRINT("\n");
    }
    return OEM_ERR_FAIL;
}

static int oem_snake_run_burst_test(uint32 pkt_size, uint32 loop_count)
{
    unsigned char tx_buf[PKT_BUFFER_SIZE_MAX];
    unsigned char rx_buf[PKT_BUFFER_SIZE_MAX];
    unsigned char *seen = NULL;
    uint32 prepare_ports[OEM_SNAKE_MAX_SEGMENTS * 2];
    uint32 prepare_port_count = 0;
    struct sockaddr_ll addr;
    int sock = -1;
    uint64 snake_port_mask = 0, changed_enable_mask = 0;
    uint64 prepare_port_mask = 0;
    int ports_prepared = 0;
    int fwd_ret = OEM_ERR_FAIL, rev_ret = OEM_ERR_FAIL;
    int ret = OEM_ERR_FAIL;

    if (OEM_ERR_OK != oem_eth_validate_lpk_args(pkt_size, loop_count))
        goto done;

    seen = (unsigned char *)calloc(loop_count, sizeof(unsigned char));
    if (!seen) {
        printf("Error: cannot allocate memory for seq bitmap\n");
        goto done;
    }

    oem_eth_packet_init_template(tx_buf, pkt_size, 0xA5);

    if (OEM_ERR_OK != oem_snake_collect_setup_ports(OEM_SNAKE_TEST_VLAN_INDEX, prepare_ports, ARRAY_SIZE(prepare_ports),
                                                    &prepare_port_count, &prepare_port_mask))
        goto done;
    if (OEM_ERR_OK !=
        oem_snake_ports_prepare(prepare_port_mask, prepare_ports, prepare_port_count, &changed_enable_mask))
        goto done;
    ports_prepared = 1;

    /* ---- forward (cpu → pN → ... → p0 → cpu) ---- */
    printf("==========Snake forward test==========\n");
    if (OEM_ERR_OK != oem_snake_setup(OEM_SNAKE_TEST_VLAN_INDEX, &snake_port_mask))
        goto done;

    if (OEM_ERR_OK ==
        oem_eth_rawsock_init(&sock, &addr, OEM_SOCK_MODE_NONBLOCKING, OEM_SOCK_MODE_NONBLOCKING_TIMEOUT)) {
        fwd_ret = oem_snake_do_burst_internal(sock, &addr, tx_buf, rx_buf, pkt_size, loop_count, seen);
        close(sock);
        sock = -1;
    }
    oem_snake_teardown_config();
    snake_port_mask = 0;

    if (OEM_ERR_OK != fwd_ret) {
        printf("Error: forward FAIL - skipping reverse\n");
        goto done;
    }
    printf("==========Snake forward PASS==========\n");

    /* ---- reverse (cpu → p0 → ... → pN → cpu) ---- */
    printf("==========Snake reverse test==========\n");
    oem_snake_build_reverse_config(OEM_SNAKE_TEST_VLAN_INDEX, OEM_SNAKE_TEST_VLAN_INDEX_REVERSE);
    if (OEM_ERR_OK != oem_snake_setup(OEM_SNAKE_TEST_VLAN_INDEX_REVERSE, &snake_port_mask))
        goto done;

    if (OEM_ERR_OK ==
        oem_eth_rawsock_init(&sock, &addr, OEM_SOCK_MODE_NONBLOCKING, OEM_SOCK_MODE_NONBLOCKING_TIMEOUT)) {
        rev_ret = oem_snake_do_burst_internal(sock, &addr, tx_buf, rx_buf, pkt_size, loop_count, seen);
        close(sock);
        sock = -1;
    }
    oem_snake_teardown_config();
    snake_port_mask = 0;
    printf("==========Snake reverse %s==========\n", (OEM_ERR_OK == rev_ret) ? "PASS" : "FAIL");

done:
    if (sock >= 0)
        close(sock);
    if (seen)
        free(seen);
    oem_snake_teardown_config();
    if (ports_prepared) {
        if (OEM_ERR_OK != oem_snake_finalize_ports(prepare_port_mask, changed_enable_mask)) {
            printf("Error: failed to finalize ports\n");
            ret = OEM_ERR_FAIL;
            return ret;
        }
    }

    if (OEM_ERR_OK == fwd_ret && OEM_ERR_OK == rev_ret) {
        printf("Bidirectional snake PASS: all ports verified TX+RX\n");
        ret = OEM_ERR_OK;
    } else {
        printf("Bidirectional snake FAIL (fwd=%s, rev=%s)\n", (OEM_ERR_OK == fwd_ret) ? "PASS" : "FAIL",
               (OEM_ERR_OK == rev_ret) ? "PASS" : "FAIL");
        ret = OEM_ERR_FAIL;
    }
    return ret;
}

static int oem_snake_do_single_test_internal(uint32 pkt_size, uint32 loop_count)
{
    unsigned char tx_buf[PKT_BUFFER_SIZE_MAX];
    unsigned char rx_buf[PKT_BUFFER_SIZE_MAX];
    struct sockaddr_ll addr;
    uint32 seq;
    int sock = -1;
    int ret = OEM_ERR_FAIL;

    oem_eth_packet_init_template(tx_buf, pkt_size, 0xA5);

    if (OEM_ERR_OK != oem_eth_rawsock_init(&sock, &addr, OEM_SOCK_MODE_BLOCKING, OEM_SOCK_MODE_BLOCKING_TIMEOUT))
        goto done;

    DBG_ETH_PRINT("Verifying %u packets (single send/recv) of size %u bytes on interface %s\n", loop_count, pkt_size,
                  CPU_PORT_INTERFACE);

    for (seq = 0; seq < loop_count; seq++) {
        oem_eth_packet_set_seq(tx_buf, seq);
        ret = oem_eth_send_recv_verify_once(sock, &addr, tx_buf, rx_buf, pkt_size);
        if (OEM_ERR_OK != ret) {
            printf("FAIL: verify packet seq=%u\n", seq);
            goto done;
        }
    }

    printf("PASS: verified %u packets\n", loop_count);
    ret = OEM_ERR_OK;

done:
    if (sock >= 0)
        close(sock);
    return ret;
}

static int oem_snake_run_single_test(uint32 pkt_size, uint32 loop_count)
{
    uint32 prepare_ports[OEM_SNAKE_MAX_SEGMENTS * 2];
    uint32 prepare_port_count = 0;
    uint64 snake_port_mask = 0, changed_enable_mask = 0;
    uint64 prepare_port_mask = 0;
    int ports_prepared = 0;
    int fwd_ret = OEM_ERR_FAIL, rev_ret = OEM_ERR_FAIL;
    int ret = OEM_ERR_FAIL;

    if (OEM_ERR_OK != oem_eth_validate_lpk_args(pkt_size, loop_count))
        goto done;

    if (OEM_ERR_OK != oem_snake_collect_setup_ports(OEM_SNAKE_TEST_VLAN_INDEX, prepare_ports, ARRAY_SIZE(prepare_ports),
                                                    &prepare_port_count, &prepare_port_mask))
        goto done;

    if (OEM_ERR_OK !=
        oem_snake_ports_prepare(prepare_port_mask, prepare_ports, prepare_port_count, &changed_enable_mask))
        goto done;
    ports_prepared = 1;

    /* ---- forward ---- */
    printf("==========Snake forward test==========\n");
    if (OEM_ERR_OK != oem_snake_setup(OEM_SNAKE_TEST_VLAN_INDEX, &snake_port_mask))
        goto done;

    fwd_ret = oem_snake_do_single_test_internal(pkt_size, loop_count);
    oem_snake_teardown_config();
    snake_port_mask = 0;

    if (OEM_ERR_OK != fwd_ret) {
        printf("Error: forward FAIL - skipping reverse\n");
        goto done;
    }
    printf("==========Snake forward PASS==========\n");

    /* ---- reverse ---- */
    printf("==========Snake reverse test==========\n");
    oem_snake_build_reverse_config(OEM_SNAKE_TEST_VLAN_INDEX, OEM_SNAKE_TEST_VLAN_INDEX_REVERSE);
    if (OEM_ERR_OK != oem_snake_setup(OEM_SNAKE_TEST_VLAN_INDEX_REVERSE, &snake_port_mask))
        goto done;

    rev_ret = oem_snake_do_single_test_internal(pkt_size, loop_count);
    oem_snake_teardown_config();
    snake_port_mask = 0;
    printf("==========Snake reverse %s==========\n", (OEM_ERR_OK == rev_ret) ? "PASS" : "FAIL");

done:
    oem_snake_teardown_config();
    if (ports_prepared) {
        if (OEM_ERR_OK != oem_snake_finalize_ports(prepare_port_mask, changed_enable_mask)) {
            printf("Error: failed to finalize ports\n");
            ret = OEM_ERR_FAIL;
            return ret;
        }
    }

    if (OEM_ERR_OK == fwd_ret && OEM_ERR_OK == rev_ret) {
        printf("Bidirectional snake verify PASS: all ports verified TX+RX\n");
        ret = OEM_ERR_OK;
    } else {
        printf("Bidirectional snake verify FAIL (fwd=%s, rev=%s)\n", (OEM_ERR_OK == fwd_ret) ? "PASS" : "FAIL",
               (OEM_ERR_OK == rev_ret) ? "PASS" : "FAIL");
        ret = OEM_ERR_FAIL;
    }
    return ret;
}

/*
 * oem_snake_config_apply
 *
 * For each VLAN segment in config->segments:
 *   1. Remove both ports from default VLAN 1 (avoid flooding interference).
 *   2. Create the VLAN (ignore VLAN_EXIST).
 *   3. Add both ports as untagged members.
 *   4. Set PVID of each port to this VLAN.
 *
 * After all VLAN segments are configured:
 *   5. Set AcceptFrameType = ALL on every participating port.
 *   6. Disable ingress VLAN filter on every participating port.
 *   7. Disable SA learning on every participating port.
 */
int oem_snake_config_apply(oem_snake_config_t *config)
{
    int ret;
    uint32 i;
    uint32 vlan_ports[OEM_SNAKE_MAX_SEGMENTS * 2];
    uint32 port_count;

    if (NULL == config || NULL == config->segments || 0 == config->segment_count)
        return OEM_ERR_FAIL;

    if (config->is_applied) {
        printf("%s is already applied\n", config->name);
        return OEM_ERR_OK;
    }

    printf("Applying %s (%u segments)\n", config->name, config->segment_count);

    /* Steps 1-4: programme every VLAN segment */
    for (i = 0; i < config->segment_count; i++) {
        const oem_snake_segment_t *seg = &config->segments[i];

        if (seg->link_type == OEM_SNAKE_LINK_WIRE)
            continue; /* Hardware wire — nothing to configure */

        /* 1. Remove both ports from VLAN 1 */
        // DBG_ETH_PRINT("Step 1. Removing ports %u and %u from VLAN 1\n", seg->port_a, seg->port_b);
        ret = rtk_vlan_port_del(OEM_MAC_UNIT, 1, (rtk_port_t)seg->port_a);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_port_del(vid=1, port=%u) failed: 0x%x\n", seg->port_a, ret);
            return OEM_ERR_FAIL;
        }
        ret = rtk_vlan_port_del(OEM_MAC_UNIT, 1, (rtk_port_t)seg->port_b);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_port_del(vid=1, port=%u) failed: 0x%x\n", seg->port_b, ret);
            return OEM_ERR_FAIL;
        }

        /* 2. Create VLAN */
        // DBG_ETH_PRINT("Step 2. Creating VLAN %u\n", seg->vlan_id);
        ret = rtk_vlan_create(OEM_MAC_UNIT, (rtk_vlan_t)seg->vlan_id);
        if (RT_ERR_OK != ret && RT_ERR_VLAN_EXIST != ret) {
            printf("Error: rtk_vlan_create(vid=%u) failed: 0x%x\n", seg->vlan_id, ret);
            return OEM_ERR_FAIL;
        }

        /* 3. Add both ports as untagged members */
        // DBG_ETH_PRINT("Step 3. Adding ports %u and %u as untagged members to VLAN %u\n", seg->port_a, seg->port_b,
        //               seg->vlan_id);
        ret = rtk_vlan_port_add(OEM_MAC_UNIT, (rtk_vlan_t)seg->vlan_id, (rtk_port_t)seg->port_a, 1);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_port_add(vid=%u, port=%u) failed: 0x%x\n", seg->vlan_id, seg->port_a, ret);
            return OEM_ERR_FAIL;
        }
        ret = rtk_vlan_port_add(OEM_MAC_UNIT, (rtk_vlan_t)seg->vlan_id, (rtk_port_t)seg->port_b, 1);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_port_add(vid=%u, port=%u) failed: 0x%x\n", seg->vlan_id, seg->port_b, ret);
            return OEM_ERR_FAIL;
        }

        /* 4. Set PVID for both ports */
        // DBG_ETH_PRINT("Step 4. Setting PVID of ports %u and %u to VLAN %u\n", seg->port_a, seg->port_b,
        // seg->vlan_id);
        ret = rtk_vlan_portPvid_set(OEM_MAC_UNIT, (rtk_port_t)seg->port_a, INNER_VLAN, (rtk_vlan_t)seg->vlan_id);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_portPvid_set(port=%u, vid=%u) failed: 0x%x\n", seg->port_a, seg->vlan_id, ret);
            return OEM_ERR_FAIL;
        }
        ret = rtk_vlan_portPvid_set(OEM_MAC_UNIT, (rtk_port_t)seg->port_b, INNER_VLAN, (rtk_vlan_t)seg->vlan_id);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_portPvid_set(port=%u, vid=%u) failed: 0x%x\n", seg->port_b, seg->vlan_id, ret);
            return OEM_ERR_FAIL;
        }

        DBG_ETH_PRINT("  VLAN %u: port %u <-> port %u\n", seg->vlan_id, seg->port_a, seg->port_b);
    }

    /* Steps 5-7: port-level settings on every unique VLAN-participating port */
    port_count = _snake_collect_vlan_ports(config, vlan_ports, ARRAY_SIZE(vlan_ports));
    for (i = 0; i < port_count; i++) {
        rtk_port_t port = (rtk_port_t)vlan_ports[i];
        // DBG_ETH_PRINT("Steps 5-7. Configuring port %u\n", port);

        /* 5. Accept all frame types (tagged + untagged) */
        ret = rtk_vlan_portAcceptFrameType_set(OEM_MAC_UNIT, port, INNER_VLAN, ACCEPT_FRAME_TYPE_ALL);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_portAcceptFrameType_set(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }

        /* 6. Disable ingress VLAN filter */
        ret = rtk_vlan_portIgrFilter_set(OEM_MAC_UNIT, port, INGRESS_FILTER_FWD);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_portIgrFilter_set(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }

        /* 7. Disable SA learning (avoid L2 table disturbing flooding) */
        ret = rtk_l2_portNewMacOp_set(OEM_MAC_UNIT, port, NOT_LEARNING, ACTION_FORWARD);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_l2_portNewMacOp_set(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }
    }

    config->is_applied = 1;
    printf("%s applied successfully\n", config->name);
    return OEM_ERR_OK;
}

/*
 * oem_snake_config_remove
 *
 * For each VLAN segment:
 *   1. Destroy the VLAN.
 * Then for every port that was part of any VLAN segment:
 *   2. Restore PVID to 1.
 *   3. Re-add port to VLAN 1.
 *   4. Re-enable SA hardware learning.
 */
int oem_snake_config_remove(oem_snake_config_t *config)
{
    int ret;
    uint32 i;
    uint32 vlan_ports[OEM_SNAKE_MAX_SEGMENTS * 2];
    uint32 port_count;

    if (NULL == config || NULL == config->segments || 0 == config->segment_count)
        return OEM_ERR_FAIL;

    if (!config->is_applied) {
        printf("%s is not applied, nothing to remove\n", config->name);
        return OEM_ERR_OK;
    }

    printf("Removing %s\n", config->name);

    /* Step 1: destroy all snake VLANs */
    for (i = 0; i < config->segment_count; i++) {
        const oem_snake_segment_t *seg = &config->segments[i];

        if (seg->link_type == OEM_SNAKE_LINK_WIRE)
            continue;

        ret = rtk_vlan_destroy(OEM_MAC_UNIT, (rtk_vlan_t)seg->vlan_id);
        if (RT_ERR_OK != ret && RT_ERR_VLAN_ENTRY_NOT_FOUND != ret) {
            printf("Error: rtk_vlan_destroy(vid=%u) failed: 0x%x\n", seg->vlan_id, ret);
            return OEM_ERR_FAIL;
        }
    }

    /* Steps 2-4: restore every port to its default state */
    port_count = _snake_collect_vlan_ports(config, vlan_ports, ARRAY_SIZE(vlan_ports));
    for (i = 0; i < port_count; i++) {
        rtk_port_t port = (rtk_port_t)vlan_ports[i];

        /* 2. Restore PVID to 1 */
        ret = rtk_vlan_portPvid_set(OEM_MAC_UNIT, port, INNER_VLAN, 1);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_portPvid_set(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }

        /* 3. Re-add port to default VLAN 1 */
        ret = rtk_vlan_port_add(OEM_MAC_UNIT, 1, port, 1);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_vlan_port_add(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }

        /* 4. Re-enable hardware SA learning */
        ret = rtk_l2_portNewMacOp_set(OEM_MAC_UNIT, port, HARDWARE_LEARNING, ACTION_FORWARD);
        if (RT_ERR_OK != ret) {
            printf("Error: rtk_l2_portNewMacOp_set(port=%u) failed: 0x%x\n", port, ret);
            return OEM_ERR_FAIL;
        }
    }

    config->is_applied = 0;
    printf("%s removed successfully\n", config->name);
    return OEM_ERR_OK;
}

int oem_snake_config_set_apply(oem_snake_config_set_t *set, uint32 index)
{
    int ret;

    if (NULL == set)
        return OEM_ERR_FAIL;
    if (index >= set->config_count) {
        printf("Error: index %u out of range (max %u)\n", index, set->config_count - 1);
        return OEM_ERR_FAIL;
    }

    /* Remove current config first if one is active */
    if (set->current_index >= 0) {
        ret = oem_snake_config_remove(&set->configs[set->current_index]);
        if (OEM_ERR_OK != ret)
            return OEM_ERR_FAIL;
        set->current_index = -1;
    }

    ret = oem_snake_config_apply(&set->configs[index]);
    if (OEM_ERR_OK != ret)
        return OEM_ERR_FAIL;

    set->current_index = (int32)index;
    return OEM_ERR_OK;
}

int oem_snake_config_set_remove_current(oem_snake_config_set_t *set)
{
    int ret;

    if (NULL == set)
        return OEM_ERR_FAIL;
    if (set->current_index < 0) {
        printf("No active configuration to remove\n");
        return OEM_ERR_OK;
    }

    ret = oem_snake_config_remove(&set->configs[set->current_index]);
    if (OEM_ERR_OK != ret)
        return OEM_ERR_FAIL;

    set->current_index = -1;
    return OEM_ERR_OK;
}

int oem_snake_config_set_get_current(const oem_snake_config_set_t *set)
{
    if (NULL == set)
        return OEM_ERR_FAIL;
    return set->current_index;
}

int oem_enable_all_ports(void)
{
    int ret;
    rtk_port_t port = 0;
    diag_portlist_t portlist;
    rtk_enable_t enabled = DISABLED;

    ret = diag_util_extract_portlist(OEM_MAC_UNIT, "all", &portlist);
    if (ret != RT_ERR_OK) {
        printf("Error: failed to extract port list\n");
        return OEM_ERR_FAIL;
    }

    DIAG_UTIL_PORTMASK_SCAN(portlist, port)
    {
        enabled = DISABLED;
        ret = rtk_port_adminEnable_get(OEM_MAC_UNIT, port, &enabled);
        if (ret != RT_ERR_OK) {
            printf("Error: failed to get PHY status on port %u\n", port);
            return OEM_ERR_FAIL;
        }

        // skip ports that are already enabled
        if (enabled == ENABLED) {
            continue;
        }

        ret = rtk_port_adminEnable_set(OEM_MAC_UNIT, port, ENABLED);
        if (ret != RT_ERR_OK) {
            printf("Error: failed to enable PHY on port %u\n", port);
            return OEM_ERR_FAIL;
        }
    }
    DBG_ETH_PRINT("All ports enabled successfully\n");
    return OEM_ERR_OK;
}

/* =========================================================================
 * CLI command handlers
 * ========================================================================= */

/*
 * oem-eth show
 *   - Display all network interfaces (ifconfig)
 */
cparser_result_t cparser_cmd_oem_eth_show(cparser_context_t *context)
{
    FILE *fp;
    char line[OEM_ETH_LINE_MAX];
    int ret = CPARSER_NOT_OK;

    if (NULL == context)
        goto end;

    fp = popen("ifconfig", "r");
    if (NULL == fp) {
        printf("Error: cannot execute ifconfig\n");
        goto end;
    }

    while (fgets(line, sizeof(line), fp) != NULL)
        printf("%s", line);

    pclose(fp);
    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth get <STRING:ifname>
 *   - Display specific network interface
 */
cparser_result_t cparser_cmd_oem_eth_get_intf_ifname(cparser_context_t *context, char **ifname_ptr)
{
    FILE *fp;
    char cmd[OEM_ETH_CMD_MAX];
    char line[OEM_ETH_LINE_MAX];
    int ret = CPARSER_NOT_OK;

    if (NULL == context || NULL == ifname_ptr || NULL == *ifname_ptr)
        goto end;

    if (OEM_ERR_OK != oem_eth_validate_ifname(*ifname_ptr)) {
        printf("Error: invalid interface name '%s'\n", *ifname_ptr);
        goto end;
    }

    snprintf(cmd, sizeof(cmd), "ifconfig %s", *ifname_ptr);
    fp = popen(cmd, "r");
    if (NULL == fp) {
        printf("Error: cannot execute ifconfig %s\n", *ifname_ptr);
        goto end;
    }

    while (fgets(line, sizeof(line), fp) != NULL)
        printf("%s", line);

    pclose(fp);
    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth set <STRING:ifname> ip <STRING:ip> netmask <STRING:mask>
 *   - Set interface IP address and netmask
 */
cparser_result_t cparser_cmd_oem_eth_set_intf_ifname_ip_ip_netmask_mask(cparser_context_t *context, char **ifname_ptr,
                                                                        char **ip_ptr, char **mask_ptr)
{
    char cmd[OEM_ETH_CMD_MAX];
    int ret = CPARSER_NOT_OK;

    if (NULL == context || NULL == ifname_ptr || NULL == *ifname_ptr || NULL == ip_ptr || NULL == *ip_ptr ||
        NULL == mask_ptr || NULL == *mask_ptr)
        goto end;

    if (OEM_ERR_OK != oem_eth_validate_ifname(*ifname_ptr)) {
        printf("Error: invalid interface name '%s'\n", *ifname_ptr);
        goto end;
    }
    if (OEM_ERR_OK != oem_eth_validate_ip(*ip_ptr)) {
        printf("Error: invalid IP address '%s'\n", *ip_ptr);
        goto end;
    }
    if (OEM_ERR_OK != oem_eth_validate_ip(*mask_ptr)) {
        printf("Error: invalid netmask '%s'\n", *mask_ptr);
        goto end;
    }

    snprintf(cmd, sizeof(cmd), "ifconfig %s %s netmask %s", *ifname_ptr, *ip_ptr, *mask_ptr);
    ret = system(cmd);
    if (0 == ret)
        printf("Set %s: %s/%s OK\n", *ifname_ptr, *ip_ptr, *mask_ptr);
    else {
        printf("Error: ifconfig returned %d\n", ret);
        goto end;
    }

    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth set <STRING:ifname> up
 *   - Bring interface up
 */
cparser_result_t cparser_cmd_oem_eth_set_intf_ifname_up(cparser_context_t *context, char **ifname_ptr)
{
    char cmd[OEM_ETH_CMD_MAX];
    int ret = CPARSER_NOT_OK;

    if (NULL == context || NULL == ifname_ptr || NULL == *ifname_ptr)
        goto end;

    if (OEM_ERR_OK != oem_eth_validate_ifname(*ifname_ptr)) {
        printf("Error: invalid interface name '%s'\n", *ifname_ptr);
        goto end;
    }

    snprintf(cmd, sizeof(cmd), "ifconfig %s up", *ifname_ptr);
    ret = system(cmd);
    if (0 == ret)
        printf("%s up OK\n", *ifname_ptr);
    else {
        printf("Error: ifconfig returned %d\n", ret);
        goto end;
    }

    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth set <STRING:ifname> down
 *   - Bring interface down
 */
cparser_result_t cparser_cmd_oem_eth_set_intf_ifname_down(cparser_context_t *context, char **ifname_ptr)
{
    char cmd[OEM_ETH_CMD_MAX];
    int ret = CPARSER_NOT_OK;

    if (NULL == context || NULL == ifname_ptr || NULL == *ifname_ptr)
        goto end;

    if (OEM_ERR_OK != oem_eth_validate_ifname(*ifname_ptr)) {
        printf("Error: invalid interface name '%s'\n", *ifname_ptr);
        goto end;
    }

    snprintf(cmd, sizeof(cmd), "ifconfig %s down", *ifname_ptr);
    ret = system(cmd);
    if (0 == ret)
        printf("%s down OK\n", *ifname_ptr);
    else {
        printf("Error: ifconfig returned %d\n", ret);
        goto end;
    }

    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth set vlan configuration <UINT:setting>
 *   - Apply snake VLAN configuration by index (0-based).
 *     Use 0xFF to remove the currently active configuration.
 */
cparser_result_t cparser_cmd_oem_eth_set_vlan_setting(cparser_context_t *context, uint32_t *setting_ptr)
{
    uint32 index;
    int ret = CPARSER_NOT_OK;

    if (NULL == context || NULL == setting_ptr)
        goto end;

    index = *setting_ptr;

    if (0xFF == index) {
        ret = oem_snake_config_set_remove_current(&g_snake_configs);
    } else {
        ret = oem_snake_config_set_apply(&g_snake_configs, index);
    }

    if (OEM_ERR_OK != ret) {
        printf("Error: snake VLAN config operation failed\n");
        ret = CPARSER_NOT_OK;
        goto end;
    }

    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth destroy vlan all
 *   - Destroy all VLANs and restore default VLAN 1.
 */
cparser_result_t cparser_cmd_oem_eth_destroy_vlan_all(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint32 restore = 1;

    if (NULL == context)
        goto end;

    if (rtk_vlan_destroyAll(OEM_MAC_UNIT, restore) != RT_ERR_OK) {
        printf("Error: rtk_vlan_destroyAll failed\n");
        ret = OEM_ERR_FAIL;
        goto end;
    }

    DBG_ETH_PRINT("All VLANs destroyed, default VLAN 1 restored\n");
    g_snake_configs.current_index = -1;
    ret = CPARSER_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth send-receive-packet packet <UINT:packets> loop <UINT:loops>
 *   - Send a number of packets in a loop and check.
 */
cparser_result_t cparser_cmd_oem_eth_send_receive_packet_packets_loop_loops(cparser_context_t *context,
                                                                            uint32_t *packets_ptr, uint32_t *loops_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (NULL == context || NULL == packets_ptr || NULL == loops_ptr)
        goto end;

    /* Reset stop flag */
    oem_eth_stop_flag = 0;
    signal(SIGINT, sigint_handler);

    ret = oem_snake_do_single_test_internal(*packets_ptr, *loops_ptr);

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth snake-test-burst packet <UINT:packets> loop <UINT:loops>
 *   - Send a number of packets in a loop and check.
 */
cparser_result_t cparser_cmd_oem_eth_snake_test_burst_packet_packets_loop_loops(cparser_context_t *context,
                                                                                uint32_t *packets_ptr,
                                                                                uint32_t *loops_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (NULL == context || NULL == packets_ptr || NULL == loops_ptr)
        goto end;

    /* Reset stop flag */
    oem_eth_stop_flag = 0;
    signal(SIGINT, sigint_handler);

    ret = oem_snake_run_burst_test(*packets_ptr, *loops_ptr);

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth snake-test packet <UINT:packets> loop <UINT:loops>
 *   - Send one packet then receive one packet in each iteration.
 */
cparser_result_t cparser_cmd_oem_eth_snake_test_packet_packets_loop_loops(cparser_context_t *context,
                                                                          uint32_t *packets_ptr, uint32_t *loops_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (NULL == context || NULL == packets_ptr || NULL == loops_ptr)
        goto end;

    /* Reset stop flag */
    oem_eth_stop_flag = 0;
    signal(SIGINT, sigint_handler);

    ret = oem_snake_run_single_test(*packets_ptr, *loops_ptr);

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth get port ( <PORT_LIST:ports> | all ) link-status
 */
cparser_result_t cparser_cmd_oem_eth_get_port_ports_all_link_status(cparser_context_t *context, char **ports_ptr)
{
    diag_portlist_t portlist;
    rtk_port_t port;
    rtk_port_linkStatus_t linkSts;
    rtk_port_media_t media;
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = CPARSER_NOT_OK;

    DIAG_UTIL_PARAM_CHK();
    DIAG_UTIL_OUTPUT_INIT();

    ret = DIAG_UTIL_EXTRACT_PORTLIST(portlist, 3);
    if (ret != OEM_ERR_OK) {
        goto end;
    }

    DIAG_UTIL_PORTMASK_SCAN(portlist, port)
    {
        ret = rtk_port_linkMedia_get(unit, port, &linkSts, &media);
        if (ret != OEM_ERR_OK) {
            goto end;
        }
        printf("Port %d: ", port);
        if (PORT_LINKDOWN == linkSts) {
            printf("Link down\n");
        } else {
            printf("Link up\n");
        }
    }

    ret = CPARSER_OK;

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-eth mib dump counter port ( <PORT_LIST:ports> | all )
 */

cparser_result_t cparser_cmd_oem_eth_mib_dump_counter_port_ports_all(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    rtk_port_t port;
    diag_portlist_t portlist;
    rtk_stat_port_cntr_t port_cntrs;
    int ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    osal_memset(&port_cntrs, 0, sizeof(rtk_stat_port_cntr_t));

    ret = DIAG_UTIL_EXTRACT_PORTLIST(portlist, 5);
    if (ret != RT_ERR_OK) {
        printf("Error: failed to extract port list\n");
        ret = OEM_ERR_FAIL;
        goto end;
    }
    printf("%-4s %12s %12s\n", "Port", "RX-Octets", "TX-Octets");
    printf("%-4s %12s %12s\n", "----", "-------", "---------");
    DIAG_UTIL_PORTMASK_SCAN(portlist, port)
    {
        ret = rtk_stat_port_getAll(unit, port, &port_cntrs);
        if (ret != RT_ERR_OK) {
            printf("Error: failed to get port %d counters\n", port);
            ret = OEM_ERR_FAIL;
            goto end;
        } else {
            printf("%-4d %12llu %12llu \n", port, port_cntrs.ifHCInOctets, port_cntrs.ifHCOutOctets);
        }
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem eth mib reset-counter port ( <PORT_LIST:ports> | all )
 */
cparser_result_t cparser_cmd_oem_eth_mib_reset_counter_port_ports_all(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    rtk_port_t port;
    diag_portlist_t portlist;
    int ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    ret = DIAG_UTIL_EXTRACT_PORTLIST(portlist, 5);
    if (ret != RT_ERR_OK) {
        printf("Error: failed to extract port list\n");
        ret = OEM_ERR_FAIL;
        goto end;
    }
    DIAG_UTIL_PORTMASK_SCAN(portlist, port)
    {
        ret = rtk_stat_port_reset(unit, port);
        if (ret != RT_ERR_OK) {
            printf("Error: failed to reset port %d counters\n", port);
            ret = OEM_ERR_FAIL;
            goto end;
        }
    }
    /* CPU Port */
    ret = rtk_stat_port_reset(unit, CPU_PORT);
    if (ret != RT_ERR_OK) {
        printf("Error: failed to reset CPU port counters\n");
    }
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}