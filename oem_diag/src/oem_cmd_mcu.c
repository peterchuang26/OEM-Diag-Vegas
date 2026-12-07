/* -------------------------------------------------------------------------
 * System headers
 * ------------------------------------------------------------------------- */
#include <common/sdk_autoconf.h> /* Auto-generated: chip model #defines   */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/i2c-dev.h>

/* -------------------------------------------------------------------------
 * SDK / driver headers
 * ------------------------------------------------------------------------- */
#include <common/rt_type.h>
#include <common/rt_error.h>
#include <common/debug/rt_log.h>
#include <osal/print.h>
#include <ioal/mem32.h>
#include <hal/common/halctrl.h>
#include <hwp/hw_profile.h>
#include <drv/generalCtrl_gpio.h>
#include <rtk/switch.h>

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

enum temp_type {
    TEMP_CPU,
    TEMP_MAC,
    TEMP_DDR,
    TEMP_ENV
};

static int is_hex_byte(const char *s)
{
    return (s != NULL) && (strlen(s) == 2) && isxdigit((unsigned char)s[0]) && isxdigit((unsigned char)s[1]);
}

#define VERSION_SIZE 256

cparser_result_t cparser_cmd_oem_mcu_get_version(cparser_context_t *context)
{
    FILE *fp;
    char cmd[64];
    char line[512];
    unsigned char mcu_ver[16];
    char offset_str[4];
    int offset, i;
    int xx_count = 0;
    int byte_count = 0;
    char *token;
    char *endptr;
    int ret = OEM_ERR_FAIL;

    memset(mcu_ver, 0, sizeof(mcu_ver));

    snprintf(cmd, sizeof(cmd), "i2cdump -y 0 0x20 2>&1");

    fp = popen(cmd, "r");
    if (NULL == fp) {
        printf("Error: cannot execute i2cdump\n");
        goto end;
    }

    /* Read i2cdump output */
    if (strstr(fgets(line, sizeof(line), fp), "can't open") != NULL) {
        printf("Error: i2c bus 0 not available\n");
        goto end;
    }
    fgets(line, sizeof(line), fp);

    offset_str[0] = line[0];
    offset_str[1] = line[1];
    offset_str[2] = '\0';
    offset = (int)strtol(offset_str, &endptr, 16);

    token = strtok(line + 3, " \t\r\n");
    /* Jump over register 0x00*/
    token = strtok(NULL, " \t\r\n");

    for (i = 0; i < 3 && token != NULL; i++) {
        int index = offset + i;

        /* Check for "XX" (unreadable) or valid hex byte */
        if (strcmp(token, "XX") == 0 || strcmp(token, "xx") == 0) {
            xx_count++;
        } else if (is_hex_byte(token) && index >= 0 && index < VERSION_SIZE) {
            mcu_ver[index] = (unsigned char)strtol(token, &endptr, 16);
            byte_count++;
        }

        /* Change to the next token */
        token = strtok(NULL, " \t\r\n");
    }

    if (byte_count == 3) {
        printf("MCU FW Version: %u.%u.%u\n", (unsigned int)mcu_ver[0], (unsigned int)mcu_ver[1],
               (unsigned int)mcu_ver[2]);
    } else if (byte_count == 0 && xx_count > 0) {
        printf("All data are XX. No valid MCU version data.\n");
        goto end;
    } else {
        printf("Parse failed or partial data.\n");
        printf("Expected %d bytes, got %d bytes.\n", 3, byte_count);
        goto end;
    }
    ret = OEM_ERR_OK;

end:
    if (fp != NULL) {
        pclose(fp);
        fp = NULL;
    }
    OEM_RESULT_PRINT(ret);
    return ret;
}

