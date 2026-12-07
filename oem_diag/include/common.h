#pragma once
#include <stddef.h>
#include <stdint.h>
#include <parser/cparser.h>

typedef enum {
    BOARD_TYPE_UNKNOWN = -1,
    BOARD_TYPE_24P = 0,
    BOARD_TYPE_48P,
    BOARD_TYPE_RTK_EVB,
} board_type_t;

typedef enum oem_error_common_e {
    OEM_ERR_FAIL = -1,
    OEM_ERR_OK = 0,
} oem_error_common_t;

#define OEM_RESULT_PRINT(res)                                                                                          \
    do {                                                                                                               \
        const char *str;                                                                                               \
        switch (res) {                                                                                                 \
        case OEM_ERR_OK:                                                                                               \
            str = "PASS";                                                                                              \
            break;                                                                                                     \
        case OEM_ERR_FAIL:                                                                                             \
            str = "FAIL";                                                                                              \
            break;                                                                                                     \
        default:                                                                                                       \
            str = "UNKNOWN";                                                                                           \
            break;                                                                                                     \
        }                                                                                                              \
        printf("RESULT: %s\n", str);                                                                                   \
    } while (0)

#ifndef BIT
#define BIT(n) (1U << (n))
#endif

#define BIT_MASK_RANGE(lo, hi) ((uint32_t)((((1ULL << ((hi) - (lo) + 1)) - 1ULL) << (lo))))

#define FIELD_PREP(mask, val) (((uint32_t)(val) << __builtin_ctz(mask)) & (mask))

#define FIELD_GET(mask, reg) (((reg) & (mask)) >> __builtin_ctz(mask))

#define UBOOT_ENV_SIZE 0x20000

/* Hardware unit IDs */
#define OEM_CPU_UNIT 0 /* RTL8285  (CPU, ARM Cortex-A55)          */
#define OEM_MAC_UNIT 1 /* RTL8382B/RTL9313 (MAC Switch)           */
#define UNIT_ID_8285 0
#define UNIT_ID_8382 1
#define UNIT_ID_9313 1

/* CPU Register */
/* RTL8285 */
#define CPU_8285_PWM3_CTRL_REG 0x0124
#define CPU_8285_PWM3_CTRL__PWM3_OE         BIT(11)
#define CPU_8285_PWM3_CTRL__PWM3_DUTY_RATIO BIT_MASK_RANGE(3, 10)
#define CPU_8285_PWM3_CTRL__PWM3_CLK_SEL    BIT_MASK_RANGE(0, 2)

#define CPU_8285_IO_CTRL_1_REG 0x4BF4
#define CPU_8285_IO_CTRL_1__GPIO20_FUNC_SEL BIT_MASK_RANGE(14, 15)

#define CPU_8285_IO_CTRL_2_REG 0x4BF8
#define CPU_8285_IO_CTRL_2__GPIO38_FUNC_SEL BIT_MASK_RANGE(18, 19)
#define CPU_8285_IO_CTRL_2__GPIO39_FUNC_SEL BIT_MASK_RANGE(20, 21)

/* MAC register */
/* RTL8382 */
#define MAC_8382_INTF_SEL_CTRL_REG             0x78D8
#define MAC_8382_INTF_SEL_CTRL__GPIO0_FUNC_SEL BIT(0)
#define MAC_8382_INTF_SEL_CTRL__GPIO1_FUNC_SEL BIT_MASK_RANGE(1, 2)
#define MAC_8382_INTF_SEL_CTRL__GPIO2_FUNC_SEL BIT_MASK_RANGE(3, 4)
#define MAC_8382_INTF_SEL_CTRL__GPIO3_FUNC_SEL BIT_MASK_RANGE(5, 6)

#define MAC_8382_EXT_GPIO_GLB_CTRL_REG                    0x42B8
#define MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX5_EN      BIT(0)
#define MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_EN      BIT(1)
#define MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX5_ACC_MOD BIT(2)
#define MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_ACC_MOD BIT(3)

