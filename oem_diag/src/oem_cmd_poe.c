#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <sys/time.h>
#include <sys/mman.h>
#include <parser/cparser.h>
#include <diag_util.h>
#include <common.h>
#include <pse_fw.h>
#include <oem_cmd_rtl8231.h>
#include <termios.h>
#include <oem_cmd_poe.h>

// #define POE_DEBUG

#define BAR0_BASE   0x4000000 // PCIe BAR0
#define BAR0_SIZE   0x80000   // 512KB
#define SRAM_OFFSET 0x10000   // SRAM offset (64KB)
#define SRAM_SIZE   0x40000   // 256KB
#define PSE_CONFIG_OFFSET 0x4F000
#define PSE_CONFIG_SIZE 0x800

#define UART_DEV         "/dev/ttyS1"
#define UART_DEV_RTK_EVB "/dev/ttyS3"
#define BAUDRATE         B115200

#define FRAME_LEN   12
#define TIMEOUT_SEC 2

#define ENABLE_RTL8382B_LOAD_MCU_CONFIG 0

static const oem_rtl8231_pin_cfg_t poe_pin_cfg_list[] = {
    { OEM_RTL8231_GPIO_11, GPIO_DIR_OUT, 1,  1}, // FM_HSC_P54V_MB_PSE_EN
    { OEM_RTL8231_GPIO_13, GPIO_DIR_IN,  0,  0}, // INT_HSC_P54V_PSE_MB_ALRT_N
};

#define POE_PIN_CFG_LIST_SIZE (sizeof(poe_pin_cfg_list)/sizeof(oem_rtl8231_pin_cfg_t))

int poe_uart_txrx(uint8_t *tx_buf, int tx_len, uint8_t *rx_buf, int rx_len);
static uint8_t calc_checksum(uint8_t *buf, int len);

int rtl8382_mcu_load_config(void)
{
    int fd;
    void *map;
    int i, j;
    uint32_t val;

    fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        perror("open");
        return OEM_ERR_FAIL;
    }

    map = mmap(NULL, BAR0_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, BAR0_BASE);
    if (map == MAP_FAILED) {
        perror("mmap");
        close(fd);
        return OEM_ERR_FAIL;
    }

    volatile uint32_t *pse_sram = (volatile uint32_t *)((uint8_t *)map + PSE_CONFIG_OFFSET);

    /* clear SRAM */
    for (i = 0; i < PSE_CONFIG_SIZE; i += 4)
    {
        pse_sram[i / 4] = 0;
    }

    for (i = 0; i < pse_config_dump_bin_len; i += 4) {
        val = 0;
        for (j = 0; j < 4 && (i + j) < pse_config_dump_bin_len; j++) {
            val |= ((uint32_t)pse_config_dump_bin[i + j]) << (8 * j);
        }
        pse_sram[i / 4] = val;
    }

    munmap(map, BAR0_SIZE);
    close(fd);

    return OEM_ERR_OK;
}

int rtl8382_mcu_fw_upgrade(void)
{
    int fd;
    void *map;
    int j;
    uint32_t val;

    /* open /dev/mem */
    fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        perror("open");
        return OEM_ERR_FAIL;
    }

    /* mmap BAR0 */
    map = mmap(NULL, BAR0_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, BAR0_BASE);
    if (map == MAP_FAILED) {
        perror("mmap");
        close(fd);
        return OEM_ERR_FAIL;
    }

    volatile uint32_t *sram = (volatile uint32_t *)((uint8_t *)map + SRAM_OFFSET);

    /* clean SRAM */
    for (size_t i = 0; i < SRAM_SIZE; i += 4) {
        sram[i / 4] = 0;
    }

    /* write firmware */
    for (size_t i = 0; i < pse_bin_len; i += 4) {
        val = 0;

        for (j = 0; j < 4 && (i + j) < pse_bin_len; j++) {
            val |= ((uint32_t)pse_bin[i + j]) << (8 * j);
        }

        sram[i / 4] = val;
#ifdef POE_DEBUG
        /* debug progress */
        if ((i % 0x1000) == 0) {
            printf("written 0x%zx\n", i);
        }
#endif
    }

    munmap(map, BAR0_SIZE);
    close(fd);

    return OEM_ERR_OK;
}

