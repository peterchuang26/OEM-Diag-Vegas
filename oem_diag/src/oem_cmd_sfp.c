/*
 * Copyright (C) 2026
 * OEM Factory CLI - SFP GPIO command handler
 *
 * Purpose : SFP module GPIO sense and control for factory hardware testing.
 *           Provides get/set CLI commands for SFP GPIO signals:
 *             exist     - SFPx_EXIST: module presence (GPIO input)
 *             los       - SFPx_RXLOS: receiver loss-of-signal (GPIO input)
 *             txfault   - SFPx_TXFLT: TX fault indicator (GPIO input)
 *             txdisable - SFPx_TXDIS: TX disable control (GPIO output)
 *
 * CLI tree:
 *   oem-sfp get ( 0 | 1 | all ) exist
 *   oem-sfp get ( 0 | 1 | all ) rxlos
 *   oem-sfp get ( 0 | 1 | all ) txfault
 *   oem-sfp get ( 0 | 1 | all ) txdisable
 *   oem-sfp set ( 0 | 1 | all ) txdisable ( on | off )
 *
 * GPIO pin mapping (RTL8231, GEN_GPIO_DEV_ID1):
 *   SFP0_TXDIS  (OUT) - assert HIGH to disable TX
 *   SFP0_EXIST  (IN)  - LOW = module present
 *   SFP0_RXLOS  (IN)  - HIGH = loss of signal
 *   SFP0_TXFLT  (IN)  - HIGH = TX fault
 *   SFP1_TXDIS  (OUT) - assert HIGH to disable TX
 *   SFP1_EXIST  (IN)  - LOW = module present
 *   SFP1_RXLOS  (IN)  - HIGH = loss of signal
 *   SFP1_TXFLT  (IN)  - HIGH = TX fault
 */
/* -------------------------------------------------------------------------
 * System headers
 * ------------------------------------------------------------------------- */
#include <common/sdk_autoconf.h>
#include <stdio.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * SDK / driver headers
 * ------------------------------------------------------------------------- */
#include <common/rt_type.h>
#include <common/rt_error.h>
#include <common/debug/rt_log.h>
#include <osal/print.h>
#include <drv/generalCtrl_gpio.h>

/* -------------------------------------------------------------------------
 * Parser / diag headers
 * ------------------------------------------------------------------------- */
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <diag_util.h>

/* -------------------------------------------------------------------------
 * OEM module headers
 * ------------------------------------------------------------------------- */
#include <common.h>
#include <oem_cmd_rtl8231.h>
#include <oem_cmd_sfp.h>

/* =========================================================================
 * SFP GPIO pin table  (single source of truth for all SFP GPIO pins)
 * ========================================================================= */
typedef struct {
    const char *name;                  /* Signal name, e.g., "SFP0_EXIST"       */
    uint32 unit;                       /* Hardware unit (MAC or CPU)             */
    drv_generalCtrlGpio_devId_t devId; /* GPIO expander device ID                */
    oem_rtl8231_pin_cfg_t pincfg;      /* GPIO pin config (pin, direction, default_val) */
} oem_sfp_pin_t;

/* EVB Board*/
// static const oem_sfp_pin_t oem_sfp_pin_list[] = {
//     { "SFP0_TXDIS", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { 0, GPIO_DIR_OUT, 0 } },
//     { "SFP0_EXIST", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { 1, GPIO_DIR_IN,  0 } },
//     { "SFP0_RXLOS",  OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { 2, GPIO_DIR_IN,  0 } },
//     { "SFP1_TXDIS", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { 3, GPIO_DIR_OUT, 0 } },
//     { "SFP1_EXIST", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { 4, GPIO_DIR_IN,  0 } },
//     { "SFP1_RXLOS",  OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { 5, GPIO_DIR_IN,  0 } },
//     { "SFP0_TXFLT", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { x, GPIO_DIR_IN, 0 } }, Not available on EVB board
//     { "SFP1_TXFLT", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, { x, GPIO_DIR_IN, 0 } }, Not available on EVB board
// };

