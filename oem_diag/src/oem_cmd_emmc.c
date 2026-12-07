/*
 * Copyright (C) 2026
 * OEM Factory CLI - eMMC command handler
 *
 * Purpose :
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <inttypes.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <common.h>

#define EMMC_MOUNT_POINT   "/mnt/emmc"
#define EMMC_STRESS_SOURCE "/tmp/emmc_stress_source.bin"
#define EMMC_STRESS_TARGET EMMC_MOUNT_POINT "/emmc_stress_target.bin"

#define EMMC_RAW_DEVICE "/dev/mmcblk0" /* device for raw-read / raw-write */

#define DBG_EMMC 1
#if DBG_EMMC
#define DBG_EMMC_PRINT(fmt, ...) printf(fmt, ##__VA_ARGS__)
#else
#define DBG_EMMC_PRINT(fmt, ...)                                                                                       \
    do {                                                                                                               \
    } while (0)
#endif

/*
 * oem_emmc_initialize_fs - Initialize eMMC filesystem with specified parameters.
 *
 * @fstype    : filesystem type ("ext2")
 * @block_size: block size in bytes (e.g., 4096, 2048)
 * @device    : device name (e.g., "mmcblk0")
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_emmc_initialize_fs(const char *fstype, uint32_t block_size, const char *device)
{
    int ret = OEM_ERR_FAIL;
    char cmd[256];

    if (NULL == fstype || NULL == device) {
        printf("Error: fstype and device must not be NULL\n");
        return OEM_ERR_FAIL;
    }

    if (block_size == 0 || (block_size & (block_size - 1)) != 0) {
        printf("Error: block_size must be a power of 2\n");
        return OEM_ERR_FAIL;
    }

    /* Validate filesystem type */
    if (strcmp(fstype, "ext2") != 0) {
        printf("Error: unsupported filesystem type '%s' (use 'ext2')\n", fstype);
        return OEM_ERR_FAIL;
    }

    DBG_EMMC_PRINT("Formatting eMMC device /dev/%s as %s (block_size=%u)...\n", device, fstype, block_size);

    /* Step 1: Build and execute mkfs command */
    if (strcmp(fstype, "ext2") == 0) {
        snprintf(cmd, sizeof(cmd), "mkfs.ext2 -F -b %u /dev/%s", block_size, device);
    } else {
        printf("Error: unsupported filesystem type '%s'\n", fstype);
        return OEM_ERR_FAIL;
    }

    if (system(cmd) != 0) {
        printf("Error: failed to format eMMC partition (cmd: %s)\n", cmd);
        return OEM_ERR_FAIL;
    }

    ret = OEM_ERR_OK;
    return ret;
}