int oem_poe_rtl8231_init(uint32_t unit, drv_generalCtrlGpio_devId_t devId)
{
    return oem_rtl8231_gpio_pin_init(unit, devId, poe_pin_cfg_list, POE_PIN_CFG_LIST_SIZE);
}

int oem_poe_init(void)
{
    int ret = OEM_ERR_FAIL;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};

    /* Wait for 54V and PSE ready */
    sleep(1);

    switch (get_board_type()) {
        case BOARD_TYPE_24P:
            /* assert the CPU reset */
            reg_write_field(OEM_MAC_UNIT, MAC_8382_RST_GLB_CTRL_1_REG, MAC_8382_RST_GLB_CTRL_1__SW_CPU_RST, 0x1);
            if (rtl8382_mcu_fw_upgrade() != OEM_ERR_OK) {
                printf("PoE init failed: rtl8382 mcu fw upgrade failed\n");
                ret = OEM_ERR_FAIL;
                goto end;
            }
#if ENABLE_RTL8382B_LOAD_MCU_CONFIG
            if (rtl8382_mcu_load_config() != OEM_ERR_OK) {
                printf("PoE load config failed\n");
                ret = OEM_ERR_FAIL;
                goto end;
            }
#endif
            /* deassert the CPU reset */
            reg_write_field(OEM_MAC_UNIT, MAC_8382_RST_GLB_CTRL_1_REG, MAC_8382_RST_GLB_CTRL_1__SW_CPU_RST, 0x0);
            break;
        case BOARD_TYPE_48P:
            for(int i = 0; i < FRAME_LEN - 1; i++) {
                tx[i] = 0xFF;
            }
            tx[0] = POE_CMD_GLOBAL_RESET_SET;
            tx[1] = 0x0;
            tx[2] = 0x1; // reset
            tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);
            ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
            if (ret != OEM_ERR_OK) {
                printf("PoE init failed: mcu reset failed\n");
                ret = OEM_ERR_FAIL;
                goto end;
            }
            break;
        case BOARD_TYPE_RTK_EVB:
            /* assert the CPU reset */
            reg_write_field(OEM_MAC_UNIT, MAC_8382_RST_GLB_CTRL_1_REG, MAC_8382_RST_GLB_CTRL_1__SW_CPU_RST, 0x1);
            if (rtl8382_mcu_fw_upgrade() != OEM_ERR_OK) {
                printf("PoE init failed: rtl8382 mcu fw upgrade failed\n");
                ret = OEM_ERR_FAIL;
                goto end;
            }
            /* deassert the CPU reset */
            reg_write_field(OEM_MAC_UNIT, MAC_8382_RST_GLB_CTRL_1_REG, MAC_8382_RST_GLB_CTRL_1__SW_CPU_RST, 0x0);
            /* Switch the pinmux to UART3 */
            reg_write_field(OEM_CPU_UNIT, CPU_8285_IO_CTRL_2_REG, CPU_8285_IO_CTRL_2__GPIO38_FUNC_SEL, 0x2);
            reg_write_field(OEM_CPU_UNIT, CPU_8285_IO_CTRL_2_REG, CPU_8285_IO_CTRL_2__GPIO39_FUNC_SEL, 0x2);
            break;
        default:
            printf("PoE init failed: Unsupported board type: %d\n", get_board_type());
            ret = OEM_ERR_FAIL;
            goto end;
    }

    ret = OEM_ERR_OK;

end:
    return ret;
}