#define MAC_8382_EXT_GPIO_DIR_CTRL_1_REG  0x42C0
#define MAC_8382_EXT_GPIO_DIR_CTRL_2_REG  0x42C4
#define MAC_8382_EXT_GPIO_DIR_CTRL_3_REG  0x42C3
#define MAC_8382_EXT_GPIO_DATA_CTRL_1_REG 0x42CC
#define MAC_8382_EXT_GPIO_DATA_CTRL_2_REG 0x42D0
#define MAC_8382_EXT_GPIO_DATA_CTRL_3_REG 0x42D4

#define MAC_8382_RST_GLB_CTRL_1_REG 0x14
#define MAC_8382_RST_GLB_CTRL_1__SW_CPU_RST BIT(10)

/* RTL9313 */
#define MAC_9313_EXT_GPIO_GLB_CTRL_REG                    0x07D4
#define MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX5_EN      BIT(0)
#define MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_EN      BIT(1)
#define MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX5_ACC_MOD BIT(2)
#define MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_ACC_MOD BIT(3)
#define MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_EN           BIT(8)

#define MAC_9313_EXT_GPIO_DIR_CTRL_1_REG  0x07DC
#define MAC_9313_EXT_GPIO_DIR_CTRL_2_REG  0x07E0
#define MAC_9313_EXT_GPIO_DIR_CTRL_3_REG  0x07E4
#define MAC_9313_EXT_GPIO_DATA_CTRL_1_REG 0x07E8
#define MAC_9313_EXT_GPIO_DATA_CTRL_2_REG 0x07EC
#define MAC_9313_EXT_GPIO_DATA_CTRL_3_REG 0x07F0


/* MTD Partition */
#define PART_NAME_LOADER     "LOADER"
#define PART_NAME_BDINFO     "BDINFO"
#define PART_NAME_SYSINFO    "SYSINFO"
#define PART_NAME_JFFS2_CFG  "JFFS2_CFG"
#define PART_NAME_JFFS2_LOG  "JFFS2_LOG"
#define PART_NAME_RUNTIME    "RUNTIME"
#define PART_NAME_RUNTIME2   "RUNTIME2"
#define RW_DEV_MTD_LOADER    "/dev/mtd0"
#define RW_DEV_MTD_BDINFO    "/dev/mtd2"
#define RW_DEV_MTD_SYSINFO   "/dev/mtd4"
#define RW_DEV_MTD_JFFS2_CFG "/dev/mtd6"
#define RW_DEV_MTD_JFFS2_LOG "/dev/mtd8"
#define RW_DEV_MTD_RUNTIME   "/dev/mtd10"
#define RW_DEV_MTD_RUNTIME2  "/dev/mtd12"

int get_board_type(void);
int reg_read_field(uint32_t unit, uint32_t addr, uint32_t mask, uint32_t *pField_val);
int reg_write_field(uint32_t unit, uint32_t addr, uint32_t mask, uint32_t field_val);
int oem_parse_size(const char *size_str, uint64_t *bytes);
int oem_get_available_memory_kb(uint64_t *available_kb);
int oem_get_total_memory_kb(uint64_t *total_kb);
int oem_verify_data(const char *source, const char *destination);
int oem_find_mtd_partition(const char *part_name, int *mtd_index, uint64_t *part_size);
int oem_tftp_download(const char *remote_file, const char *dest_file, const char *server_ip);
int oem_show_file_md5sum(const char *filename);
uint64_t oem_get_file_size(const char *filename);

/* Hex / dump helpers */
int oem_parse_hex_bytes(const char *str, uint8_t *buf, size_t buf_size, size_t *out_len);
void oem_dump_hex(uint64_t base, const uint8_t *buf, size_t len);