int oem_emmc_stress_test(uint64_t size, uint32_t loops)
{
    FILE *fp;
    int ret = OEM_ERR_FAIL;
    char cmd[512];
    char device[32] = {0};
    size_t size_mb = 0;
    const char *tmp_source = EMMC_STRESS_SOURCE;
    const char *emmc_target = EMMC_STRESS_TARGET;
    const char *mount_point = EMMC_MOUNT_POINT;
    int mounted = 0;
    int source_created = 0;

    if (loops == 0) {
        printf("Error: loops must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    size_mb = size / (1024 * 1024);
    DBG_EMMC_PRINT("Creating %lu MB test file...\n", size_mb);

    /* Step 1: Detect eMMC deivce*/
    // cat /proc/partitions | grep mmcblk | grep p1 | awk '{print $4}'
    DBG_EMMC_PRINT("Detecting eMMC device...\n");
    fp = popen("cat /proc/partitions | grep mmcblk | awk '{print $4}' ", "r");
    if (fp == NULL) {
        printf("Error: failed to check eMMC device\n");
        return OEM_ERR_FAIL;
    }

    if (fgets(device, sizeof(device), fp) == NULL) {
        printf("Error: No eMMC device found\n");
        pclose(fp);
        return OEM_ERR_FAIL;
    }
    pclose(fp);

    /* Remove newline */
    device[strcspn(device, "\n")] = 0;
    DBG_EMMC_PRINT("Found device: %s\n", device);

    /* Step 2: Create mount point and mount device */
    DBG_EMMC_PRINT("Mounting device...\n");
    if (system("mkdir -p " EMMC_MOUNT_POINT) != 0) {
        printf("Error: failed to create mount point\n");
        ret = OEM_ERR_FAIL;
        goto cleanup;
    }

    snprintf(cmd, sizeof(cmd), "mount /dev/%s %s 2>&1", device, mount_point);
    if (system(cmd) != 0) {
        printf("Error: mount failed\n");
        ret = OEM_ERR_FAIL;
        goto cleanup;
    }
    mounted = 1;
    DBG_EMMC_PRINT("Mounted to %s\n", mount_point);

    for (uint32_t i = 0; i < loops; i++) {
        DBG_EMMC_PRINT("Starting stress test iteration %u...\n", i + 1);

        /* Step 3: Create random test file */
        snprintf(cmd, sizeof(cmd), "dd if=/dev/urandom of=%s bs=1M count=%lu 2>&1", tmp_source, size_mb);
        if (system(cmd) != 0) {
            printf("Error: failed to create test file\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }
        source_created = 1;

        /* Step 4: Write to eMMC device */
        DBG_EMMC_PRINT("Writing to eMMC device...\n");
        snprintf(cmd, sizeof(cmd), "dd if=%s of=%s bs=1M count=%lu conv=fsync 2>&1", tmp_source, emmc_target, size_mb);
        if (system(cmd) != 0) {
            printf("Error: failed to write to eMMC device\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }

        sync();

        /* Step 5: Verify data integrity */
        DBG_EMMC_PRINT("Verifying data integrity...\n");
        ret = oem_verify_data(tmp_source, emmc_target);
        if (ret == OEM_ERR_OK) {
            printf("Data verified successfully\n");
        } else {
            printf("Data mismatch detected\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }
#if 1 // Debug: Print MD5 checksums for verification
        fp = popen("md5sum " EMMC_STRESS_SOURCE " " EMMC_STRESS_TARGET, "r");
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
    DBG_EMMC_PRINT("Cleaning up...\n");

    /* Remove test files */
    if (source_created) {
        snprintf(cmd, sizeof(cmd), "rm -f %s %s", tmp_source, emmc_target);
        if (system(cmd) != 0) {
            printf("Error: failed to remove test files\n");
            ret = OEM_ERR_FAIL;
        }
    }

    /* Unmount device */
    if (mounted) {
        if (system("umount " EMMC_MOUNT_POINT) != 0) {
            printf("Error: umount failed (device may be busy)\n");
            /* Try lazy unmount as fallback */
            if (system("umount -l " EMMC_MOUNT_POINT) != 0) {
                printf("Error: lazy umount failed\n");
                ret = OEM_ERR_FAIL;
            }
        }
    }

    return ret;
}

/*
 * CLI: oem-emmc init-fs fstype <ext2> block-size <SIZE> device <DEV>
 *   fstype   : ext2
 *   block-size: e.g., 4096, 2048
 *   device   : e.g., mmcblk0
 */
cparser_result_t cparser_cmd_oem_emmc_init_fs(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint32_t block_size = 4096;   // Default block size
    char *fstype_ptr = "ext2";    // Default filesystem type
    char *device_ptr = "mmcblk0"; // Default device

    if (NULL == context)
        goto end;

    ret = oem_emmc_initialize_fs(fstype_ptr, block_size, device_ptr);
    if (OEM_ERR_OK != ret) {
        printf("Error: eMMC filesystem initialization failed\n");
        goto end;
    }

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-emmc stress size <UINT:size> loops <UINT:loops>
 *   size: Test file size in MB
 *   loops: Number of test iterations
 */
cparser_result_t cparser_cmd_oem_emmc_stress_size_size_loops_loops(cparser_context_t *context, char **size_ptr,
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

    if (oem_emmc_stress_test(requested_bytes, loops) == OEM_ERR_OK) {
        printf("eMMC stress test passed\n");
        ret = OEM_ERR_OK;
    } else {
        printf("eMMC stress test failed\n");
        ret = OEM_ERR_FAIL;
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-emmc raw-write data <STRING:data> offset <UINT:offset> nums <UINT:nums>
 *   data  : Payload pattern (hex string, e.g., 0xA5, 0x1234)
 *   offset: Starting offset in bytes
 *   nums  : Number of times the pattern is repeated
 *           (total bytes written = pattern bytes * nums)
 *
 * Example: oem-emmc raw-write data 0x1234 offset 0 nums 4
 *   -> writes 12 34 12 34 12 34 12 34 (8 bytes) to /dev/mmcblk0 at offset 0
 */
cparser_result_t cparser_cmd_oem_emmc_raw_write_data_data_offset_offset_nums_nums(cparser_context_t *context,
                                                                                  char **data_ptr, uint32_t *offset_ptr,
                                                                                  uint32_t *nums_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !data_ptr || !*data_ptr || !offset_ptr || !nums_ptr)
        goto end;

    if (0 == *nums_ptr) {
        printf("Error: nums must be greater than 0\n");
        goto end;
    }

    ret = oem_blkdev_raw_write(EMMC_RAW_DEVICE, *data_ptr, *offset_ptr, *nums_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw write to eMMC failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-emmc raw-read offset <UINT:offset> nums <UINT:nums>
 *   offset: Starting offset in bytes
 *   nums  : Number of bytes to read
 *
 * Example: oem-emmc raw-read offset 0 nums 16
 *   == dd if=/dev/mmcblk0 bs=1 skip=0 count=16 | hexdump -C
 */
cparser_result_t cparser_cmd_oem_emmc_raw_read_offset_offset_nums_nums(cparser_context_t *context, uint32_t *offset_ptr,
                                                                       uint32_t *nums_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !offset_ptr || !nums_ptr)
        goto end;

    if (0 == *nums_ptr) {
        printf("Error: nums must be greater than 0\n");
        goto end;
    }

    ret = oem_blkdev_raw_read(EMMC_RAW_DEVICE, *offset_ptr, *nums_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw read from eMMC failed\n");

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_emmc_raw_stress_data_data_offset_offset_nums_nums_loops_loops(
    cparser_context_t *context, char **data_ptr, uint32_t *offset_ptr, uint32_t *nums_ptr, uint32_t *loops_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (!context || !data_ptr || !*data_ptr || !offset_ptr || !nums_ptr || !loops_ptr)
        goto end;

    if (0 == *nums_ptr) {
        printf("Error: nums must be greater than 0\n");
        goto end;
    }

    if (0 == *loops_ptr) {
        printf("Error: loops must be greater than 0\n");
        goto end;
    }

    ret = oem_blkdev_raw_stress(EMMC_RAW_DEVICE, *data_ptr, *offset_ptr, *nums_ptr, *loops_ptr);
    if (OEM_ERR_OK != ret)
        printf("Error: Raw stress test on eMMC failed\n");
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