static cparser_result_t mcu_get_temp(enum temp_type type)
{
    FILE *fp = NULL;
    char cmd[64];
    char line[512];
    unsigned char data[8] = {0};
    unsigned int value[4] = {0};
    char *token;
    char *endptr;
    int i;
    int byte_count = 0;
    int xx_count = 0;
    int ret = OEM_ERR_FAIL;

    snprintf(cmd, sizeof(cmd), "i2cdump -y 0 0x20 2>&1");

    fp = popen(cmd, "r");
    if (fp == NULL) {
        printf("Error: cannot execute i2cdump\n");
        goto end;
    }

    if (fgets(line, sizeof(line), fp) == NULL) {
        printf("Error: failed to read i2cdump output\n");
        goto end;
    }

    if (strstr(line, "can't open") != NULL) {
        printf("Error: i2c bus 0 not available\n");
        goto end;
    }

    fgets(line, sizeof(line), fp);

    token = strtok(line + 3, " \t\r\n");

    /* Skip register 0x00 ~ 0x04 */
    for (i = 0; i < 5 && token != NULL; i++) {
        token = strtok(NULL, " \t\r\n");
    }

    /* Read register 0x05 ~ 0x0C */
    for (i = 0; i < 8 && token != NULL; i++) {
        if (strcmp(token, "XX") == 0 || strcmp(token, "xx") == 0) {
            xx_count++;
        } else if (is_hex_byte(token)) {
            data[i] = (unsigned char)strtol(token, &endptr, 16);
            byte_count++;
        }

        token = strtok(NULL, " \t\r\n");
    }

    if (byte_count == 8) {
        value[0] = ((unsigned int)data[0] << 8) | data[1]; // CPU
        value[1] = ((unsigned int)data[2] << 8) | data[3]; // MAC
        value[2] = ((unsigned int)data[4] << 8) | data[5]; // DDR
        value[3] = ((unsigned int)data[6] << 8) | data[7]; // ENV

        switch (type) {
        case TEMP_CPU:
            printf("CPU TEMP: %.1f℃\n", value[0] / 10.0);
            break;

        case TEMP_MAC:
            printf("MAC TEMP: %.1f℃\n", value[1] / 10.0);
            break;

        case TEMP_DDR:
            printf("DDR TEMP: %.1f℃\n", value[2] / 10.0);
            break;

        case TEMP_ENV:
            printf("ENV TEMP: %.1f℃\n", value[3] / 10.0);
            break;
        }
        ret = OEM_ERR_OK;

    } else if (byte_count == 0 && xx_count > 0) {
        printf("All data are XX. No valid data.\n");
        goto end;
    } else {
        printf("Parse failed or partial data.\n");
        printf("Expected 8 bytes, got %d bytes.\n", byte_count);
        goto end;
    }

end:
    if (fp != NULL) {
        pclose(fp);
    }

    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_mcu_get_temp_cpu(cparser_context_t *context) { return mcu_get_temp(TEMP_CPU); }

cparser_result_t cparser_cmd_oem_mcu_get_temp_mac(cparser_context_t *context) { return mcu_get_temp(TEMP_MAC); }

cparser_result_t cparser_cmd_oem_mcu_get_temp_ddr(cparser_context_t *context) { return mcu_get_temp(TEMP_DDR); }

cparser_result_t cparser_cmd_oem_mcu_get_temp_env(cparser_context_t *context) { return mcu_get_temp(TEMP_ENV); }

cparser_result_t cparser_cmd_oem_mcu_set_fan_speed_fan_speed(cparser_context_t *context, uint32_t *fan_speed_ptr)
{
    char cmd[64];
    int ret = OEM_ERR_FAIL;
    uint32_t fan_speed;

    if (fan_speed_ptr == NULL) {
        printf("Fan speed is required\n");
        goto end;
    }

    fan_speed = *fan_speed_ptr;

    if (fan_speed > 100) {
        printf("Invalid fan speed: %u%%\n", fan_speed);
        printf("Valid range from 0%% to 100%%\n");
        goto end;
    }

    snprintf(cmd, sizeof(cmd), "i2cset -y 0 0x20 0x0E %u", fan_speed);
    printf("Set fan speed to %u%%\n", fan_speed);

    if (system(cmd) != 0) {
        printf("Error: failed to set fan speed\n");
        goto end;
    }

    ret = OEM_ERR_OK;

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_mcu_get_fan_speed(cparser_context_t *context)
{
    FILE *fp = NULL;
    char cmd[64];
    char line[512];
    unsigned int fan_speed = 0;
    char *token;
    char *endptr;
    int byte_count = 0;
    int xx_count = 0;
    int i;
    int ret = OEM_ERR_FAIL;

    snprintf(cmd, sizeof(cmd), "i2cdump -y 0 0x20 2>&1");
    fp = popen(cmd, "r");
    if (fp == NULL) {
        printf("Error: cannot execute i2cdump\n");
        goto end;
    }

    if (fgets(line, sizeof(line), fp) == NULL) {
        printf("Error: failed to read i2cdump output\n");
        goto end;
    }

    if (strstr(line, "can't open") != NULL) {
        printf("Error: i2c bus 0 not available\n");
        goto end;
    }

    /* Read i2cdump 00: line output*/
    fgets(line, sizeof(line), fp);

    /* Skip "00:" */
    token = strtok(line + 3, " \t\r\n");

    /* Skip register 0x00 ~ 0x0D*/
    for (i = 0; i < 0x0E && token != NULL; i++) {
        token = strtok(NULL, " \t\r\n");
    }

    if (token == NULL) {
        printf("Parse failed: register 0x0E not found\n");
        goto end;
    }

    if (strcmp(token, "XX") == 0 || strcmp(token, "xx") == 0) {
        xx_count++;
    } else if (is_hex_byte(token)) {
        fan_speed = (unsigned int)strtol(token, &endptr, 16);
        byte_count++;
    }

    if (byte_count == 1) {
        printf("Fan speed percentage: %u%%\n", fan_speed);
        ret = OEM_ERR_OK;
    } else if (byte_count == 0 && xx_count > 0) {
        printf("Fan speed data is XX\n");
        goto end;
    } else {
        printf("Parse failed\n");
        printf("Expected 1 byte, got %d byte\n", byte_count);
        goto end;
    }

    /* Read i2cdump 10: line output */
    if (fgets(line, sizeof(line), fp) != NULL) {
        unsigned char data[2] = {0};
        unsigned int fan_rpm = 0;
        char *token;
        char *endptr;
        byte_count = 0;

        token = strtok(line + 3, " \t\r\n");

        for (i = 0; i < 2 && token != NULL; i++) {
            if (is_hex_byte(token)) {
                data[i] = (unsigned int)strtol(token, &endptr, 16);
                byte_count++;
            }
            token = strtok(NULL, " \t\r\n");
        }

        if (byte_count == 2) {
            fan_rpm = ((unsigned int)data[0] << 8) | data[1];

            printf("Fan RPM: %u\n", fan_rpm);
        }
    }

end:
    if (fp != NULL) {
        pclose(fp);
        fp = NULL;
    }

    OEM_RESULT_PRINT(ret);
    return ret;
}

/* -------------------------------------------------------------------------
 * MCU firmware upgrade (via bootloader over I2C)
 * ------------------------------------------------------------------------- */
#define MCU_I2C_DEV          "/dev/i2c-0"
#define MCU_I2C_ADDR         0x20
#define MCU_UPGRADE_TMP_FILE "/tmp/mcu_app.bin"

#define MCU_REG_CMD          0x20
#define MCU_REG_FLASH_ADDR0  0x21 /* 0x21 ~ 0x24 */
#define MCU_REG_FLASH_STATUS 0x25
#define MCU_REG_FW_BLOCK     0x30
#define MCU_REG_FW_CHECKSUM0 0x31 /* 0x31 ~ 0x34 */
#define MCU_REG_VENDOR_CMD   0x50

#define MCU_VENDOR_ENTER_BL 0xF1
#define MCU_CMD_ERASE_APP   0xB1
#define MCU_CMD_JUMP_APP    0xB2
#define MCU_CMD_VERIFY_APP  0xB3

#define MCU_STATUS_BUSY 0xFF
#define MCU_STATUS_OK   0x00

#define MCU_APP_BASE     0x08008000UL
#define MCU_APP_SIZE     (224UL * 1024UL)
#define MCU_BLOCK_SIZE   128U
#define MCU_PROGRAM_UNIT 8U /* BL_FLASH_PROGRAM_UNIT */

#define MCU_POLL_INTERVAL_US 25000
#define MCU_TIMEOUT_MS       5000

static int mcu_reg_write(int fd, uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};

    if (write(fd, buf, sizeof(buf)) != (ssize_t)sizeof(buf)) {
        printf("Error: i2c write reg 0x%02X failed: %s\n", reg, strerror(errno));
        return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}

static int mcu_reg_read(int fd, uint8_t reg, uint8_t *value)
{
    if (write(fd, &reg, 1) != 1 || read(fd, value, 1) != 1) {
        printf("Error: i2c read reg 0x%02X failed: %s\n", reg, strerror(errno));
        return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}

static int mcu_wait_status_ok(int fd)
{
    uint8_t status;
    int waited_us;

    for (waited_us = 0; waited_us < MCU_TIMEOUT_MS * 1000; waited_us += MCU_POLL_INTERVAL_US) {
        if (mcu_reg_read(fd, MCU_REG_FLASH_STATUS, &status) != OEM_ERR_OK) {
            return OEM_ERR_FAIL;
        }
        if (status == MCU_STATUS_OK) {
            return OEM_ERR_OK;
        }
        if (status != MCU_STATUS_BUSY) {
            printf("\nError: MCU operation failed, status=0x%02X\n", status);
            return OEM_ERR_FAIL;
        }
        usleep(MCU_POLL_INTERVAL_US);
    }

    printf("\nError: MCU operation timeout\n");
    return OEM_ERR_FAIL;
}

/* Set status BUSY, issue command, then wait for MCU to finish */
static int mcu_run_cmd(int fd, uint8_t cmd)
{
    if (mcu_reg_write(fd, MCU_REG_FLASH_STATUS, MCU_STATUS_BUSY) != OEM_ERR_OK ||
        mcu_reg_write(fd, MCU_REG_CMD, cmd) != OEM_ERR_OK) {
        return OEM_ERR_FAIL;
    }
    return mcu_wait_status_ok(fd);
}

/* Write 32-bit value to 4 consecutive registers */
static int mcu_write_u32(int fd, uint8_t base_reg, uint32_t value)
{
    int i;

    for (i = 0; i < 4; i++) {
        if (mcu_reg_write(fd, base_reg + i, (value >> (8 * i)) & 0xFF) != OEM_ERR_OK) {
            return OEM_ERR_FAIL;
        }
    }
    return OEM_ERR_OK;
}

static int mcu_program_block(int fd, uint32_t addr, const uint8_t *data, uint32_t len)
{
    uint8_t buf[1 + MCU_BLOCK_SIZE];

    if (mcu_write_u32(fd, MCU_REG_FLASH_ADDR0, addr) != OEM_ERR_OK ||
        mcu_reg_write(fd, MCU_REG_FLASH_STATUS, MCU_STATUS_BUSY) != OEM_ERR_OK) {
        return OEM_ERR_FAIL;
    }

    buf[0] = MCU_REG_FW_BLOCK;
    memcpy(&buf[1], data, len);
    if (write(fd, buf, len + 1) != (ssize_t)(len + 1)) {
        printf("Error: i2c write block failed: %s\n", strerror(errno));
        return OEM_ERR_FAIL;
    }

    return mcu_wait_status_ok(fd);
}

/* Read the image into memory, padded with 0xFF to the MCU program unit */
static uint8_t *mcu_load_image(const char *filename, uint32_t *size, uint32_t *padded_size)
{
    uint64_t file_size = oem_get_file_size(filename);
    uint32_t padded;
    uint8_t *buf;
    FILE *fp;

    if (file_size == 0 || file_size > MCU_APP_SIZE) {
        printf("Error: invalid image size %lu (max %lu)\n", (unsigned long)file_size, MCU_APP_SIZE);
        return NULL;
    }

    padded = ((uint32_t)file_size + MCU_PROGRAM_UNIT - 1) & ~(MCU_PROGRAM_UNIT - 1);
    buf = malloc(padded);
    if (buf == NULL) {
        printf("Error: out of memory\n");
        return NULL;
    }

    memset(buf, 0xFF, padded);

    fp = fopen(filename, "rb");
    if (fp == NULL || fread(buf, 1, file_size, fp) != file_size) {
        printf("Error: cannot read %s\n", filename);
        if (fp != NULL) {
            fclose(fp);
        }
        free(buf);
        return NULL;
    }
    fclose(fp);

    *size = (uint32_t)file_size;
    *padded_size = padded;
    return buf;
}

static int mcu_upgrade_image(const char *filename)
{
    uint32_t size = 0;
    uint32_t padded_size = 0;
    uint32_t checksum = 0;
    uint32_t offset;
    uint32_t len;
    uint8_t *fw;
    int fd = -1;
    int ret = OEM_ERR_FAIL;

    fw = mcu_load_image(filename, &size, &padded_size);
    if (fw == NULL) {
        return OEM_ERR_FAIL;
    }

    /* Checksum covers the 0xFF padding as well */
    for (offset = 0; offset < padded_size; offset++) {
        checksum += fw[offset];
    }
    printf("FW size = %u bytes, checksum = 0x%08X\n", size, checksum);

    fd = open(MCU_I2C_DEV, O_RDWR);
    if (fd < 0) {
        printf("Error: cannot open %s: %s\n", MCU_I2C_DEV, strerror(errno));
        goto end;
    }
    if (ioctl(fd, I2C_SLAVE, MCU_I2C_ADDR) < 0) {
        printf("Error: cannot set i2c slave 0x%02X: %s\n", MCU_I2C_ADDR, strerror(errno));
        goto end;
    }

    printf("Enter Bootloader...\n");
    if (mcu_reg_write(fd, MCU_REG_VENDOR_CMD, MCU_VENDOR_ENTER_BL) != OEM_ERR_OK) {
        goto end;
    }
    sleep(1); /* wait for MCU reset */

    printf("Erase Application...\n");
    if (mcu_run_cmd(fd, MCU_CMD_ERASE_APP) != OEM_ERR_OK) {
        printf("Error: erase failed\n");
        goto end;
    }

    for (offset = 0; offset < padded_size; offset += len) {
        len = padded_size - offset;
        if (len > MCU_BLOCK_SIZE) {
            len = MCU_BLOCK_SIZE;
        }

        if (mcu_program_block(fd, MCU_APP_BASE + offset, &fw[offset], len) != OEM_ERR_OK) {
            printf("\nError: program failed @0x%08lX\n", MCU_APP_BASE + offset);
            goto end;
        }

        printf("\r%3u%%", (unsigned int)(((uint64_t)(offset + len) * 100) / padded_size));
        fflush(stdout);
    }
    printf("\n");

    printf("Verify Application...\n");
    if (mcu_write_u32(fd, MCU_REG_FW_CHECKSUM0, checksum) != OEM_ERR_OK ||
        mcu_run_cmd(fd, MCU_CMD_VERIFY_APP) != OEM_ERR_OK) {
        printf("Error: verify failed\n");
        goto end;
    }

    printf("Jump to Application...\n");
    if (mcu_reg_write(fd, MCU_REG_CMD, MCU_CMD_JUMP_APP) != OEM_ERR_OK) {
        goto end;
    }

    ret = OEM_ERR_OK;

end:
    if (fd >= 0) {
        close(fd);
    }
    free(fw);
    return ret;
}

/* CLI Command: oem-mcu upgrade <STRING:filename> tftp <STRING:server_ip> */
cparser_result_t cparser_cmd_oem_mcu_upgrade_filename_tftp_server_ip(cparser_context_t *context, char **filename_ptr,
                                                                     char **server_ip_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !filename_ptr || !*filename_ptr || !server_ip_ptr || !*server_ip_ptr) {
        printf("Error: Invalid parameters\n");
        goto end;
    }

    printf("Downloading %s from %s ...\n", *filename_ptr, *server_ip_ptr);
    if (oem_tftp_download(*filename_ptr, MCU_UPGRADE_TMP_FILE, *server_ip_ptr) != OEM_ERR_OK) {
        printf("Error: TFTP download failed\n");
        goto end;
    }

    ret = mcu_upgrade_image(MCU_UPGRADE_TMP_FILE);
    unlink(MCU_UPGRADE_TMP_FILE);

    if (ret == OEM_ERR_OK) {
        printf("MCU upgrade success...\n");
    } else {
        printf("MCU upgrade failed...\n");
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}