/*
 * EINTR handling (shared by oem_pwrite_all() / oem_pread_all())
 *
 * EINTR means the call was interrupted by a signal before any data was
 * transferred.  It is not an I/O error and says nothing about the flash
 * hardware, so the call is simply retried.  Partial transfers are reported
 * as a short count instead and are handled by advancing @done.
 *
 * Where it comes from on this platform:
 *   - The Realtek SPI NOR driver (drivers/mtd/spi-nor/controllers/spi_probe.c,
 *     sw_snof_mtd_read/write) and the Realtek SPI NAND driver
 *     (drivers/mtd/nand/spi/sw_mtd_nand.c) serialize the shared flash SPI bus
 *     with rtk_sw_flashSPISem_take(), i.e. down_interruptible().  If the bus
 *     is busy and a signal with a handler arrives (e.g. the SIGINT handlers
 *     installed by oem_cmd_cpu.c / oem_cmd_eth.c), the driver returns -EINTR
 *     before issuing any SPI command.  It returns -EINTR, not -ERESTARTSYS,
 *     so SA_RESTART does not restart the call; user space must retry.
 *   - Generic Linux spi-nor / NAND drivers and block devices (eMMC) wait with
 *     uninterruptible locks, so EINTR is not expected there.  The retry is
 *     still kept as standard POSIX practice.
 *
 * Retrying a write is safe even if mtdchar_write() had already programmed
 * part of the request before being interrupted (it then returns -EINTR
 * without the partial count, so the same bytes are written again): NOR
 * programming yields (old AND new), so re-programming identical data leaves
 * the result unchanged, and the MTD callers verify by read-back.
 *
 * The retry is unbounded, so Ctrl+C cannot abort a single call.  Callers
 * that must be interruptible should check a stop flag between erase blocks,
 * never in the middle of one.
 */

/* Raw I/O helpers (offset is an absolute byte offset; fd position unchanged) */
int oem_pwrite_all(int fd, const uint8_t *buf, size_t len, uint64_t offset);
int oem_pread_all(int fd, uint8_t *buf, size_t len, uint64_t offset);

/* Block device helpers */
#define OEM_RAW_PATTERN_MAX 64 /* max bytes of a raw-write data pattern */

int oem_validate_dev_path(const char *device);
int oem_blkdev_open_range(const char *device, int flags, uint64_t offset, uint64_t len);
int oem_blkdev_raw_read(const char *device, uint32_t offset, uint32_t nums);
int oem_blkdev_raw_write(const char *device, const char *data, uint32_t offset, uint32_t nums);
int oem_blkdev_raw_stress(const char *device, const char *data, uint32_t offset, uint32_t nums, uint32_t loops);

/*
 * MTD helpers - operate on /dev/mtdX char devices.
 *   oem_mtd_*      : flash-type independent helpers (internal to common.c)
 *   oem_mtd_nor_*  : SPI NOR flash (below)
 *   oem_mtd_nand_* : reserved for SPI NAND flash (bad blocks / ECC / OOB aware)
 */

/*
 * SPI NOR helpers - require an MTD_NORFLASH partition.
 *   raw_read   : read and hexdump
 *   raw_write  : program only (no read, no erase); result = old AND new, verified
 *   raw_update : read-modify-erase-write per erase block, preserves other data, verified
 *   raw_erase  : erase whole erase blocks (block index / count)
 *   raw_stress : loop of erase -> erase check -> write -> read back verify
 */
int oem_mtd_nor_raw_read(const char *device, uint32_t offset, uint32_t nums);
int oem_mtd_nor_raw_write(const char *device, const char *data, uint32_t offset, uint32_t nums);
int oem_mtd_nor_raw_update(const char *device, const char *data, uint32_t offset, uint32_t nums);
int oem_mtd_nor_raw_erase(const char *device, uint32_t block, uint32_t nums);
int oem_mtd_nor_raw_stress(const char *device, const char *data, uint32_t offset, uint32_t nums, uint32_t loops);