static const oem_sfp_pin_t oem_sfp_pin_list[] = {
    {"SFP0_TXDIS", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_30, GPIO_DIR_OUT, 0}},
    {"SFP0_EXIST", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_32, GPIO_DIR_IN, 0}},
    {"SFP0_RXLOS", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_34, GPIO_DIR_IN, 0}},
    {"SFP0_TXFLT", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_28, GPIO_DIR_IN, 0}},
    {"SFP1_TXDIS", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_22, GPIO_DIR_OUT, 0}},
    {"SFP1_EXIST", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_21, GPIO_DIR_IN, 0}},
    {"SFP1_RXLOS", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_26, GPIO_DIR_IN, 0}},
    {"SFP1_TXFLT", OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, {OEM_RTL8231_GPIO_23, GPIO_DIR_IN, 0}},
};

#define OEM_SFP_PIN_LIST_SIZE (sizeof(oem_sfp_pin_list) / sizeof(oem_sfp_pin_t))

/* =========================================================================
 * Hardware init
 * ========================================================================= */

/*
 * oem_sfp_rtl8231_init - Configure all SFP GPIO pins via oem_rtl8231_gpio_pin_init().
 *
 * Called from oem_diag_init() between oem_rtl8231_dev_init() and
 * oem_rtl8231_dev_enable(), after oem_led_rtl8231_init().
 */
int32 oem_sfp_rtl8231_init(uint32 unit, drv_generalCtrlGpio_devId_t devId)
{
    uint32 i;
    oem_rtl8231_pin_cfg_t pin_cfgs[OEM_SFP_PIN_LIST_SIZE];

    for (i = 0; i < OEM_SFP_PIN_LIST_SIZE; i++)
        pin_cfgs[i] = oem_sfp_pin_list[i].pincfg;

    return oem_rtl8231_gpio_pin_init(unit, devId, pin_cfgs, OEM_SFP_PIN_LIST_SIZE);
}

/* =========================================================================
 * Driver layer - low-level GPIO read/write
 * ========================================================================= */

/*
 * _oem_sfp_gpio_get - Read a single SFP GPIO input pin
 */
static int32 _oem_sfp_gpio_get(uint32 unit, drv_generalCtrlGpio_devId_t devId, uint32 pin, uint32 *pValue)
{
    int32 ret;

    if (pValue == NULL)
        return RT_ERR_NULL_POINTER;

    ret = drv_generalCtrlGPIO_dataBit_get(unit, devId, pin, pValue);
    if (ret != RT_ERR_OK)
        osal_printf("Error: drv_generalCtrlGPIO_dataBit_get pin %u failed (ret = %d)\n", pin, ret);

    return ret;
}

/*
 * _oem_sfp_gpio_set - Write a single SFP GPIO output pin
 */
static int32 _oem_sfp_gpio_set(uint32 unit, drv_generalCtrlGpio_devId_t devId, uint32 pin, uint32 value)
{
    int32 ret;

    ret = drv_generalCtrlGPIO_dataBit_set(unit, devId, pin, value);
    if (ret != RT_ERR_OK)
        osal_printf("Error: drv_generalCtrlGPIO_dataBit_set pin %u failed (ret = %d)\n", pin, ret);

    return ret;
}

/* =========================================================================
 * Logic layer - per-port helpers
 * ========================================================================= */

/* Signal name suffix to match against oem_sfp_pin_list[].name */
#define SFP_SIG_EXIST "EXIST"
#define SFP_SIG_RXLOS "RXLOS"
#define SFP_SIG_TXFLT "TXFLT"
#define SFP_SIG_TXDIS "TXDIS"

/*
 * _oem_sfp_get_by_port - Read and print an IN pin for one or both SFP ports
 *
 * @port_char: '0', '1', or 'a' (all)
 * @sig:       signal suffix string (SFP_SIG_EXIST / SFP_SIG_RXLOS / SFP_SIG_TXFLT)
 * @val0_str:  human-readable meaning when GPIO reads 0
 * @val1_str:  human-readable meaning when GPIO reads 1
 */
