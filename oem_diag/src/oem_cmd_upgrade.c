/*
 * Copyright (C) 2026
 * OEM Factory CLI - Upgrade command handler
 *
 * Purpose : image upgrade from Linux userspace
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
#include <endian.h>
#include <oem_cmd_usb.h>

#define UPGRADE_TMP_FILE "/tmp/upgrade_image.bin"

// FIP (ARM Trusted Firmware-A), use Little Endian
#define FIP_MAGIC_NUMBER 0xaa640001
// U-Boot FIT Image / Device Tree (FDT), use Big Endian
#define FDT_MAGIC_NUMBER 0xd00dfeed

#define DBG_UPGRADE 1
#if DBG_UPGRADE
#define DBG_UPGRADE_PRINT(fmt, ...) printf(fmt, ##__VA_ARGS__)
#else
#define DBG_UPGRADE_PRINT(fmt, ...)                                                                                    \
    do {                                                                                                               \
    } while (0)
#endif

/*
 * Function: Find MTD partition by name
 */
int oem_find_mtd_partition(const char *part_name, int *mtd_index, uint64_t *part_size)
{
    FILE *fp;
    char line[256];
    char name[64];
    int found_mtd_index;
    uint64_t mtd_size, erase_size;

    fp = fopen("/proc/mtd", "r");
    if (!fp) {
        printf("Error: Cannot open /proc/mtd\n");
        return OEM_ERR_FAIL;
    }

    /* Skip header line */
    fgets(line, sizeof(line), fp);

    /* Parse each MTD partition */
    while (fgets(line, sizeof(line), fp)) {
        /* Format: mtd0: 00080000 00010000 "loader" */
        if (sscanf(line, "mtd%d: %lx %lx \"%[^\"]\"", &found_mtd_index, &mtd_size, &erase_size, name) == 4) {
            if (strcmp(name, part_name) == 0) {
                if (mtd_index) {
                    *mtd_index = found_mtd_index;
                }
                if (part_size) {
                    *part_size = mtd_size;
                }
                fclose(fp);
                DBG_UPGRADE_PRINT("Found partition '%s' at mtd index mtd%d (size: 0x%lx)\n", part_name, found_mtd_index,
                                  mtd_size);
                return OEM_ERR_OK;
            }
        }
    }

    fclose(fp);
    printf("Error: Partition '%s' not found in /proc/mtd\n", part_name);
    return OEM_ERR_FAIL;
}

/*
 * Function: Resolve actual RW MTD device path
 */