static int uart_init(int fd)
{
    struct termios tty;

    if (tcgetattr(fd, &tty) != 0) {
        perror("tcgetattr");
        return OEM_ERR_FAIL;
    }

    cfsetospeed(&tty, BAUDRATE);
    cfsetispeed(&tty, BAUDRATE);

    tty.c_cflag &= ~PARENB;
    tty.c_cflag &= ~CSTOPB;
    tty.c_cflag &= ~CSIZE;
    tty.c_cflag |= CS8;

    tty.c_cflag |= CLOCAL | CREAD;

    tty.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
    tty.c_iflag &= ~(IXON | IXOFF | IXANY);
    tty.c_oflag &= ~OPOST;

    tty.c_cc[VMIN] = 0;
    tty.c_cc[VTIME] = 1;

    tcflush(fd, TCIOFLUSH);

    if (tcsetattr(fd, TCSANOW, &tty) != 0) {
        perror("tcsetattr");
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

static uint8_t calc_checksum(uint8_t *buf, int len)
{
    uint32_t sum = 0;
    for (int i = 0; i < len; i++) {
        sum += buf[i];
    }

    return (uint8_t)(sum & 0xFF);
}

static void dump_hex(const char *tag, uint8_t *buf, int len)
{
    printf("%s: ", tag);
    for (int i = 0; i < len; i++) {
        printf("%02X ", buf[i]);
    }

    printf("\n");
}

static int read_with_timeout(int fd, uint8_t *buf, int len)
{
    int total = 0;
    struct timeval start, now;

    gettimeofday(&start, NULL);

    while (total < len) {
        int n = read(fd, buf + total, len - total);

        if (n > 0) {
            total += n;
            // printf("DEBUG: read %d bytes (total=%d)\n", n, total);
        } else if (n == 0) {
            gettimeofday(&now, NULL);

            double elapsed = (now.tv_sec - start.tv_sec) + (now.tv_usec - start.tv_usec) / 1000000.0;

            if (elapsed > TIMEOUT_SEC)
                break;

            usleep(10000);
        } else {
            perror("read");
            return OEM_ERR_FAIL;
        }
    }

    return total;
}

int poe_uart_txrx(uint8_t *tx_buf, int tx_len, uint8_t *rx_buf, int rx_len)
{
    int fd;
    int ret = OEM_ERR_FAIL;
    int tx_ret, total;

#ifdef POE_DEBUG
    dump_hex("TX", tx_buf, tx_len);
#endif

    if (get_board_type() == BOARD_TYPE_RTK_EVB) {
        fd = open(UART_DEV_RTK_EVB, O_RDWR | O_NOCTTY);
    } else {
        fd = open(UART_DEV, O_RDWR | O_NOCTTY);
    }

    if (fd < 0) {
        perror("open");
        goto end;
    }

    if (uart_init(fd) != OEM_ERR_OK) {
        close(fd);
        goto end;
    }

    tcflush(fd, TCIFLUSH);

    /* send request frame */
    tx_ret = write(fd, tx_buf, tx_len);
    if (tx_ret != tx_len) {
        perror("poe uart write error");
        close(fd);
        goto end;
    }

    /* Realtek document mentioned the command write/read internal > 50ms */
    usleep(50000);

    /* read response frame */
    memset(rx_buf, 0, rx_len);
    total = read_with_timeout(fd, rx_buf, rx_len);
    if (total <= 0) {
        printf("ERROR: no response\n");
        close(fd);
        goto end;
    }

#ifdef POE_DEBUG
    dump_hex("RX", rx_buf, rx_len);
#endif

    ret = OEM_ERR_OK;
end:
    close(fd);
    return ret;
}

int oem_poe_set_port(uint32_t port, uint32_t enable)
{
    int ret = OEM_ERR_FAIL;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};

    for(int i = 0; i < FRAME_LEN - 1; i++) {
        tx[i] = 0xFF;
    }

    tx[0] = POE_CMD_PORT_ENABLE_SET;
    tx[1] = 0x0;
    tx[2] = port;
    tx[3] = enable;
    tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);

    ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
    if (ret != OEM_ERR_OK) {
        printf("poe_uart_txrx failed\n");
        return ret;
    }

    /* Check uart response */
    if (rx[3] != 0x0) {
        printf("poe set port error: %02X\n", rx[3]);
        return OEM_ERR_FAIL;
    }

    ret = OEM_ERR_OK;

    return ret;
}