static void _oem_sfp_get_by_port(uint32 unit, drv_generalCtrlGpio_devId_t devId, char port_char, const char *sig,
                                 const char *val0_str, const char *val1_str)
{
    uint32 i;
    uint32 value;
    int32 ret;
    size_t sig_len = strlen(sig);

    for (i = 0; i < OEM_SFP_PIN_LIST_SIZE; i++) {
        const oem_sfp_pin_t *p = &oem_sfp_pin_list[i];

        /* Filter by port ('0' → "SFP0_*", '1' → "SFP1_*", 'a' → both) */
        if (port_char != 'a' && p->name[3] != port_char)
            continue;

        /* Filter by signal suffix */
        if (p->pincfg.direction != GPIO_DIR_IN)
            continue;
        if (strncmp(p->name + 5, sig, sig_len) != 0) /* skip "SFPx_" prefix */
            continue;

        ret = _oem_sfp_gpio_get(p->unit, p->devId, p->pincfg.pin, &value);
        if (ret != RT_ERR_OK)
            osal_printf("  %-14s: Failed to read (ret = %d)\n", p->name, ret);
        else
            osal_printf("  %-14s: %u (%s)\n", p->name, value, (value == 0) ? val0_str : val1_str);
    }
}

/*
 * _oem_sfp_txdis_set_by_port - Set TXDIS output pin for one or both ports
 *
 * @port_char: '0', '1', or 'a' (all)
 * @value:     1 = assert TXDIS (disable TX), 0 = deassert (enable TX)
 */
static void _oem_sfp_txdis_set_by_port(uint32 unit, drv_generalCtrlGpio_devId_t devId, char port_char, uint32 value)
{
    uint32 i;
    int32 ret;

    for (i = 0; i < OEM_SFP_PIN_LIST_SIZE; i++) {
        const oem_sfp_pin_t *p = &oem_sfp_pin_list[i];

        if (port_char != 'a' && p->name[3] != port_char)
            continue;
        if (p->pincfg.direction != GPIO_DIR_OUT)
            continue;
        if (strncmp(p->name + 5, SFP_SIG_TXDIS, strlen(SFP_SIG_TXDIS)) != 0)
            continue;

        ret = _oem_sfp_gpio_set(p->unit, p->devId, p->pincfg.pin, value);
        if (ret != RT_ERR_OK)
            osal_printf("  %-14s: Failed to set (ret = %d)\n", p->name, ret);
        else
            osal_printf("  %-14s: %s\n", p->name, (value == 1) ? "TXDIS=ON (TX disabled)" : "TXDIS=OFF (TX enabled)");
    }
}

/* =========================================================================
 * CLI command handlers
 * ========================================================================= */

/*
 * oem-sfp get ( 0 | 1 | all ) exist
 */
cparser_result_t cparser_cmd_oem_sfp_get_0_1_all_exist(cparser_context_t *context)
{
    if (NULL == context)
        return CPARSER_NOT_OK;

    osal_printf("SFP EXIST status:\n");
    _oem_sfp_get_by_port(OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, TOKEN_CHAR(2, 0), SFP_SIG_EXIST, "Present", "Absent");
    return CPARSER_OK;
}

/*
 * oem-sfp get ( 0 | 1 | all ) rxlos
 */
cparser_result_t cparser_cmd_oem_sfp_get_0_1_all_rxlos(cparser_context_t *context)
{
    if (NULL == context)
        return CPARSER_NOT_OK;

    osal_printf("SFP RXLOS status:\n");
    _oem_sfp_get_by_port(OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, TOKEN_CHAR(2, 0), SFP_SIG_RXLOS, "Signal OK",
                         "Loss of Signal");
    return CPARSER_OK;
}

/*
 * oem-sfp get ( 0 | 1 | all ) txfault
 */
cparser_result_t cparser_cmd_oem_sfp_get_0_1_all_txfault(cparser_context_t *context)
{
    if (NULL == context)
        return CPARSER_NOT_OK;

    osal_printf("SFP TXFLT status:\n");
    _oem_sfp_get_by_port(OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, TOKEN_CHAR(2, 0), SFP_SIG_TXFLT, "TX OK", "TX Fault");
    return CPARSER_OK;
}

/*
 * oem-sfp get ( 0 | 1 | all ) txdisable
 */
