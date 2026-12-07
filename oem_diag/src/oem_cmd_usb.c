/*
 * Copyright (C) 2026
 * OEM Factory CLI - USB command handler
 *
 * Purpose : Display USB device information
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <diag_util.h>
#include <common.h>
#include <oem_cmd_usb.h>

#define DBG_USB 1
#if DBG_USB
#define DBG_USB_PRINT(fmt, ...) printf(fmt, ##__VA_ARGS__)
#else
#define DBG_USB_PRINT(fmt, ...)                                                                                        \
    do {                                                                                                               \
    } while (0)
#endif

int oem_usb_mount(void)
{
    FILE *fp;
    char cmd[512];
    char device[32] = {0};

    /* Detect USB device */
    DBG_USB_PRINT("Detecting USB device...\n");
    fp = popen("cat /proc/partitions | grep sd | awk '{print $4}' | grep '1$'", "r");
    if (fp == NULL) {
        printf("Error: failed to check USB device\n");
        return OEM_ERR_FAIL;
    }
    if (fgets(device, sizeof(device), fp) == NULL) {
        printf("Error: No USB device found\n");
        pclose(fp);
        return OEM_ERR_FAIL;
    }
    pclose(fp);

    /* Remove newline */
    device[strcspn(device, "\n")] = 0;
    DBG_USB_PRINT("Found device: %s\n", device);

    /* Create mount point and mount device */
    DBG_USB_PRINT("Mounting device...\n");
    if (system("mkdir -p " USB_MOUNT_POINT) != 0) {
        printf("Error: failed to create mount point\n");
        return OEM_ERR_FAIL;
    }

    snprintf(cmd, sizeof(cmd), "mount /dev/%s %s 2>&1", device, USB_MOUNT_POINT);
    if (system(cmd) != 0) {
        printf("Error: mount failed\n");
        return OEM_ERR_FAIL;
    }
    DBG_USB_PRINT("Mounted to %s\n", USB_MOUNT_POINT);

    return OEM_ERR_OK;
}

int oem_usb_umount(void)
{
    DBG_USB_PRINT("Unmounting USB...\n");
    if (system("umount " USB_MOUNT_POINT) != 0) {
        printf("Error: umount failed (device may be busy)\n");
        /* Try lazy unmount as fallback */
        if (system("umount -l " USB_MOUNT_POINT) != 0) {
            printf("Error: lazy umount failed\n");
            return OEM_ERR_FAIL;
        }
    }
    return OEM_ERR_OK;
}

