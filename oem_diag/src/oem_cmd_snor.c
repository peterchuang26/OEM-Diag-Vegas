/*
 * Copyright (C) 2026
 * OEM Factory CLI - SPI NOR command handler
 *
 * Purpose :
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <fcntl.h>
#include <errno.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <common.h>

#define SNOR_MOUNT_POINT   "/mnt/snor"
#define SNOR_STRESS_SOURCE "/tmp/snor_stress_source.bin"
#define SNOR_STRESS_TARGET SNOR_MOUNT_POINT "/snor_stress_target.bin"
#define USE_MTDBLOCK       "/dev/mtdblock4" // JFFS2 LOG
#define USE_RAW_MTDCHAR     RW_DEV_MTD_JFFS2_CFG // /dev/mtd6

#define DBG_SNOR 1
#if DBG_SNOR
#define DBG_SNOR_PRINT(fmt, ...) printf(fmt, ##__VA_ARGS__)
#else
#define DBG_SNOR_PRINT(fmt, ...)                                                                                       \
    do {                                                                                                               \
    } while (0)
#endif

int oem_snor_stress_test(uint64_t size, uint32_t loops)
{
    FILE *fp;
    int ret = OEM_ERR_FAIL;
    char cmd[512];
    char device[32] = {0};
    size_t size_kb = 0;
    const char *tmp_source = SNOR_STRESS_SOURCE;
    const char *snor_target = SNOR_STRESS_TARGET;
    const char *mount_point = SNOR_MOUNT_POINT;
    int mounted = 0;
    int source_created = 0;

    if (loops == 0) {
        printf("Error: loops must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    /* Due to partition only 1M size, and to avoid excessive wear, limit the test file size with Kb test file */
    if (size > 900 * 1024) {
        printf("Error: size exceeds maximum limit of 900KB\n");
        return OEM_ERR_FAIL;
    }

    size_kb = size / (1024);
    DBG_SNOR_PRINT("Creating %lu KB test file...\n", size_kb);

    /* Step 1: Create mount point and mount device */
    DBG_SNOR_PRINT("Mounting SPI NOR test partition...\n");
    if (system("mkdir -p " SNOR_MOUNT_POINT) != 0) {
        printf("Error: failed to create mount point\n");
        ret = OEM_ERR_FAIL;
        goto cleanup;
    }

    snprintf(device, sizeof(device), "%s", USE_MTDBLOCK);
    snprintf(cmd, sizeof(cmd), "mount -t jffs2 -o rw,sync %s %s 2>&1", device, mount_point);
    if (system(cmd) != 0) {
        printf("Error: mount failed\n");
        ret = OEM_ERR_FAIL;
        goto cleanup;
    }
    mounted = 1;
    DBG_SNOR_PRINT("Mounted to %s\n", mount_point);

    for (uint32_t i = 0; i < loops; i++) {
        DBG_SNOR_PRINT("Starting stress test iteration %u...\n", i + 1);

        /* Step 2: Create random test file */
        snprintf(cmd, sizeof(cmd), "dd if=/dev/urandom of=%s bs=1K count=%lu 2>&1", tmp_source, size_kb);
        if (system(cmd) != 0) {
            printf("Error: failed to create test file\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }
        source_created = 1;

        /* Step 3: Write to SPI NOR device */
        DBG_SNOR_PRINT("Writing to SPI NOR device...\n");
        snprintf(cmd, sizeof(cmd), "dd if=%s of=%s bs=1K count=%lu conv=fsync 2>&1", tmp_source, snor_target, size_kb);
        if (system(cmd) != 0) {
            printf("Error: failed to write to SPI NOR device\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }

        sync();

        /* Step 4: Verify data integrity */
        DBG_SNOR_PRINT("Verifying data integrity...\n");
        ret = oem_verify_data(tmp_source, snor_target);
        if (ret == OEM_ERR_OK) {
            DBG_SNOR_PRINT("Data verified successfully\n");
        } else {
            printf("Error: Data mismatch detected\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }
#if 1 // Debug: Print MD5 checksums for verification
        fp = popen("md5sum " SNOR_STRESS_SOURCE " " SNOR_STRESS_TARGET, "r");
        if (fp != NULL) {
            char md5_line[256];
            while (fgets(md5_line, sizeof(md5_line), fp) != NULL) {
                printf("%s", md5_line);
            }
            pclose(fp);
        }
#endif
    }

cleanup:
    /* Step 6: Cleanup resources */
    DBG_SNOR_PRINT("Cleaning up...\n");

    /* Remove test files */
    if (source_created) {
        snprintf(cmd, sizeof(cmd), "rm -f %s %s", tmp_source, snor_target);
        if (system(cmd) != 0) {
            printf("Error: failed to remove test files\n");
            ret = OEM_ERR_FAIL;
        }
    }

    /* Unmount JFFS2 */
    if (mounted) {
        if (system("umount " SNOR_MOUNT_POINT) != 0) {
            printf("Error: umount failed (device may be busy)\n");
            /* Try lazy unmount as fallback */
            if (system("umount -l " SNOR_MOUNT_POINT) != 0) {
                printf("Error: lazy umount failed\n");
                ret = OEM_ERR_FAIL;
            }
        }
    }

    return ret;
}

/*
 * oem-snor stress size <UINT:size> loops <UINT:loops>
 *   size: Test file size in KB
 *   loops: Number of test iterations
 */
cparser_result_t cparser_cmd_oem_snor_stress_size_size_loops_loops(cparser_context_t *context, char **size_ptr,
                                                                   uint32_t *loops_ptr)
{
    uint64_t requested_bytes;
    uint32_t loops;
    int ret = OEM_ERR_FAIL;

    if (!context || !size_ptr || !*size_ptr || !loops_ptr)
        goto end;

    loops = *loops_ptr;

    /* Parse size string */
    if (oem_parse_size(*size_ptr, &requested_bytes) != 0) {
        printf("Error: invalid size format\n");
        goto end;
    }

    if (oem_snor_stress_test(requested_bytes, loops) == OEM_ERR_OK) {
        printf("SPI NOR stress test passed\n");
        ret = OEM_ERR_OK;
    } else {
        printf("SPI NOR stress test failed\n");
        ret = OEM_ERR_FAIL;
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem_snor_check_nums - Common argument check for raw-* handlers.
 *
 * Returns OEM_ERR_OK if @nums_ptr is valid and non-zero, OEM_ERR_FAIL otherwise.
 */
static int oem_snor_check_nums(const uint32_t *nums_ptr)
{
    if (NULL == nums_ptr)
        return OEM_ERR_FAIL;

    if (0 == *nums_ptr) {
        printf("Error: nums must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * oem-snor raw-write data <STRING:data> offset <UINT:offset> nums <UINT:nums>
 *   data  : Payload pattern (hex string, e.g., 0xA5, 0x1234)
 *   offset: Starting offset in bytes within USE_RAW_MTDCHAR
 *   nums  : Number of times the pattern is repeated
 *           (total bytes written = pattern bytes * nums)
 *
 * Program only: does NOT read existing data and does NOT erase.
 * NOR can only change bits 1 -> 0, so erase the target block(s) with
 * raw-erase first; the written range is read back and verified.
 *
 * Example:
 *   oem-snor raw-erase block 0 nums 1
 *   oem-snor raw-write data 0x1234 offset 0 nums 4
 *   -> 12 34 12 34 12 34 12 34 (8 bytes) at offset 0
 */
cparser_result_t cparser_cmd_oem_snor_raw_write_data_data_offset_offset_nums_nums(cparser_context_t *context,
                                                                                  char **data_ptr, uint32_t *offset_ptr,
                                                                                  uint32_t *nums_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !data_ptr || !*data_ptr || !offset_ptr || OEM_ERR_OK != oem_snor_check_nums(nums_ptr))
        goto end;

    ret = oem_mtd_nor_raw_write(USE_RAW_MTDCHAR, *data_ptr, *offset_ptr, *nums_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw write to SPI NOR failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-snor raw-update data <STRING:data> offset <UINT:offset> nums <UINT:nums>
 *   data  : Payload pattern (hex string, e.g., 0xA5, 0x1234)
 *   offset: Starting offset in bytes within USE_RAW_MTDCHAR
 *   nums  : Number of times the pattern is repeated
 *           (total bytes written = pattern bytes * nums)
 *
 * Every erase block touched is read, erased, re-programmed and verified
 * (see oem_mtd_nor_raw_update()); data outside the range in those blocks is
 * preserved.  No prior raw-erase is needed.
 *
 * Example: oem-snor raw-update data 0x1234 offset 0 nums 4
 */
cparser_result_t cparser_cmd_oem_snor_raw_update_data_data_offset_offset_nums_nums(cparser_context_t *context,
                                                                                   char **data_ptr,
                                                                                   uint32_t *offset_ptr,
                                                                                   uint32_t *nums_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !data_ptr || !*data_ptr || !offset_ptr || OEM_ERR_OK != oem_snor_check_nums(nums_ptr))
        goto end;

    ret = oem_mtd_nor_raw_update(USE_RAW_MTDCHAR, *data_ptr, *offset_ptr, *nums_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw update to SPI NOR failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-snor raw-read offset <UINT:offset> nums <UINT:nums>
 *   offset: Starting offset in bytes within USE_RAW_MTDCHAR
 *   nums  : Number of bytes to read
 *
 * Example: oem-snor raw-read offset 0 nums 16
 *   == dd if=/dev/mtd6 bs=1 skip=0 count=16 | hexdump -C
 */
cparser_result_t cparser_cmd_oem_snor_raw_read_offset_offset_nums_nums(cparser_context_t *context, uint32_t *offset_ptr,
                                                                       uint32_t *nums_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !offset_ptr || OEM_ERR_OK != oem_snor_check_nums(nums_ptr))
        goto end;

    ret = oem_mtd_nor_raw_read(USE_RAW_MTDCHAR, *offset_ptr, *nums_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw read from SPI NOR failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-snor raw-erase block <UINT:block> nums <UINT:nums>
 *   block : Index of the first erase block (0-based within USE_RAW_MTDCHAR)
 *   nums  : Number of erase blocks to erase
 *
 * Erased bytes = [block * erasesize, (block + nums) * erasesize), all 0xFF
 * afterwards.  erasesize is reported by the driver (4 KB with
 * CONFIG_MTD_SPI_NOR_USE_4K_SECTORS) and printed when the command runs.
 *
 * Example: oem-snor raw-erase block 0 nums 2   (erase offset 0x0000..0x1fff)
 */
cparser_result_t cparser_cmd_oem_snor_raw_erase_block_block_nums_nums(cparser_context_t *context, uint32_t *block_ptr,
                                                                      uint32_t *nums_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !block_ptr || OEM_ERR_OK != oem_snor_check_nums(nums_ptr))
        goto end;

    ret = oem_mtd_nor_raw_erase(USE_RAW_MTDCHAR, *block_ptr, *nums_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw erase of SPI NOR failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-snor raw-stress data <STRING:data> offset <UINT:offset> nums <UINT:nums> loops <UINT:loops>
 *   data  : Payload pattern (hex string, e.g., 0xA5, 0x1234)
 *   offset: Starting offset in bytes within USE_RAW_MTDCHAR
 *   nums  : Number of times the pattern is repeated
 *   loops : Number of erase/write/verify iterations
 *
 * Each loop erases the erase blocks covering the range, checks they read
 * 0xFF, programs the pattern and reads it back for comparison.
 * WARNING: whole erase blocks are erased; data around the range is lost.
 *
 * Example: oem-snor raw-stress data 0x5AA5 offset 0 nums 1024 loops 100
 */
cparser_result_t cparser_cmd_oem_snor_raw_stress_data_data_offset_offset_nums_nums_loops_loops(
    cparser_context_t *context, char **data_ptr, uint32_t *offset_ptr, uint32_t *nums_ptr, uint32_t *loops_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !data_ptr || !*data_ptr || !offset_ptr || !loops_ptr || OEM_ERR_OK != oem_snor_check_nums(nums_ptr))
        goto end;

    if (0 == *loops_ptr) {
        printf("Error: loops must be greater than 0\n");
        goto end;
    }

    ret = oem_mtd_nor_raw_stress(USE_RAW_MTDCHAR, *data_ptr, *offset_ptr, *nums_ptr, *loops_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw stress test on SPI NOR failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