cparser_result_t cparser_cmd_oem_sfp_get_0_1_all_txdisable(cparser_context_t *context)
{
    uint32 i;
    uint32 value;
    int32 ret;
    char port_char;

    if (NULL == context)
        return CPARSER_NOT_OK;

    port_char = TOKEN_CHAR(2, 0);

    osal_printf("SFP TXDIS status:\n");
    for (i = 0; i < OEM_SFP_PIN_LIST_SIZE; i++) {
        const oem_sfp_pin_t *p = &oem_sfp_pin_list[i];

        if (port_char != 'a' && p->name[3] != port_char)
            continue;
        if (p->pincfg.direction != GPIO_DIR_OUT)
            continue;
        if (strncmp(p->name + 5, SFP_SIG_TXDIS, strlen(SFP_SIG_TXDIS)) != 0)
            continue;

        ret = _oem_sfp_gpio_get(p->unit, p->devId, p->pincfg.pin, &value);
        if (ret != RT_ERR_OK)
            osal_printf("  %-14s: Failed to read (ret = %d)\n", p->name, ret);
        else
            osal_printf("  %-14s: %u (%s)\n", p->name, value, (value == 1) ? "TX disabled" : "TX enabled");
    }
    return CPARSER_OK;
}

/*
 * oem-sfp set ( 0 | 1 | all ) txdisable ( on | off )
 */
cparser_result_t cparser_cmd_oem_sfp_set_0_1_all_txdisable_on_off(cparser_context_t *context)
{
    uint32 value;

    if (NULL == context)
        return CPARSER_NOT_OK;

    /* TOKEN(4): "on" → 'n', "off" → 'f' at index 1 */
    if ('n' == TOKEN_CHAR(4, 1))
        value = 1; /* on  → assert TXDIS HIGH */
    else if ('f' == TOKEN_CHAR(4, 1))
        value = 0; /* off → deassert TXDIS LOW */
    else {
        osal_printf("Error: unknown state\n");
        return CPARSER_NOT_OK;
    }

    _oem_sfp_txdis_set_by_port(OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, TOKEN_CHAR(2, 0), value);
    return CPARSER_OK;
}

/* =========================================================================
 * SFP EEPROM command handlers
 * ========================================================================= */

/*
 * oem-sfp get ( 0 | 1 | all ) eeprom
 */
#define EEPROM_SIZE 256

/* SFP A0h byte offsets */
#define OFF_IDENTIFIER      0
#define OFF_EXT_IDENTIFIER  1
#define OFF_CONNECTOR       2
#define OFF_ENCODING        11
#define OFF_NOMINAL_RATE    12
#define OFF_RATE_IDENTIFIER 13
#define OFF_VENDOR_NAME     20
#define OFF_VENDOR_PN       40
#define OFF_VENDOR_REV      56
#define OFF_WAVELENGTH      60
#define OFF_VENDOR_SN       68
#define OFF_DATE_CODE       84

/* Field lengths */
#define LEN_VENDOR_NAME 16
#define LEN_VENDOR_PN   16
#define LEN_VENDOR_REV  4
#define LEN_VENDOR_SN   16
#define LEN_DATE_CODE   8

/*SFP A0h EEPROM information structure */
typedef struct {
    unsigned char identifier;
    unsigned char ext_identifier;
    unsigned char connector;
    unsigned char encoding;
    unsigned char nominal_rate;
    unsigned char rate_identifier;

    char vendor_name[LEN_VENDOR_NAME + 1];
    char vendor_pn[LEN_VENDOR_PN + 1];
    char vendor_rev[LEN_VENDOR_REV + 1];
    char vendor_sn[LEN_VENDOR_SN + 1];
    char date_code[LEN_DATE_CODE + 1];

    unsigned short wavelength;
} sfp_a0_info_t;

/* Check if a string is a valid two-character hex byte (e.g., "1A", "ff") */
static int is_hex_byte(const char *s)
{
    return (s != NULL) && (strlen(s) == 2) && isxdigit((unsigned char)s[0]) && isxdigit((unsigned char)s[1]);
}

/* Get ASCII field from EEPROM */
static void get_ascii_field(char *out, const unsigned char *eeprom, int start, int len)
{
    int i;

    for (i = 0; i < len; i++)
        out[i] = (char)eeprom[start + i];
    out[len] = '\0';

    /* Strip trailing spaces */
    for (i = len - 1; i >= 0 && out[i] == ' '; i--)
        out[i] = '\0';
}

/* Get a 16-bit big-endian value from EEPROM */
static unsigned short get_u16_be(const unsigned char *eeprom, int offset)
{
    return (unsigned short)(((unsigned short)eeprom[offset] << 8) | eeprom[offset + 1]);
}