int oem_poe_set_all_ports(uint32_t enable)
{
    int ret = OEM_ERR_FAIL;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};

    for(int i = 0; i < FRAME_LEN - 1; i++) {
        tx[i] = 0xFF;
    }

    tx[0] = POE_CMD_GLOBAL_ENABLE_SET;
    tx[1] = 0x0;
    tx[2] = enable;
    tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);

    ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
    if (ret != OEM_ERR_OK) {
        printf("poe_uart_txrx failed\n");
        return ret;
    }

    /* Check uart response */
    if (rx[2] != 0x0) {
        printf("poe set all ports error: %02X\n", rx[3]);
        return OEM_ERR_FAIL;
    }

    ret = OEM_ERR_OK;

    return ret;
}

/*
 * oem-poe put <HEX:byte0> <HEX:byte1> <HEX:byte2> <HEX:byte3> <HEX:byte4>
 * <HEX:byte5> <HEX:byte6> <HEX:byte7> <HEX:byte8> <HEX:byte9> <HEX:byte10>
 */
cparser_result_t cparser_cmd_oem_poe_put_byte0_byte1_byte2_byte3_byte4_byte5_byte6_byte7_byte8_byte9_byte10(
    cparser_context_t *context, uint32_t *byte0_ptr, uint32_t *byte1_ptr, uint32_t *byte2_ptr, uint32_t *byte3_ptr,
    uint32_t *byte4_ptr, uint32_t *byte5_ptr, uint32_t *byte6_ptr, uint32_t *byte7_ptr, uint32_t *byte8_ptr,
    uint32_t *byte9_ptr, uint32_t *byte10_ptr)
{
    int fd;
    uint8_t tx[FRAME_LEN] = {(uint8_t)(*byte0_ptr), (uint8_t)(*byte1_ptr),  (uint8_t)(*byte2_ptr),
                             (uint8_t)(*byte3_ptr), (uint8_t)(*byte4_ptr),  (uint8_t)(*byte5_ptr),
                             (uint8_t)(*byte6_ptr), (uint8_t)(*byte7_ptr),  (uint8_t)(*byte8_ptr),
                             (uint8_t)(*byte9_ptr), (uint8_t)(*byte10_ptr), 0};
    uint8_t rx[64] = {0};
    int ret = OEM_ERR_FAIL;
    int tx_ret, total;
    uint8_t sum;

    /* calculate the checksum for byte 0 to byte 11 and save result to byte 12
     */
    tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);

    dump_hex("TX", tx, FRAME_LEN);

    if (get_board_type() == BOARD_TYPE_RTK_EVB) {
        fd = open(UART_DEV_RTK_EVB, O_RDWR | O_NOCTTY);
    } else {
        fd = open(UART_DEV, O_RDWR | O_NOCTTY);
    }
    if (fd < 0) {
        perror("open");
        goto end;
    }

    if (uart_init(fd) != OEM_ERR_OK) {
        close(fd);
        goto end;
    }

    tcflush(fd, TCIFLUSH);

    /* send rquest frame */
    tx_ret = write(fd, tx, FRAME_LEN);
    if (tx_ret != FRAME_LEN) {
        perror("poe uart write error");
        close(fd);
        goto end;
    }

    /* Realtek document mentioned the command write/read internal > 50ms */
    usleep(50000);

    /* read response frame */
    memset(rx, 0, sizeof(rx));
    total = read_with_timeout(fd, rx, FRAME_LEN);
    if (total <= 0) {
        printf("ERROR: no response\n");
        close(fd);
        goto end;
    }

    dump_hex("RX", rx, total);

    if (total == FRAME_LEN) {
        sum = calc_checksum(rx, FRAME_LEN - 1);

        if (sum != rx[11]) {
            printf("Checksum FAIL (calc=%02X rx=%02X)\n", sum, rx[11]);
        }
    } else {
        printf("Incomplete frame (%d bytes)\n", total);
    }

    close(fd);

    ret = OEM_ERR_OK;

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-poe init
 */