int oem_resolve_rw_mtd_dev(int mtd_index, char *dev_path, size_t size)
{
    switch (mtd_index) {
    case 0:
        strcpy(dev_path, RW_DEV_MTD_LOADER);
        break;
    case 1:
        strcpy(dev_path, RW_DEV_MTD_BDINFO);
        break;
    case 2:
        strcpy(dev_path, RW_DEV_MTD_SYSINFO);
        break;
    case 3:
        strcpy(dev_path, RW_DEV_MTD_JFFS2_CFG);
        break;
    case 4:
        strcpy(dev_path, RW_DEV_MTD_JFFS2_LOG);
        break;
    case 5:
        strcpy(dev_path, RW_DEV_MTD_RUNTIME);
        break;
    case 6:
        strcpy(dev_path, RW_DEV_MTD_RUNTIME2);
        break;
    default:
        printf("Error: Unknown MTD index %d\n", mtd_index);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * Function: Verify firmware image header magic number
 *   - FIP (ARM Trusted Firmware-A) magic: 0xaa640001 (LITTLE-ENDIAN)
 *     Used for: LOADER (mtd_index=0)
 *   - FIT (U-Boot Device Tree) magic: 0xd00dfeed (BIG-ENDIAN)
 *     Used for: RUNTIME (mtd_index=5), RUNTIME2 (mtd_index=6)
 *   - Other partitions (BDINFO, SYSINFO, JFFS2_CFG, JFFS2_LOG): no magic check
 *
 * Byte order explanation from hexdump:
 *   - FIP (fip.bin):     01 00 64 aa  →  0xaa640001 (little-endian)
 *   - FIT (Kernel.itb):  d0 0d fe ed  →  0xd00dfeed (big-endian)
 *
 */
int oem_verify_image_magic(const char *filename, int mtd_index)
{
    FILE *fp;
    uint32_t magic;
    size_t n;

    fp = fopen(filename, "rb");
    if (!fp) {
        printf("Error: Cannot open %s for verification\n", filename);
        return OEM_ERR_FAIL;
    }

    /* Read first 4 bytes (magic number location) */
    n = fread(&magic, 1, sizeof(magic), fp);
    fclose(fp);

    if (n != sizeof(magic)) {
        printf("Error: File too small\n");
        return OEM_ERR_FAIL;
    }

    /* Verify based on partition type */
    switch (mtd_index) {
    case 0: /* LOADER: FIP image (little-endian magic) */
        /*
        hexdump -C fip.bin | head -n 3
        00000000  01 00 64 aa 78 56 34 12  10 18 00 00 10 20 00 00  |..d.xV4...... ..|
        */
        magic = le32toh(magic);
        if (magic != FIP_MAGIC_NUMBER) {
            printf("Error: Invalid FIP magic for LOADER\n");
            printf("  Expected: 0x%08x, Got: 0x%08x\n", FIP_MAGIC_NUMBER, magic);
            return OEM_ERR_FAIL;
        }
        DBG_UPGRADE_PRINT("FIP image magic verified: 0x%08x\n", magic);
        break;

    case 5: /* RUNTIME: FIT image (big-endian magic) */
    case 6: /* RUNTIME2: FIT image (big-endian magic) */
        /*
        hexdump -C Kernel.itb | head -n 3
        00000000  d0 0d fe ed 00 a7 84 ab  00 00 00 38 00 a7 80 6c  |...........8...l|
        */
        magic = be32toh(magic);
        if (magic != FDT_MAGIC_NUMBER) {
            printf("Error: Invalid FIT magic for RUNTIME%s\n", mtd_index == 6 ? "2" : "");
            printf("Expected: 0x%08x, Got: 0x%08x\n", FDT_MAGIC_NUMBER, magic);
            return OEM_ERR_FAIL;
        }
        DBG_UPGRADE_PRINT("FIT image magic verified: 0x%08x\n", magic);
        break;

    case 1: /* BDINFO */
    case 2: /* SYSINFO */
    case 3: /* JFFS2_CFG */
    case 4: /* JFFS2_LOG */
        /* These partitions are not firmware images, skip magic check */
        DBG_UPGRADE_PRINT("Skipping magic check for partition type (mtd_index=%d)\n", mtd_index);
        break;

    default:
        printf("Error: Unknown partition type (mtd_index=%d), skipping magic check\n", mtd_index);
        return OEM_ERR_FAIL;
        break;
    }

    return OEM_ERR_OK;
}

/*
 * Function: Erase MTD partition
 */
static int oem_mtd_erase(const char *dev_path)
{
    char cmd[256];
    int ret;

    snprintf(cmd, sizeof(cmd), "flash_erase %s 0 0 2>&1", dev_path);

    ret = system(cmd);
    if (ret != 0) {
        printf("Error: flash_erase failed (exit code: %d)\n", ret);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * Function: Write file to MTD partition
 */
static int oem_mtd_write(const char *filename, const char *dev_path, uint64_t file_size)
{
    char cmd[512];
    int ret;

    DBG_UPGRADE_PRINT("Writing %lu bytes to %s...\n", file_size, dev_path);

    /* Use flashcp for reliable SPI NOR Flash writing */
    snprintf(cmd, sizeof(cmd), "flashcp -v %s %s 2>&1", filename, dev_path);

    ret = system(cmd);
    if (ret != 0) {
        printf("Error: flashcp failed (exit code: %d)\n", ret);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * Function: upgrade image
 */
int oem_upgrade_image(const char *filename, const char *part_name)
{
    char rw_dev_path[64];
    int mtd_index;
    uint64_t part_size;
    uint64_t file_size;
    int ret;

    /* Step 1: Find MTD partition */
    if (oem_find_mtd_partition(part_name, &mtd_index, &part_size) != 0) {
        return OEM_ERR_FAIL;
    }

    printf("Partition %s => index=%d, size=0x%lx\n", part_name, mtd_index, part_size);

    if (oem_resolve_rw_mtd_dev(mtd_index, rw_dev_path, sizeof(rw_dev_path)) != 0) {
        return OEM_ERR_FAIL;
    }

    printf("Resolved RW node => %s\n", rw_dev_path);

    /* Step 2: Get file size */
    file_size = oem_get_file_size(filename);
    DBG_UPGRADE_PRINT("File size of %s: %lu bytes\n", filename, file_size);
    if (file_size == 0) {
        return OEM_ERR_FAIL;
    }

    /* Step 3: Check if file fits in partition */
    if (file_size > part_size) {
        printf("Error: File size %lu exceeds partition size %lu\n", file_size, part_size);
        return OEM_ERR_FAIL;
    }

    /* Step 4: Verify image magic (FIP/FIT format) */
    ret = oem_verify_image_magic(filename, mtd_index);

    printf("Upgrading runtime image from %s to partition %s (%s)...\n", filename, part_name, rw_dev_path);
    /* Step 5: Erase partition */
    DBG_UPGRADE_PRINT("Erasing %s...\n", rw_dev_path);
    if (oem_mtd_erase(rw_dev_path) != 0) {
        return OEM_ERR_FAIL;
    }

    /* Step 6: Write image */
    if (oem_mtd_write(filename, rw_dev_path, file_size) != 0) {
        printf("Error: Failed to write image\n");
        return OEM_ERR_FAIL;
    }
    DBG_UPGRADE_PRINT("Write complete\n");

    ret = OEM_ERR_OK;
    return ret;
}

void oem_show_upgrade_info(const char *part_name, const char *filename, const char *server_ip)
{
    printf("=================================================\n");
    printf("  OEM %s Upgrade\n", part_name);
    printf("=================================================\n");
    printf("Filename: %s\n", filename);
    if (server_ip) {
        printf("Server:   %s\n", server_ip);
    }
    printf("Device:   SPI NOR Flash (MTD)\n");
    printf("=================================================\n\n");
}

/*
 * CLI Command: oem-upgrade runtime <STRING:filename> tftp <STRING:server_ip>
 */
cparser_result_t cparser_cmd_oem_upgrade_runtime_filename_tftp_server_ip(cparser_context_t *context,
                                                                         char **filename_ptr, char **server_ip_ptr)
{
    char *filename;
    char *server_ip;
    int ret = OEM_ERR_FAIL;

    if (!context || !filename_ptr || !*filename_ptr || !server_ip_ptr || !*server_ip_ptr) {
        printf("Error: Invalid parameters\n");
        goto end;
    }

    filename = *filename_ptr;
    server_ip = *server_ip_ptr;
    oem_show_upgrade_info(PART_NAME_RUNTIME, filename, server_ip);

    /* Step 1: Download image via TFTP */
    DBG_UPGRADE_PRINT("Downloading %s from %s...\n", filename, server_ip);
    ret = oem_tftp_download(filename, UPGRADE_TMP_FILE, server_ip);
    if (ret != OEM_ERR_OK) {
        printf("Error: TFTP download failed\n");
        goto end;
    }

    DBG_UPGRADE_PRINT("Download complete. Proceeding with upgrade...\n");

    if (oem_show_file_md5sum(UPGRADE_TMP_FILE) != OEM_ERR_OK) {
        printf("Error: Failed to show MD5 sum\n");
        goto end;
    }

    /* Step 2: Upgrade to runtime partition */
    ret = oem_upgrade_image(UPGRADE_TMP_FILE, PART_NAME_RUNTIME);

    /* Step 3: Cleanup */
    unlink(UPGRADE_TMP_FILE);

    if (ret == OEM_ERR_OK) {
        printf("Upgrade SUCCESS\n");
        printf("Please reboot to use new Image\n");
        goto end;
    } else {
        printf("Upgrade FAILED\n");
        printf("Next time would not boot normally due to erased Single image so far...\n");
        goto end;
    }
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_upgrade_runtime_filename_usb(cparser_context_t *context, char **filename_ptr)
{
    char *filename;
    int ret = OEM_ERR_FAIL;
    char usb_file_path[256];

    if (!context || !filename_ptr || !*filename_ptr) {
        printf("Error: Invalid parameters\n");
        goto end;
    }

    filename = *filename_ptr;
    oem_show_upgrade_info(PART_NAME_RUNTIME, filename, NULL);

    /* Step 1: Copy image from USB */
    snprintf(usb_file_path, sizeof(usb_file_path), "%s/%s", USB_MOUNT_POINT, filename);
    DBG_UPGRADE_PRINT("Copying %s from USB...\n", usb_file_path);

    ret = oem_usb_copy(usb_file_path, UPGRADE_TMP_FILE);
    if (ret != OEM_ERR_OK) {
        printf("Error: USB copy failed\n");
        goto end;
    }

    DBG_UPGRADE_PRINT("Copy complete. Proceeding with upgrade...\n");

    if (oem_show_file_md5sum(UPGRADE_TMP_FILE) != OEM_ERR_OK) {
        printf("Error: Failed to show MD5 sum\n");
        goto end;
    }

    /* Step 2: Upgrade to runtime partition */
    ret = oem_upgrade_image(UPGRADE_TMP_FILE, PART_NAME_RUNTIME);

    /* Step 3: Cleanup */
    unlink(UPGRADE_TMP_FILE);

    if (ret == OEM_ERR_OK) {
        printf("Upgrade SUCCESS\n");
        printf("Please reboot to use new Image\n");
        goto end;
    } else {
        printf("Upgrade FAILED\n");
        printf("Next time would not boot normally due to erased Single image so far...\n");
        goto end;
    }
end:
    OEM_RESULT_PRINT(ret);
    return ret;

}

/*
 * CLI Command: oem-upgrade loader <STRING:filename> tftp <STRING:server_ip>
 */
cparser_result_t cparser_cmd_oem_upgrade_loader_filename_tftp_server_ip(cparser_context_t *context, char **filename_ptr,
                                                                        char **server_ip_ptr)
{
    char *filename;
    char *server_ip;
    int ret = OEM_ERR_FAIL;

    if (!context || !filename_ptr || !*filename_ptr || !server_ip_ptr || !*server_ip_ptr) {
        printf("Error: Invalid parameters\n");
        goto end;
    }

    filename = *filename_ptr;
    server_ip = *server_ip_ptr;
    oem_show_upgrade_info(PART_NAME_LOADER, filename, server_ip);

    /* Step 1: Download image via TFTP */
    DBG_UPGRADE_PRINT("Downloading %s from %s...\n", filename, server_ip);
    ret = oem_tftp_download(filename, UPGRADE_TMP_FILE, server_ip);
    if (ret != OEM_ERR_OK) {
        printf("Error: TFTP download failed\n");
        goto end;
    }

    DBG_UPGRADE_PRINT("Download complete. Proceeding with upgrade...\n");

    if (oem_show_file_md5sum(UPGRADE_TMP_FILE) != OEM_ERR_OK) {
        printf("Error: Failed to show MD5 sum\n");
        goto end;
    }

    /* Step 2: Upgrade to loader partition */
    ret = oem_upgrade_image(UPGRADE_TMP_FILE, PART_NAME_LOADER);

    /* Step 3: Cleanup */
    unlink(UPGRADE_TMP_FILE);

    if (ret == OEM_ERR_OK) {
        printf("Upgrade SUCCESS\n");
        printf("Please reboot to use new Image\n");
        goto end;
    } else {
        printf("Upgrade FAILED\n");
        printf("Next time would not boot normally due to erased Single image so far...\n");
        goto end;
    }
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

cparser_result_t cparser_cmd_oem_upgrade_loader_filename_usb(cparser_context_t *context, char **filename_ptr)
{
    char *filename;
    int ret = OEM_ERR_FAIL;
    char usb_file_path[256];

    if (!context || !filename_ptr || !*filename_ptr) {
        printf("Error: Invalid parameters\n");
        goto end;
    }

    filename = *filename_ptr;
    oem_show_upgrade_info(PART_NAME_LOADER, filename, NULL);

    /* Step 1: Copy image from USB */
    snprintf(usb_file_path, sizeof(usb_file_path), "%s/%s", USB_MOUNT_POINT, filename);
    DBG_UPGRADE_PRINT("Copying %s from USB...\n", usb_file_path);

    ret = oem_usb_copy(usb_file_path, UPGRADE_TMP_FILE);
    if (ret != OEM_ERR_OK) {
        printf("Error: USB copy failed\n");
        goto end;
    }

    DBG_UPGRADE_PRINT("Copy complete. Proceeding with upgrade...\n");

    if (oem_show_file_md5sum(UPGRADE_TMP_FILE) != OEM_ERR_OK) {
        printf("Error: Failed to show MD5 sum\n");
        goto end;
    }

    /* Step 2: Upgrade to loader partition */
    ret = oem_upgrade_image(UPGRADE_TMP_FILE, PART_NAME_LOADER);

    /* Step 3: Cleanup */
    unlink(UPGRADE_TMP_FILE);

    if (ret == OEM_ERR_OK) {
        printf("Upgrade SUCCESS\n");
        printf("Please reboot to use new Image\n");
        goto end;
    } else {
        printf("Upgrade FAILED\n");
        printf("Next time would not boot normally due to erased Single image so far...\n");
        goto end;
    }
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}