/* Decode SFP identifier (Ref.SFF-8472)*/
static const char *decode_identifier(unsigned char value)
{
    switch (value) {
    case 0x00:
        return "Unknown or unspecified";
    case 0x01:
        return "GBIC";
    case 0x02:
        return "Module/Connector Soldered to Motherboard";
    case 0x03:
        return "SFP/SFP+/SFP28";
    default:
        if (value >= 0x80)
            return "Vendor Specific";
        return "Reserved";
    }
}

/* Decode SFP ext.identifier (Ref.SFF-8472)*/
static const char *decode_ext_identifier(unsigned char value)
{
    switch (value) {
    case 0x04:
        return "SFP 2-wire interface";
    default:
        return "Unknown";
    }
}

/* Decode SFP connector (Ref.SFF-8024)*/
/*SFF-8472 connector types reference SFF-8024.*/
static const char *decode_connector(unsigned char value)
{
    switch (value) {
    case 0x01:
        return "SC";
    case 0x07:
        return "LC";
    case 0x0C:
        return "MPO 1x12";
    case 0x22:
        return "RJ45";
    default:
        return "Unknown";
    }
}

/* Decode SFP Encoding (Ref.SFF-8024)*/
/*SFF-8472 connector types reference SFF-8024.*/
static const char *decode_encoding(unsigned char value)
{
    switch (value) {
    case 0x00:
        return "Unspecified";
    case 0x01:
        return "8B/10B";
    case 0x02:
        return "4B/5B";
    case 0x03:
        return "NRZ";
    case 0x04:
        return "Manchester";
    case 0x05:
        return "SONET Scrambled";
    case 0x06:
        return "64B/66B";
    case 0x07:
        return "256B/257B";
    case 0x08:
        return "PAM4";
    default:
        return "Reserved";
    }
}

/*Analyze i2cdump for each line. */
static void parse_i2cdump_line(char *line, unsigned char *eeprom, int *byte_count, int *xx_count)
{
    char offset_str[3];
    int offset, i;
    char *token;
    char *endptr;

    /* Accept only lines starting with "HH:" */
    if (!isxdigit((unsigned char)line[0]) || !isxdigit((unsigned char)line[1]) || line[2] != ':') {
        return;
    }

    offset_str[0] = line[0];
    offset_str[1] = line[1];
    offset_str[2] = '\0';
    offset = (int)strtol(offset_str, &endptr, 16);

    token = strtok(line + 3, " \t\r\n");

    for (i = 0; i < 16 && token != NULL; i++, token = strtok(NULL, " \t\r\n")) {
        int index = offset + i;

        /* Check for "XX" (unreadable) or valid hex byte */
        if (strcmp(token, "XX") == 0 || strcmp(token, "xx") == 0) {
            (*xx_count)++;
        } else if (is_hex_byte(token) && index >= 0 && index < EEPROM_SIZE) {
            eeprom[index] = (unsigned char)strtol(token, &endptr, 16);
            (*byte_count)++;
        }
    }
}

/*Analyze parsed SFP A0h EEPROM information */
static void parse_sfp_a0(const unsigned char *eeprom, sfp_a0_info_t *info)
{
    memset(info, 0, sizeof(*info));

    info->identifier = eeprom[OFF_IDENTIFIER];
    info->ext_identifier = eeprom[OFF_EXT_IDENTIFIER];
    info->connector = eeprom[OFF_CONNECTOR];
    info->encoding = eeprom[OFF_ENCODING];
    info->nominal_rate = eeprom[OFF_NOMINAL_RATE];
    info->rate_identifier = eeprom[OFF_RATE_IDENTIFIER];
    get_ascii_field(info->vendor_name, eeprom, OFF_VENDOR_NAME, LEN_VENDOR_NAME);
    get_ascii_field(info->vendor_pn, eeprom, OFF_VENDOR_PN, LEN_VENDOR_PN);
    get_ascii_field(info->vendor_rev, eeprom, OFF_VENDOR_REV, LEN_VENDOR_REV);
    get_ascii_field(info->vendor_sn, eeprom, OFF_VENDOR_SN, LEN_VENDOR_SN);
    get_ascii_field(info->date_code, eeprom, OFF_DATE_CODE, LEN_DATE_CODE);

    info->wavelength = get_u16_be(eeprom, OFF_WAVELENGTH);
}