cparser_result_t cparser_cmd_oem_poe_init(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;

    ret = oem_poe_init();

    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-poe set port <UINT:port> ( on | off )
 */
cparser_result_t cparser_cmd_oem_poe_set_port_port_on_off(cparser_context_t *context, uint32_t *port_ptr)
{
    int ret = OEM_ERR_FAIL;
    uint32_t port = *port_ptr;
    uint32_t enable = (TOKEN_CHAR(4, 1) == 'n') ? 1 : 0;

    if (port < 0 || port > 7) {
        printf("Invalid port: %u\n", port);
        goto end;
    }

    printf("Setting PoE port %u %s\n", port, enable ? "ON" : "OFF");

    ret = oem_poe_set_port(port, enable);
    if (ret != OEM_ERR_OK) {
        printf("oem_pse_set_port failed\n");
        goto end;
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-poe set port all ( on | off )
 */
 cparser_result_t cparser_cmd_oem_poe_set_port_all_on_off(cparser_context_t *context)
 {
     int ret = OEM_ERR_FAIL;
     uint32_t enable = (TOKEN_CHAR(4, 1) == 'n') ? 1 : 0;

     printf("Setting PoE all ports %s\n", enable ? "ON" : "OFF");

     ret = oem_poe_set_all_ports(enable);
     if (ret != OEM_ERR_OK) {
         printf("oem_pse_set_all_ports failed\n");
         goto end;
     }

     ret = OEM_ERR_OK;
 end:
     OEM_RESULT_PRINT(ret);
     return ret;
 }

 /*
  * oem-poe get port <UINT:port> status
  */
cparser_result_t cparser_cmd_oem_poe_get_port_port_status(cparser_context_t *context, uint32_t *port_ptr)
{
    int ret = OEM_ERR_FAIL;
    uint32_t port = *port_ptr;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};
    char status[32] = {0};

    if (port < 0 || port > 7) {
        printf("Invalid port: %u\n", port);
        goto end;
    }

    for(int i = 0; i < FRAME_LEN - 1; i++) {
        tx[i] = 0xFF;
    }

    tx[0] = POE_CMD_PORT_STATUS_GET;
    tx[1] = 0x0;
    tx[2] = port;
    tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);

    ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
    if (ret != OEM_ERR_OK) {
        printf("poe_uart_txrx failed\n");
        goto end;
    }

    if (rx[2] != port) {
        printf("poe get port status error: %02X\n", rx[2]);
        ret = OEM_ERR_FAIL;
        goto end;
    }

    switch (rx[3]) {
        case 0x0:
            sprintf(status, "Disabled");
            break;
        case 0x1:
            sprintf(status, "Searching");
            break;
        case 0x2:
            sprintf(status, "Delivering Power");
            break;
        case 0x4:
            sprintf(status, "Fault");
            break;
        case 0x6:
            sprintf(status, "Requesting Power");
            break;
        default:
            sprintf(status, "Unknown");
            break;
    }

    printf("PoE Port %u status: %s (0x%02X)\n", port, status, rx[3]);

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

 /*
  * oem-poe get port all status
  */
cparser_result_t cparser_cmd_oem_poe_get_port_all_status(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};

    for(int i = 0; i < FRAME_LEN - 1; i++) {
        tx[i] = 0xFF;
    }

    printf("PoE Port Status:\n");
    for (int port = 0; port < 8; port++) {
        char status[32] = {0};

        tx[0] = POE_CMD_PORT_STATUS_GET;
        tx[1] = 0x0;
        tx[2] = port;
        tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);
        ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
        if (ret != OEM_ERR_OK) {
            printf("poe_uart_txrx failed\n");
            ret = OEM_ERR_FAIL;
            goto end;
        }

        if (rx[2] != port) {
            printf("poe get port status error: %02X\n", rx[2]);
            ret = OEM_ERR_FAIL;
            goto end;
        }

        switch (rx[3]) {
            case 0x0:
                sprintf(status, "Disabled");
                break;
            case 0x1:
                sprintf(status, "Searching");
                break;
            case 0x2:
                sprintf(status, "Delivering Power");
                break;
            case 0x4:
                sprintf(status, "Fault");
                break;
            case 0x6:
                sprintf(status, "Requesting Power");
                break;
            default:
                sprintf(status, "Unknown");
                break;
        }

        printf("  Port %d: %s\n", port, status);

        usleep(20000);
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

 /*
  * oem-poe get port <UINT:port> measurement
  */
cparser_result_t cparser_cmd_oem_poe_get_port_port_measurement(cparser_context_t *context, uint32_t *port_ptr)
{
    int ret = OEM_ERR_FAIL;
    uint32_t port = *port_ptr;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};
    uint16_t raw_vol, raw_cur, raw_temp, raw_power;
    float port_vol, port_cur, port_temp, port_power;

    if (port < 0 || port > 7) {
        printf("Invalid port: %u\n", port);
        goto end;
    }

    for(int i = 0; i < FRAME_LEN - 1; i++) {
        tx[i] = 0xFF;
    }

    tx[0] = POE_CMD_PORT_MEASURE_GET;
    tx[1] = 0x0;
    tx[2] = port;
    tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);

    ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
    if (ret != OEM_ERR_OK) {
        printf("poe_uart_txrx failed\n");
        goto end;
    }

    if (rx[2] != port) {
        printf("poe get port measurement error: %02X\n", rx[2]);
        ret = OEM_ERR_FAIL;
        goto end;
    }

    /* Calculate the port voltage */
    raw_vol = ((rx[3] << 8) | rx[4]);
    port_vol =  raw_vol * 0.06445f;

    /* Calculate the port current */
    raw_cur = ((rx[5] << 8) | rx[6]);
    port_cur = raw_cur * 0.001f;

    /* Calculate the port temperature */
    raw_temp = ((rx[7] << 8) | rx[8]);
    port_temp = (raw_temp - 120.0f) * (-1.25f) + 125.0f;

    /* Calculate the port power */
    raw_power = ((rx[9] << 8) | rx[10]);
    port_power = raw_power * 0.1f;

    printf("PoE Port %u measurement:\n", port);
    printf("  Voltage: %.2f V\n", port_vol);
    printf("  Current: %.2f A\n", port_cur);
    printf("  Temperature: %.2f C\n", port_temp);
    printf("  Power: %.2f W\n", port_power);

    ret = OEM_ERR_OK;

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

 /*
  * oem-poe get global
  */
cparser_result_t cparser_cmd_oem_poe_get_global(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint8_t tx[FRAME_LEN] = {0};
    uint8_t rx[FRAME_LEN] = {0};

    for(int i = 0; i < FRAME_LEN - 1; i++) {
        tx[i] = 0xFF;
    }

    tx[0] = POE_CMD_GLOBAL_STATUS_GET;
    tx[1] = 0x0;
    tx[FRAME_LEN - 1] = calc_checksum(tx, FRAME_LEN - 1);

    ret = poe_uart_txrx(tx, FRAME_LEN, rx, FRAME_LEN);
    if (ret != OEM_ERR_OK) {
        printf("poe_uart_txrx failed\n");
        goto end;
    }

    printf("PoE Global Status:\n");
    printf("  Max Ports: %u\n", rx[3]);
    printf("  Port Map: 0x%02X\n", rx[4]);
    printf("  Device ID: 0x%04X\n", (rx[5] << 8) | rx[6]);
    printf("  Software Version: %02X%02X\n", rx[7], rx[10]);
    printf("  MCU Type: 0x%02X\n", rx[8]);
    printf("  Config Status: 0x%02X\n", rx[9]);

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