int oem_usb_file_copy(char *src_path, char *dst_path)
{
    char cmd[512];

    /* Check if source file exists */
    if (access(src_path, F_OK) != 0) {
        printf("Error: Source file %s does not exist\n", src_path);
        return OEM_ERR_FAIL;
    }

    /* Copy file */
    snprintf(cmd, sizeof(cmd), "cp -f %s %s 2>&1", src_path, dst_path);
    if (system(cmd) != 0) {
        printf("Error: Failed to copy from %s to %s\n", src_path, dst_path);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

int oem_usb_copy(char *src_path, char *dst_path)
{
    int ret;

    ret = oem_usb_mount();
    if (ret != OEM_ERR_OK)
        return ret;

    ret = oem_usb_file_copy(src_path, dst_path);

    oem_usb_umount();

    return ret;
}

int oem_usb_stress_test(uint64_t size, uint32_t loops)
{
    FILE *fp;
    int ret = OEM_ERR_FAIL;
    char cmd[512];
    size_t size_mb = 0;
    const char *tmp_source = USB_STRESS_SOURCE;
    const char *usb_target = USB_STRESS_TARGET;
    int mounted = 0;
    int source_created = 0;

    if (loops == 0) {
        printf("Error: loops must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    size_mb = size / (1024 * 1024);
    DBG_USB_PRINT("Creating %lu MB test file...\n", size_mb);

    /* Mount USB device */
    if (oem_usb_mount() != OEM_ERR_OK)
        goto cleanup;
    mounted = 1;

    for (uint32_t i = 0; i < loops; i++) {
        DBG_USB_PRINT("Starting stress test iteration %u...\n", i + 1);
        /* Step 3: Create random test file */

        snprintf(cmd, sizeof(cmd), "dd if=/dev/urandom of=%s bs=1M count=%lu 2>&1", tmp_source, size_mb);
        if (system(cmd) != 0) {
            printf("Error: failed to create test file\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }
        source_created = 1;

        /* Step 4: Write to USB device */
        DBG_USB_PRINT("Writing to USB device...\n");
        snprintf(cmd, sizeof(cmd), "dd if=%s of=%s bs=1M count=%lu conv=fsync 2>&1", tmp_source, usb_target, size_mb);
        if (system(cmd) != 0) {
            printf("Error: failed to write to USB device\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }

        sync();

        /* Step 5: Verify data integrity */
        DBG_USB_PRINT("Verifying data integrity...\n");
        ret = oem_verify_data(tmp_source, usb_target);
        if (ret == OEM_ERR_OK) {
            printf("Data verified successfully\n");
        } else {
            printf("Data mismatch detected\n");
            ret = OEM_ERR_FAIL;
            goto cleanup;
        }

#if 1 // Debug: Print MD5 checksums for verification
        fp = popen("md5sum " USB_STRESS_SOURCE " " USB_STRESS_TARGET, "r");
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
    /* Cleanup resources */
    DBG_USB_PRINT("Cleaning up...\n");

    /* Remove test files */
    if (source_created) {
        snprintf(cmd, sizeof(cmd), "rm -f %s %s", tmp_source, usb_target);
        if (system(cmd) != 0) {
            printf("Error: failed to remove test files\n");
            ret = OEM_ERR_FAIL;
        }
    }

    /* Unmount USB device */
    if (mounted)
        oem_usb_umount();

    return ret;
}

int oem_usb_get_testmode(int *testmode)
{
    FILE *fp;
    char buf[16];

    if (!testmode) {
        printf("Error: testmode pointer is NULL\n");
        return OEM_ERR_FAIL;
    }

    fp = fopen("/sys/bus/usb/devices/usb1/bPortTestMode", "r");
    if (fp == NULL) {
        printf("Error: cannot open bPortTestMode for reading\n");
        return OEM_ERR_FAIL;
    }

    if (fgets(buf, sizeof(buf), fp) == NULL) {
        printf("Error: failed to read test mode\n");
        fclose(fp);
        return OEM_ERR_FAIL;
    }
    fclose(fp);

    *testmode = atoi(buf);
    return OEM_ERR_OK;
}

int oem_usb_set_testmode(int testmode)
{
    int ret = OEM_ERR_FAIL;
    FILE *fp;
    char cmd[128];

    if (testmode > 5) {
        printf("Error: Invalid test mode. Valid range is 0-5\n");
        return OEM_ERR_FAIL;
    }


    /*
     * If testmode is 0, it means disable test mode.
     * If testmode is 1-5, need to check if the current test mode is not 0, if so, disable it first before setting new
     * test mode.
     * Reference: vegas_rtk_sdk/rtk-ms-sdk/build/oss/linux-5.10.43/drivers/usb/core/sysfs.c
     */
    if (testmode != 0) {
        fp = fopen("/sys/bus/usb/devices/usb1/bPortTestMode", "r");
        if (fp == NULL) {
            printf("Error: cannot open bPortTestMode for reading\n");
            return OEM_ERR_FAIL;
        }
        int current_mode = -1;
        if (fscanf(fp, "%d", &current_mode) != 1) {
            printf("Error: failed to read current test mode\n");
            fclose(fp);
            return OEM_ERR_FAIL;
        }
        fclose(fp);

        if (current_mode != 0) {
            // Disable current test mode
            snprintf(cmd, sizeof(cmd), "echo 0 > /sys/bus/usb/devices/usb1/bPortTestMode");
            if (system(cmd) != 0) {
                printf("Error: failed to disable current test mode\n");
                return OEM_ERR_FAIL;
            }
        }
    }

    snprintf(cmd, sizeof(cmd), "echo %d > /sys/bus/usb/devices/usb1/bPortTestMode", testmode);
    if (system(cmd) != 0) {
        printf("Error: failed to set test mode\n");
        return OEM_ERR_FAIL;
    }

    ret = OEM_ERR_OK;

    return ret;
}

/*
 * usb show
 *   - Display USB device information via lsusb
 */
cparser_result_t cparser_cmd_oem_usb_show(cparser_context_t *context)
{
    FILE *fp;
    char line[256];
    int ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;

    fp = popen("lsusb", "r");
    if (NULL == fp) {
        printf("Error: cannot execute lsusb\n");
        goto end;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        printf("%s", line);
    }
    pclose(fp);

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-usb stress size <UINT:size>
 *   size: Test file size in MB
 *   loops: Number of test iterations
 */
cparser_result_t cparser_cmd_oem_usb_stress_size_sizes_loops_loops(cparser_context_t *context, char **sizes_ptr,
                                                                   uint32_t *loops_ptr)
{
    uint64_t requested_bytes;
    uint32_t loops;
    int ret = OEM_ERR_FAIL;

    if (!context || !sizes_ptr || !*sizes_ptr || !loops_ptr)
        goto end;

    loops = *loops_ptr;

    if (oem_parse_size(*sizes_ptr, &requested_bytes) != 0) {
        printf("Error: invalid size format\n");
        goto end;
    }

    if (oem_usb_stress_test(requested_bytes, loops) == OEM_ERR_OK) {
        printf("USB stress test passed\n");
        ret = OEM_ERR_OK;
    } else {
        printf("USB stress test failed\n");
        ret = OEM_ERR_FAIL;
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_usb_set_testmode_testmode(cparser_context_t *context, uint32_t *testmode_ptr)
{
    int ret = OEM_ERR_FAIL;
    int testmode = 0;
    if (!context || !testmode_ptr)
        goto end;

    testmode = (int)*testmode_ptr;
    if (oem_usb_set_testmode(testmode) == OEM_ERR_OK) {
        printf("USB test mode set successfully\n");
        ret = OEM_ERR_OK;
    } else {
        printf("Failed to set USB test mode\n");
        ret = OEM_ERR_FAIL;
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_usb_get_testmode(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    int testmode = -1;

    if (!context)
        goto end;

    if (oem_usb_get_testmode(&testmode) == OEM_ERR_OK) {
        printf("Current USB test mode: %d\n", testmode);
        ret = OEM_ERR_OK;
    } else {
        printf("Failed to get USB test mode\n");
        ret = OEM_ERR_FAIL;
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}