/* Print parsed SFP A0h information in human-readable format */
static void print_sfp_info(const sfp_a0_info_t *info)
{

    printf("%-16s :0x%02X, %s\n", "Identifier", info->identifier, decode_identifier(info->identifier));

    printf("%-16s :0x%02X, %s\n", "Ext Identifier", info->ext_identifier, decode_ext_identifier(info->ext_identifier));

    printf("%-16s :0x%02X, %s\n", "Connector", info->connector, decode_connector(info->connector));

    printf("%-16s :0x%02X, %s\n", "Encoding", info->encoding, decode_encoding(info->encoding));

    printf("%-16s :%.1f GBd\n", "Nominal Rate", info->nominal_rate * 0.1);

    printf("%-16s :0x%02X\n", "Rate Identifier", info->rate_identifier);

    printf("%-16s :%s\n", "Vendor Name", info->vendor_name);
    printf("%-16s :%s\n", "Vendor PN", info->vendor_pn);
    printf("%-16s :%s\n", "Vendor Rev", info->vendor_rev);
    printf("%-16s :%s\n", "Vendor SN", info->vendor_sn);
    printf("%-16s :%s\n", "Date Code", info->date_code);
    printf("%-16s :%u nm\n", "Wavelength", info->wavelength);
}

uint32 _oem_process_sfp_port(int32 unit)
{
    FILE *fp;
    char cmd[64];
    char line[512];
    char parse_line[512];
    unsigned char eeprom[EEPROM_SIZE];
    int byte_count = 0;
    int xx_count = 0;
    int ret = OEM_ERR_FAIL;
    sfp_a0_info_t sfp_info;

    memset(eeprom, 0, sizeof(eeprom));

    snprintf(cmd, sizeof(cmd), "i2cdump -y %d 0x50 2>&1", unit);

    printf("========== SFP%0d A0h Raw Dump ==========\n", unit);

    fp = popen(cmd, "r");
    if (NULL == fp) {
        printf("Error: cannot execute i2cdump\n");
        goto end;
    }

    /* Read i2cdump output */
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strstr(line, "can't open") != NULL) {
            printf("Error: i2c bus %d not available\n", unit);
            goto end;
        }
        printf("%s", line);
        memcpy(parse_line, line, sizeof(line));
        parse_i2cdump_line(parse_line, eeprom, &byte_count, &xx_count);
    }
    pclose(fp);
    fp = NULL;

    printf("========== SFP%d A0h Human Readable ==========\n", unit);

    /* Analyze parsed data */
    if (byte_count == EEPROM_SIZE) {
        //printf("\nParse i2cdump text success.\n");
        parse_sfp_a0(eeprom, &sfp_info);
        print_sfp_info(&sfp_info);

    } else if (byte_count == 0 && xx_count > 0) {
        printf("All data are XX. No valid EEPROM data.\n");
        goto end;

    } else {
        printf("Parse failed or partial data.\n");
        printf("Expected %d bytes, got %d bytes.\n", EEPROM_SIZE, byte_count);
        goto end;
    }
    ret = OEM_ERR_OK;
end:
    return ret;
}

cparser_result_t cparser_cmd_oem_sfp_get_0_1_all_eeprom(cparser_context_t *context)
{
    char port_char;
    int ret = OEM_ERR_FAIL;
    int ret0 = OEM_ERR_OK;
    int ret1 = OEM_ERR_OK;

    if (NULL == context)
        goto end;

    port_char = TOKEN_CHAR(2, 0);

    if (port_char != 'a' && port_char != '0' && port_char != '1') {
        printf("Error: invalid port '%c'\n", port_char);
        goto end;
    }

    /* ── i2cdump 0 Analysis ── */
    if (port_char == '0' || port_char == 'a') {
        if (OEM_ERR_OK != _oem_process_sfp_port(0))
            ret0 = OEM_ERR_FAIL;
    }

    /* ── i2cdump 1 Analysis ── */
    if (port_char == '1' || port_char == 'a') {
        if (OEM_ERR_OK != _oem_process_sfp_port(1))
            ret1 = OEM_ERR_FAIL;
    }

    if (ret0 == OEM_ERR_OK && ret1 == OEM_ERR_OK)
        ret = OEM_ERR_OK;

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}