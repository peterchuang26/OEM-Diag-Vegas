/* Ensure 64-bit off_t so raw offsets beyond 2GB work on 32-bit userland */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <stdint.h>
#include <inttypes.h>
#include <common.h>
#include <common/rt_type.h>
#include <common/rt_error.h>
#include <ioal/mem32.h>
#include <ctype.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <linux/fs.h>
#include <mtd/mtd-user.h>
#include <errno.h>

#define OEM_DEV_PATH_PREFIX       "/dev/"
#define OEM_DUMP_BYTES_PER_LINE   16
#define OEM_DUMP_BYTES_HALF_LINE  (OEM_DUMP_BYTES_PER_LINE / 2)
#define OEM_RAW_CHUNK_SZ          4096 /* raw I/O chunk size, must be a multiple of OEM_DUMP_BYTES_PER_LINE */

int get_board_type(void)
{
    int fd;
    char *buf, *ptr, *model = NULL;
    int ret = -1;

    buf = malloc(UBOOT_ENV_SIZE);
    if (buf == NULL) {
        printf("Error: malloc failed\n");
        return -1;
    }

    fd = open("/dev/mtdchar2", O_RDONLY);
    if (fd < 0) {
        printf("Error: cannot open /dev/mtdchar2\n");
        free(buf);
        return -1;
    }

    if (read(fd, buf, UBOOT_ENV_SIZE) != UBOOT_ENV_SIZE) {
        printf("Error: read failed\n");
        close(fd);
        free(buf);
        return -1;
    }
    close(fd);

    ptr = buf;

    while(ptr < buf + UBOOT_ENV_SIZE && *ptr != '\0') {
        if (strncmp(ptr, "boardmodel=", 11) == 0) {
            model = ptr + 11;

            if (strstr(model, "VEGAS_24P")) {
                ret = BOARD_TYPE_24P;
            } else if (strstr(model, "VEGAS_48P")) {
                ret =  BOARD_TYPE_48P;
            } else if (strstr(model, "RTL8285_1GE_RTL8382B_2X8218E_2X10G")) { // fake
                ret =  BOARD_TYPE_RTK_EVB;
            } else if (strstr(model, "RTL8285_1GE")) { // fake
                ret =  BOARD_TYPE_RTK_EVB;
            } else {
                ret =  BOARD_TYPE_UNKNOWN;
            }
            break;
        }
        ptr += strlen(ptr) + 1;
    }

    free(buf);
    return ret;
}

int reg_read_field(uint32_t unit, uint32_t addr, uint32_t mask, uint32_t *pField_val)
{
    uint32_t val;
    int ret;

    if (!pField_val)
        return -1;

    ret = ioal_mem32_reg_read(unit, addr, &val);
    if (ret != RT_ERR_OK)
        return ret;

    *pField_val = FIELD_GET(mask, val);
    return RT_ERR_OK;
}

int reg_write_field(uint32_t unit, uint32_t addr, uint32_t mask, uint32_t field_val)
{
    uint32_t val;
    int ret;

    ret = ioal_mem32_reg_read(unit, addr, &val);
    if (ret != RT_ERR_OK)
        return ret;

    val &= ~mask;
    val |= FIELD_PREP(mask, field_val);

    return ioal_mem32_reg_write(unit, addr, val);
}

int oem_parse_size(const char *size_str, uint64_t *bytes)
{
    char *endptr;
    unsigned long long value;
    char unit;

    if (!size_str || !bytes)
        return OEM_ERR_FAIL;

    value = strtoull(size_str, &endptr, 10);
    if (endptr == size_str)
        return OEM_ERR_FAIL; // No digits found

    /* Default unit is MB if no suffix */
    unit = (endptr[0] != '\0') ? toupper((unsigned char)endptr[0]) : 'M';

    switch (unit) {
    case 'B':
        *bytes = value;
        break;
    case 'K':
        *bytes = value * 1024ULL;
        break;
    case 'M':
        *bytes = value * 1024ULL * 1024ULL;
        break;
    case 'G':
        *bytes = value * 1024ULL * 1024ULL * 1024ULL;
        break;
    default:
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

int oem_get_available_memory_kb(uint64_t *available_kb)
{
    FILE *fp;
    char line[256];

    fp = fopen("/proc/meminfo", "r");
    if (!fp)
        return OEM_ERR_FAIL;

    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "MemAvailable: %lu kB", available_kb) == 1)
            break;
    }

    if (feof(fp) && !strstr(line, "MemAvailable")) {
        fclose(fp);
        return OEM_ERR_FAIL;
    }

    fclose(fp);
    return OEM_ERR_OK;
}

int oem_get_total_memory_kb(uint64_t *total_kb)
{
    FILE *fp;
    char line[256];

    fp = fopen("/proc/meminfo", "r");
    if (!fp)
        return OEM_ERR_FAIL;

    while (fgets(line, sizeof(line), fp)) {
        if (sscanf(line, "MemTotal: %lu kB", total_kb) == 1)
            break;
    }

    if (feof(fp) && !strstr(line, "MemTotal")) {
        fclose(fp);
        return OEM_ERR_FAIL;
    }

    fclose(fp);
    return OEM_ERR_OK;
}

int oem_verify_data(const char *source, const char *destination)
{
    FILE *fp_src, *fp_dst;
    unsigned char buf_src[8192], buf_dst[8192];
    size_t read_src, read_dst;
    uint64_t offset = 0;
    int mismatch = 0;

    fp_src = fopen(source, "rb");
    if (!fp_src) {
        printf("Error: cannot open source file\n");
        return OEM_ERR_FAIL;
    }

    fp_dst = fopen(destination, "rb");
    if (!fp_dst) {
        printf("Error: cannot open destination file\n");
        fclose(fp_src);
        return OEM_ERR_FAIL;
    }

    while (1) {
        read_src = fread(buf_src, 1, sizeof(buf_src), fp_src);
        read_dst = fread(buf_dst, 1, sizeof(buf_dst), fp_dst);

        if (read_src != read_dst) {
            printf("File size mismatch\n");
            mismatch = 1;
            break;
        }

        if (read_src == 0)
            break; // EOF

        if (memcmp(buf_src, buf_dst, read_src) != 0) {
            printf("Data mismatch at offset 0x%llx\n", (unsigned long long)offset);
            mismatch = 1;
            break;
        }

        offset += read_src;
    }

    fclose(fp_src);
    fclose(fp_dst);

    if (!mismatch) {
        printf("%llu bytes verified\n", (unsigned long long)offset);
        return OEM_ERR_OK;
    }

    return OEM_ERR_FAIL;
}

int oem_tftp_download(const char *remote_file, const char *dest_file, const char *server_ip)
{
    char cmd[512];
    int ret;

    /* TFTP command: tftp -g -l <local_file_path> -r <remote_file> <server> */
    snprintf(cmd, sizeof(cmd), "tftp -g -l %s -r %s %s 2>&1", dest_file, remote_file, server_ip);

    ret = system(cmd);
    if (ret != 0) {
        printf("Error: TFTP download failed (exit code: %d)\n", ret);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

int oem_show_file_md5sum(const char *filename)
{
    char md5_line[256];

    snprintf(md5_line, sizeof(md5_line), "md5sum %s", filename);
    if (system(md5_line) != 0) {
        printf("Error: md5sum command failed\n");
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

uint64_t oem_get_file_size(const char *filename)
{
    struct stat st;

    if (stat(filename, &st) != 0) {
        printf("Error: Cannot stat file %s: %s\n", filename, strerror(errno));
        return 0;
    }

    return (uint64_t)st.st_size;
}

/*
 * oem_hex_char_to_nibble - Convert one hexadecimal character to its value.
 *
 * @c : character to convert ('0'-'9', 'a'-'f', 'A'-'F')
 *
 * Returns 0..15 on success, -1 if @c is not a hexadecimal digit.
 */
static int oem_hex_char_to_nibble(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

/*
 * oem_parse_hex_bytes - Parse a "0x"-prefixed hex string into a byte array.
 *
 * @str      : input string, must start with "0x" or "0X" (e.g. "0xA5", "0x1234")
 * @buf      : output buffer that receives the parsed bytes (big-endian order,
 *             i.e. "0x1234" -> buf[0]=0x12, buf[1]=0x34)
 * @buf_size : capacity of @buf in bytes
 * @out_len  : [out] number of bytes written into @buf
 *
 * An odd number of hex digits is treated as having an implicit leading '0'
 * (e.g. "0xA" -> 0x0A, "0x123" -> 0x01 0x23).
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL on invalid input or when the
 * parsed data does not fit in @buf.
 */
int oem_parse_hex_bytes(const char *str, uint8_t *buf, size_t buf_size, size_t *out_len)
{
    const char *hex;
    size_t digits;
    size_t bytes;
    size_t i;
    size_t pos = 0;

    if (NULL == str || NULL == buf || NULL == out_len || 0 == buf_size)
        return OEM_ERR_FAIL;

    if (str[0] != '0' || (str[1] != 'x' && str[1] != 'X')) {
        printf("Error: '%s' must be a hex string starting with '0x' (e.g., 0xA5)\n", str);
        return OEM_ERR_FAIL;
    }

    hex = str + 2;
    digits = strlen(hex);
    if (0 == digits) {
        printf("Error: '%s' contains no hex digits\n", str);
        return OEM_ERR_FAIL;
    }

    bytes = (digits + 1) / 2;
    if (bytes > buf_size) {
        printf("Error: '%s' too long (max %zu bytes)\n", str, buf_size);
        return OEM_ERR_FAIL;
    }

    for (i = 0; i < bytes; i++) {
        int hi = 0;
        int lo;

        /* First byte consumes only one digit when the digit count is odd */
        if (!(0 == i && 1 == (digits % 2)))
            hi = oem_hex_char_to_nibble(hex[pos++]);
        lo = oem_hex_char_to_nibble(hex[pos++]);

        if (hi < 0 || lo < 0) {
            printf("Error: invalid hex digit in '%s'\n", str);
            return OEM_ERR_FAIL;
        }
        buf[i] = (uint8_t)((hi << 4) | lo);
    }

    *out_len = bytes;
    return OEM_ERR_OK;
}

/*
 * oem_dump_hex - Print a buffer in `hexdump -C` style.
 *
 * @base : address shown in the first column for buf[0]
 *         (e.g. the device offset the data was read from)
 * @buf  : data to print
 * @len  : number of bytes in @buf
 *
 * Output example (16 bytes per line):
 *   00000000  12 34 12 34 00 00 00 00  00 00 00 00 00 00 00 00  |.4.4............|
 *
 * For continuous output across multiple calls, pass @len as a multiple of
 * 16 for every call except the last so that lines stay aligned.
 */
void oem_dump_hex(uint64_t base, const uint8_t *buf, size_t len)
{
    size_t line;

    if (NULL == buf)
        return;

    for (line = 0; line < len; line += OEM_DUMP_BYTES_PER_LINE) {
        size_t i;

        printf("%08" PRIx64 "  ", base + line);

        for (i = 0; i < OEM_DUMP_BYTES_PER_LINE; i++) {
            if (line + i < len)
                printf("%02x ", buf[line + i]);
            else
                printf("   ");
            if (OEM_DUMP_BYTES_HALF_LINE - 1 == i)
                printf(" ");
        }

        printf(" |");
        for (i = 0; i < OEM_DUMP_BYTES_PER_LINE && line + i < len; i++)
            printf("%c", isprint(buf[line + i]) ? buf[line + i] : '.');
        printf("|\n");
    }
}

/*
 * oem_pwrite_all - Write the whole buffer to @fd at a given offset.
 *
 * @fd     : open file descriptor (writable)
 * @buf    : data to write
 * @len    : number of bytes to write
 * @offset : absolute byte offset in the file/device
 *
 * Retries on short writes and EINTR (see "EINTR handling" above) until all
 * @len bytes are written.  The file position of @fd is not changed
 * (uses pwrite(2)).
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL on I/O error.
 */
int oem_pwrite_all(int fd, const uint8_t *buf, size_t len, uint64_t offset)
{
    size_t done = 0;

    if (fd < 0 || (NULL == buf && len > 0))
        return OEM_ERR_FAIL;

    while (done < len) {
        ssize_t n = pwrite(fd, buf + done, len - done, (off_t)(offset + done));

        if (n < 0) {
            if (EINTR == errno)
                continue; /* interrupted before any transfer, not an I/O error; see "EINTR handling" */
            printf("Error: pwrite failed at offset %" PRIu64 " (%s)\n", offset + done, strerror(errno));
            return OEM_ERR_FAIL;
        }
        if (0 == n) {
            printf("Error: pwrite wrote 0 bytes at offset %" PRIu64 "\n", offset + done);
            return OEM_ERR_FAIL;
        }
        done += (size_t)n;
    }

    return OEM_ERR_OK;
}

/*
 * oem_pread_all - Read exactly @len bytes from @fd at a given offset.
 *
 * @fd     : open file descriptor (readable)
 * @buf    : destination buffer (at least @len bytes)
 * @len    : number of bytes to read
 * @offset : absolute byte offset in the file/device
 *
 * Retries on short reads and EINTR (see "EINTR handling" above) until all
 * @len bytes are read.  Reaching EOF before @len bytes is treated as an error.
 * The file position of @fd is not changed (uses pread(2)).
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL on I/O error or early EOF.
 */
int oem_pread_all(int fd, uint8_t *buf, size_t len, uint64_t offset)
{
    size_t done = 0;

    if (fd < 0 || (NULL == buf && len > 0))
        return OEM_ERR_FAIL;

    while (done < len) {
        ssize_t n = pread(fd, buf + done, len - done, (off_t)(offset + done));

        if (n < 0) {
            if (EINTR == errno)
                continue; /* interrupted before any transfer, not an I/O error; see "EINTR handling" */
            printf("Error: pread failed at offset %" PRIu64 " (%s)\n", offset + done, strerror(errno));
            return OEM_ERR_FAIL;
        }
        if (0 == n) {
            printf("Error: unexpected EOF at offset %" PRIu64 "\n", offset + done);
            return OEM_ERR_FAIL;
        }
        done += (size_t)n;
    }

    return OEM_ERR_OK;
}

/*
 * oem_validate_dev_path - Sanity check a device path supplied by the user.
 *
 * @device : device path (e.g. "/dev/mmcblk0")
 *
 * Only non-empty absolute paths under /dev/ that do not contain ".." are
 * accepted, so raw commands cannot be redirected to arbitrary files.
 *
 * Returns OEM_ERR_OK if acceptable, OEM_ERR_FAIL otherwise.
 */
int oem_validate_dev_path(const char *device)
{
    if (NULL == device || '\0' == device[0]) {
        printf("Error: device must not be empty\n");
        return OEM_ERR_FAIL;
    }

    if (strncmp(device, OEM_DEV_PATH_PREFIX, strlen(OEM_DEV_PATH_PREFIX)) != 0 || NULL != strstr(device, "..")) {
        printf("Error: invalid device '%s' (must be under " OEM_DEV_PATH_PREFIX ")\n", device);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * oem_blkdev_open_range - Open a block device and verify an access range.
 *
 * @device : block device path (e.g. "/dev/mmcblk0")
 * @flags  : open(2) access flags (O_RDONLY / O_WRONLY / O_RDWR);
 *           O_CLOEXEC is added automatically
 * @offset : starting byte offset of the intended access
 * @len    : length in bytes of the intended access
 *
 * Steps:
 *   1. Validate @device with oem_validate_dev_path().
 *   2. open(2) the device.
 *   3. Query the device size via BLKGETSIZE64 (fails if not a block device).
 *   4. Reject the request if [@offset, @offset + @len) exceeds the device.
 *
 * Returns a valid file descriptor on success (caller must close(2) it),
 * or -1 on failure (an error message has already been printed).
 */
int oem_blkdev_open_range(const char *device, int flags, uint64_t offset, uint64_t len)
{
    uint64_t dev_size = 0;
    uint64_t range_end;
    int fd;

    if (OEM_ERR_OK != oem_validate_dev_path(device))
        return -1;

    if (len > UINT64_MAX - offset) {
        printf("Error: range offset=%" PRIu64 " len=%" PRIu64 " overflows\n", offset, len);
        return -1;
    }
    range_end = offset + len;

    fd = open(device, flags | O_CLOEXEC);
    if (fd < 0) {
        printf("Error: failed to open %s (%s)\n", device, strerror(errno));
        return -1;
    }

    if (ioctl(fd, BLKGETSIZE64, &dev_size) != 0) {
        printf("Error: failed to get size of %s, not a block device? (%s)\n", device, strerror(errno));
        close(fd);
        return -1;
    }

    if (range_end > dev_size) {
        printf("Error: range [%" PRIu64 ", %" PRIu64 ") exceeds %s size %" PRIu64 " bytes\n", offset, range_end,
               device, dev_size);
        close(fd);
        return -1;
    }

    return fd;
}

/*
 * oem_dev_close - close(2) a device fd and report failures.
 *
 * @fd     : file descriptor to close
 * @device : device path (used only for the error message)
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL if close(2) failed.
 */
static int oem_dev_close(int fd, const char *device)
{
    if (close(fd) != 0) {
        printf("Error: close %s failed (%s)\n", device, strerror(errno));
        return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}

/*
 * oem_raw_dump_range - Read a byte range from an open fd and hexdump it.
 *
 * @fd     : open, readable file descriptor
 * @offset : starting byte offset
 * @nums   : number of bytes to read
 *
 * Reads in OEM_RAW_CHUNK_SZ chunks (a multiple of 16) so dump lines stay
 * aligned and a large @nums does not need a large buffer.
 * Shared by the block device and MTD raw-read paths.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL on read error.
 */
static int oem_raw_dump_range(int fd, uint64_t offset, uint64_t nums)
{
    uint8_t chunk[OEM_RAW_CHUNK_SZ];
    uint64_t done = 0;

    while (done < nums) {
        size_t chunk_len = sizeof(chunk);

        if ((uint64_t)chunk_len > nums - done)
            chunk_len = (size_t)(nums - done);

        if (OEM_ERR_OK != oem_pread_all(fd, chunk, chunk_len, offset + done))
            return OEM_ERR_FAIL;

        oem_dump_hex(offset + done, chunk, chunk_len);
        done += chunk_len;
    }

    return OEM_ERR_OK;
}

/*
 * oem_fill_pattern - Fill a buffer with a repeating pattern.
 *
 * @dst     : destination buffer
 * @len     : number of bytes to fill
 * @pattern : pattern bytes
 * @pat_len : pattern length in bytes (must be > 0)
 * @phase   : pattern index of dst[0], i.e. how many pattern bytes have
 *            already been emitted before this buffer
 *
 * dst[i] = pattern[(phase + i) % pat_len], which keeps the pattern
 * continuous when one logical write is split into several buffers.
 */
static void oem_fill_pattern(uint8_t *dst, size_t len, const uint8_t *pattern, size_t pat_len, uint64_t phase)
{
    size_t i;

    for (i = 0; i < len; i++)
        dst[i] = pattern[(size_t)((phase + i) % pat_len)];
}

/*
 * oem_raw_prepare_pattern - Parse @data and compute the total write length.
 *
 * @data      : hex pattern string (e.g. "0x1234")
 * @nums      : repeat count (must be > 0)
 * @pattern   : [out] buffer of OEM_RAW_PATTERN_MAX bytes for parsed pattern
 * @pat_len   : [out] parsed pattern length in bytes
 * @total_len : [out] pattern length * @nums
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL on invalid arguments.
 */
static int oem_raw_prepare_pattern(const char *data, uint32_t nums, uint8_t *pattern, size_t *pat_len,
                                   uint64_t *total_len)
{
    if (NULL == data || 0 == nums) {
        printf("Error: invalid raw write arguments\n");
        return OEM_ERR_FAIL;
    }

    if (OEM_ERR_OK != oem_parse_hex_bytes(data, pattern, OEM_RAW_PATTERN_MAX, pat_len))
        return OEM_ERR_FAIL;

    /* uint64_t: pat_len(<=64) * nums(<=UINT32_MAX) cannot overflow */
    *total_len = (uint64_t)(*pat_len) * (uint64_t)nums;
    return OEM_ERR_OK;
}

/*
 * oem_blkdev_raw_read - Read raw bytes from a block device and hexdump them.
 *
 * @device : block device path (e.g. "/dev/mmcblk0")
 * @offset : starting byte offset in the device
 * @nums   : number of bytes to read (must be > 0)
 *
 * Equivalent shell command:
 *   dd if=<device> bs=1 skip=<offset> count=<nums> | hexdump -C
 *
 * The range is bounds-checked against the device size before reading.
 * For SPI NOR flash use oem_mtd_nor_raw_read() instead.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_blkdev_raw_read(const char *device, uint32_t offset, uint32_t nums)
{
    int fd;
    int ret;

    if (0 == nums) {
        printf("Error: nums must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    fd = oem_blkdev_open_range(device, O_RDONLY, offset, nums);
    if (fd < 0)
        return OEM_ERR_FAIL;

    printf("Raw read %s: offset=%" PRIu32 ", nums=%" PRIu32 "\n", device, offset, nums);

    ret = oem_raw_dump_range(fd, offset, nums);

    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}

/*
 * oem_blkdev_raw_write - Write a repeated hex pattern to a block device.
 *
 * @device : block device path (e.g. "/dev/mmcblk0")
 * @data   : hex pattern string, e.g. "0xA5" / "0x1234"
 *           (at most OEM_RAW_PATTERN_MAX bytes)
 * @offset : starting byte offset in the device
 * @nums   : number of times the pattern is repeated (must be > 0)
 *
 * Total bytes written = pattern_len * @nums.
 *   e.g. data=0x1234, nums=4 -> "12 34 12 34 12 34 12 34" (8 bytes)
 *
 * The whole range is bounds-checked against the device size before any
 * write occurs, and fsync(2) is called at the end (like dd conv=fsync).
 * Block devices (eMMC) handle erase internally; for SPI NOR flash use
 * oem_mtd_nor_raw_erase() / oem_mtd_nor_raw_update(), since NOR
 * requires an explicit erase.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_blkdev_raw_write(const char *device, const char *data, uint32_t offset, uint32_t nums)
{
    uint8_t pattern[OEM_RAW_PATTERN_MAX];
    uint8_t chunk[OEM_RAW_CHUNK_SZ];
    size_t pat_len = 0;
    uint64_t total_len = 0;
    uint64_t written = 0;
    int fd;
    int ret = OEM_ERR_FAIL;

    if (OEM_ERR_OK != oem_raw_prepare_pattern(data, nums, pattern, &pat_len, &total_len))
        return OEM_ERR_FAIL;

    fd = oem_blkdev_open_range(device, O_WRONLY, offset, total_len);
    if (fd < 0)
        return OEM_ERR_FAIL;

    printf("Raw write %s: pattern=%s (%zu bytes) x %" PRIu32 " = %" PRIu64 " bytes, offset=%" PRIu32 "\n", device,
           data, pat_len, nums, total_len, offset);

    while (written < total_len) {
        size_t chunk_len = sizeof(chunk);

        if ((uint64_t)chunk_len > total_len - written)
            chunk_len = (size_t)(total_len - written);

        oem_fill_pattern(chunk, chunk_len, pattern, pat_len, written);

        if (OEM_ERR_OK != oem_pwrite_all(fd, chunk, chunk_len, (uint64_t)offset + written))
            goto out;

        written += chunk_len;
    }

    /* Flush to the physical media (equivalent to dd conv=fsync) */
    if (fsync(fd) != 0) {
        printf("Error: fsync %s failed (%s)\n", device, strerror(errno));
        goto out;
    }

    printf("%" PRIu64 " bytes written to %s at offset %" PRIu32 "\n", written, device, offset);
    ret = OEM_ERR_OK;

out:
    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}


/*
 * oem_print_hex_bytes - Print a byte array as a "0x..." hex string (no newline).
 */
static void oem_print_hex_bytes(const uint8_t *buf, size_t len)
{
    size_t i;

    printf("0x");
    for (i = 0; i < len; i++)
        printf("%02x", buf[i]);
}

/*
 * oem_blkdev_write_verify - Write a repeated pattern, flush it to the media
 *                           and read it back for comparison.
 *
 * @fd        : block device fd opened with O_RDWR
 * @device    : device path (used only for messages)
 * @pattern   : pattern bytes (repeated over the whole range)
 * @pat_len   : pattern length in bytes (> 0)
 * @offset    : starting byte offset in the device
 * @total_len : number of bytes to write
 * @tag       : label printed on mismatch (e.g. "loop 3", "pre-process")
 *
 * Steps: write -> fsync(2) -> BLKFLSBUF (drop the page cache so the
 * read-back comes from the media instead of RAM) -> read back and compare.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL on I/O error or mismatch.
 */
static int oem_blkdev_write_verify(int fd, const char *device, const uint8_t *pattern, size_t pat_len,
                                   uint64_t offset, uint64_t total_len, const char *tag)
{
    uint8_t chunk[OEM_RAW_CHUNK_SZ];
    uint8_t verify_buf[OEM_RAW_CHUNK_SZ];
    uint64_t done;

    /* Write */
    for (done = 0; done < total_len;) {
        size_t chunk_len = sizeof(chunk);

        if ((uint64_t)chunk_len > total_len - done)
            chunk_len = (size_t)(total_len - done);

        oem_fill_pattern(chunk, chunk_len, pattern, pat_len, done);

        if (OEM_ERR_OK != oem_pwrite_all(fd, chunk, chunk_len, offset + done))
            return OEM_ERR_FAIL;

        done += chunk_len;
    }

    /* Flush to the physical media (equivalent to dd conv=fsync) */
    if (fsync(fd) != 0) {
        printf("Error: fsync %s failed (%s)\n", device, strerror(errno));
        return OEM_ERR_FAIL;
    }

    /* Drop cached pages so the read-back hits the media, not the page cache */
    if (ioctl(fd, BLKFLSBUF, 0) != 0)
        printf("Warning: BLKFLSBUF %s failed (%s), read-back may be served from cache\n", device, strerror(errno));

    /* Read back and verify */
    for (done = 0; done < total_len;) {
        size_t chunk_len = sizeof(chunk);

        if ((uint64_t)chunk_len > total_len - done)
            chunk_len = (size_t)(total_len - done);

        oem_fill_pattern(chunk, chunk_len, pattern, pat_len, done);

        if (OEM_ERR_OK != oem_pread_all(fd, verify_buf, chunk_len, offset + done))
            return OEM_ERR_FAIL;

        if (0 != memcmp(chunk, verify_buf, chunk_len)) {
            size_t i;

            for (i = 0; i < chunk_len && chunk[i] == verify_buf[i]; i++)
                ;
            printf("Error: %s verify mismatch at offset %" PRIu64 " (wrote 0x%02x, read 0x%02x)\n", tag,
                   offset + done + i, chunk[i], verify_buf[i]);
            return OEM_ERR_FAIL;
        }

        done += chunk_len;
    }

    return OEM_ERR_OK;
}

/*
 * oem_blkdev_raw_stress - Repeatedly write a hex pattern to a block device,
 *                         fsync it and read it back to verify the data.
 *
 * @device : block device path (e.g. "/dev/mmcblk0")
 * @data   : hex pattern string, e.g. "0xA5" / "0x1234"
 *           (at most OEM_RAW_PATTERN_MAX bytes)
 * @offset : starting byte offset in the device
 * @nums   : number of times the pattern is repeated (must be > 0)
 * @loops  : number of write/verify iterations (must be > 0)
 *
 * To make sure a write that silently did not reach the media cannot pass
 * because the old data happened to be identical, the data of consecutive
 * writes always differs:
 *   pre-process (not counted in @loops, runs once):
 *             write 0xFF over the range, sync, read back and verify
 *   loop 1  : pattern
 *   loop 2  : ~pattern (every bit inverted)
 *   loop 3  : pattern ... (alternating)
 *
 * Every write is followed by fsync(2) + BLKFLSBUF + read-back compare.
 * Limitation: bytes of the pattern that are 0xFF cannot be distinguished
 * from the pre-process data in loop 1 (from loop 2 on every byte changes).
 * After the test the range holds the pattern if @loops is odd, otherwise
 * ~pattern.
 *
 * Stops at the first I/O error or data mismatch.
 *
 * Returns OEM_ERR_OK if all loops pass, OEM_ERR_FAIL otherwise.
 */
int oem_blkdev_raw_stress(const char *device, const char *data, uint32_t offset, uint32_t nums, uint32_t loops)
{
    uint8_t pattern[OEM_RAW_PATTERN_MAX];
    uint8_t inverted[OEM_RAW_PATTERN_MAX];
    const uint8_t prefill = 0xFF;
    char tag[32];
    size_t pat_len = 0;
    size_t i;
    uint64_t total_len = 0;
    int fd;
    int ret = OEM_ERR_FAIL;

    if (0 == loops) {
        printf("Error: loops must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    if (OEM_ERR_OK != oem_raw_prepare_pattern(data, nums, pattern, &pat_len, &total_len))
        return OEM_ERR_FAIL;

    for (i = 0; i < pat_len; i++)
        inverted[i] = (uint8_t)~pattern[i];

    /* O_RDWR: the same fd is used to write and to read back */
    fd = oem_blkdev_open_range(device, O_RDWR, offset, total_len);
    if (fd < 0)
        return OEM_ERR_FAIL;

    printf("Raw stress %s: %zu bytes x %" PRIu32 " = %" PRIu64 " bytes, offset=%" PRIu32 ", loops=%" PRIu32 "\n",
           device, pat_len, nums, total_len, offset, loops);
    printf("  pattern  : ");
    oem_print_hex_bytes(pattern, pat_len);
    printf("\n  ~pattern : ");
    oem_print_hex_bytes(inverted, pat_len);
    printf("\n  pre-process : fill 0xff once (not counted in loops)\n");

    /* Pre-process (outside the loops): fill 0xFF so the first loop writes different data */
    if (OEM_ERR_OK != oem_blkdev_write_verify(fd, device, &prefill, 1, offset, total_len, "pre-process"))
        goto out;
    printf("Pre-process: filled 0xff, %" PRIu64 " bytes synced and verified\n", total_len);

    for (uint32_t loop = 0; loop < loops; loop++) {
        const uint8_t *cur = (0 == loop % 2) ? pattern : inverted;

        snprintf(tag, sizeof(tag), "loop %" PRIu32, loop + 1);

        if (OEM_ERR_OK != oem_blkdev_write_verify(fd, device, cur, pat_len, offset, total_len, tag))
            goto out;

        printf("Loop %" PRIu32 "/%" PRIu32 ": wrote %s, %" PRIu64 " bytes synced and verified\n", loop + 1, loops,
               (0 == loop % 2) ? "pattern" : "~pattern", total_len);
    }

    ret = OEM_ERR_OK;

out:
    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}

/* ==========================================================================
 * MTD generic helpers (oem_mtd_*) - flash-type independent, shared by the
 * SPI NOR helpers below and future SPI NAND helpers (oem_mtd_nand_*).
 * ========================================================================== */

/*
 * oem_mtd_type_name - Human readable name of an MTD type (for error messages).
 *
 * @type : MTD type from <mtd/mtd-abi.h> (MTD_NORFLASH, MTD_NANDFLASH, ...)
 */
static const char *oem_mtd_type_name(uint8_t type)
{
    switch (type) {
    case MTD_NORFLASH:
        return "NOR flash";
    case MTD_NANDFLASH:
        return "NAND flash";
    case MTD_MLCNANDFLASH:
        return "MLC NAND flash";
    default:
        return "other";
    }
}

/*
 * oem_mtd_open - Open an MTD char device (/dev/mtdX) and query its info.
 *
 * @device        : MTD char device path (e.g. "/dev/mtd6")
 * @flags         : open(2) access flags (O_RDONLY / O_RDWR); O_CLOEXEC is added
 * @expected_type : required MTD type (MTD_NORFLASH, MTD_NANDFLASH, ...), so
 *                  NOR-only / NAND-only callers cannot open the wrong kind
 *                  of flash (NOR logic does not handle NAND bad blocks / OOB)
 * @info          : [out] partition info from MEMGETINFO (size, erasesize, type...)
 *
 * Steps:
 *   1. Validate @device with oem_validate_dev_path().
 *   2. open(2) the device and query MEMGETINFO (fails if not an MTD device).
 *   3. Require info->type == @expected_type, a non-zero erasesize, and
 *      MTD_WRITEABLE when opened for writing.
 *
 * Returns a valid file descriptor on success (caller must close(2) it),
 * or -1 on failure (an error message has already been printed).
 */
static int oem_mtd_open(const char *device, int flags, uint8_t expected_type, struct mtd_info_user *info)
{
    int fd;

    if (OEM_ERR_OK != oem_validate_dev_path(device))
        return -1;

    fd = open(device, flags | O_CLOEXEC);
    if (fd < 0) {
        printf("Error: failed to open %s (%s)\n", device, strerror(errno));
        return -1;
    }

    if (ioctl(fd, MEMGETINFO, info) != 0) {
        printf("Error: MEMGETINFO on %s failed, not an MTD device? (%s)\n", device, strerror(errno));
        goto fail;
    }

    if (expected_type != info->type) {
        printf("Error: %s has mtd type %u, expected %u (%s)\n", device, info->type, expected_type,
               oem_mtd_type_name(expected_type));
        goto fail;
    }

    if (0 == info->erasesize) {
        printf("Error: %s reports erasesize 0\n", device);
        goto fail;
    }

    if (O_RDONLY != (flags & O_ACCMODE) && !(info->flags & MTD_WRITEABLE)) {
        printf("Error: %s is read-only\n", device);
        goto fail;
    }

    return fd;

fail:
    close(fd);
    return -1;
}

/*
 * oem_mtd_check_range - Verify that a byte range lies inside the partition.
 *
 * @device : device path (used only for the error message)
 * @info   : partition info returned by oem_mtd_open()
 * @offset : starting byte offset inside the partition
 * @len    : length in bytes
 *
 * Returns OEM_ERR_OK if [@offset, @offset + @len) fits, OEM_ERR_FAIL otherwise.
 */
static int oem_mtd_check_range(const char *device, const struct mtd_info_user *info, uint64_t offset, uint64_t len)
{
    if (len > UINT64_MAX - offset || offset + len > info->size) {
        printf("Error: range [0x%" PRIx64 ", 0x%" PRIx64 ") exceeds %s size 0x%" PRIx32 " bytes\n", offset,
               offset + len, device, info->size);
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * oem_mtd_open_range - oem_mtd_open() + oem_mtd_check_range() in one call.
 *
 * @expected_type : required MTD type, see oem_mtd_open()
 *
 * Returns a valid file descriptor on success (caller must close(2) it),
 * or -1 on failure (an error message has already been printed).
 */
static int oem_mtd_open_range(const char *device, int flags, uint8_t expected_type, uint64_t offset, uint64_t len,
                              struct mtd_info_user *info)
{
    int fd = oem_mtd_open(device, flags, expected_type, info);

    if (fd < 0)
        return -1;

    if (OEM_ERR_OK != oem_mtd_check_range(device, info, offset, len)) {
        close(fd);
        return -1;
    }

    return fd;
}

/*
 * oem_mtd_erase_block - Erase one erase block of an MTD partition.
 *
 * @fd          : MTD char device fd opened with O_RDWR
 * @block_start : start offset of the erase block (aligned to erasesize)
 * @erasesize   : erase block size in bytes
 *
 * After erasing, every byte in the block reads back as 0xFF.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL if MEMERASE failed.
 */
static int oem_mtd_erase_block(int fd, uint32_t block_start, uint32_t erasesize)
{
    struct erase_info_user erase;

    erase.start = block_start;
    erase.length = erasesize;

    if (ioctl(fd, MEMERASE, &erase) != 0) {
        printf("Error: MEMERASE at 0x%08" PRIx32 " (size 0x%" PRIx32 ") failed (%s)\n", block_start, erasesize,
               strerror(errno));
        return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * oem_mtd_verify_range - Read back a range and compare it with expected data.
 *
 * @fd       : readable MTD fd
 * @expected : bytes that should be in flash
 * @len      : number of bytes to compare
 * @offset   : starting byte offset of @expected in the partition
 * @scratch  : buffer of at least @len bytes for the read-back data
 *
 * On mismatch, the first differing address and both values are printed.
 *
 * Returns OEM_ERR_OK if identical, OEM_ERR_FAIL on mismatch or read error.
 */
static int oem_mtd_verify_range(int fd, const uint8_t *expected, size_t len, uint64_t offset, uint8_t *scratch)
{
    size_t i;

    if (OEM_ERR_OK != oem_pread_all(fd, scratch, len, offset))
        return OEM_ERR_FAIL;

    if (0 == memcmp(expected, scratch, len))
        return OEM_ERR_OK;

    for (i = 0; i < len && expected[i] == scratch[i]; i++)
        ;

    printf("Error: verify mismatch at 0x%08" PRIx64 " (wrote 0x%02x, read 0x%02x)\n", offset + i, expected[i],
           scratch[i]);
    return OEM_ERR_FAIL;
}

/* ==========================================================================
 * SPI NOR helpers (oem_mtd_nor_*) - rely on NOR semantics: byte-granular
 * program, (old AND new) program result, no bad blocks, no ECC / OOB.
 * ========================================================================== */

/*
 * oem_mtd_nor_raw_read - Read raw bytes from an MTD NOR partition and hexdump them.
 *
 * @device : MTD char device path (e.g. "/dev/mtd6")
 * @offset : starting byte offset inside the partition
 * @nums   : number of bytes to read (must be > 0)
 *
 * Equivalent shell command:
 *   dd if=<device> bs=1 skip=<offset> count=<nums> | hexdump -C
 *
 * NOR flash supports byte-granular reads, so no alignment is required.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_mtd_nor_raw_read(const char *device, uint32_t offset, uint32_t nums)
{
    struct mtd_info_user info;
    int fd;
    int ret;

    if (0 == nums) {
        printf("Error: nums must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    fd = oem_mtd_open_range(device, O_RDONLY, MTD_NORFLASH, offset, nums, &info);
    if (fd < 0)
        return OEM_ERR_FAIL;

    printf("Raw read %s: offset=0x%" PRIx32 ", nums=%" PRIu32 "\n", device, offset, nums);

    ret = oem_raw_dump_range(fd, offset, nums);

    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}

/*
 * oem_mtd_nor_raw_write - Program a repeated hex pattern into an MTD NOR
 *                         partition WITHOUT reading old data or erasing.
 *
 * @device : MTD char device path (e.g. "/dev/mtd6")
 * @data   : hex pattern string, e.g. "0xA5" / "0x1234"
 *           (at most OEM_RAW_PATTERN_MAX bytes)
 * @offset : starting byte offset inside the partition
 * @nums   : number of times the pattern is repeated (must be > 0)
 *
 * Total bytes written = pattern_len * @nums.
 *   e.g. data=0x1234, nums=4 -> "12 34 12 34 12 34 12 34" (8 bytes)
 *
 * NOR flash programming can only change bits 1 -> 0, so the result in
 * flash is (old_data AND new_data).  The target range must therefore be
 * erased beforehand (see oem_mtd_nor_raw_erase()) for the data to land as-is.
 * Every chunk is read back and compared; a mismatch usually means the
 * target was not erased.  Use oem_mtd_nor_raw_update() to write arbitrary
 * data while preserving the rest of the erase block.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_mtd_nor_raw_write(const char *device, const char *data, uint32_t offset, uint32_t nums)
{
    struct mtd_info_user info;
    uint8_t pattern[OEM_RAW_PATTERN_MAX];
    uint8_t chunk[OEM_RAW_CHUNK_SZ];
    uint8_t verify_buf[OEM_RAW_CHUNK_SZ];
    size_t pat_len = 0;
    uint64_t total_len = 0;
    uint64_t written = 0;
    int fd;
    int ret = OEM_ERR_FAIL;

    if (OEM_ERR_OK != oem_raw_prepare_pattern(data, nums, pattern, &pat_len, &total_len))
        return OEM_ERR_FAIL;

    fd = oem_mtd_open_range(device, O_RDWR, MTD_NORFLASH, offset, total_len, &info);
    if (fd < 0)
        return OEM_ERR_FAIL;

    printf("Raw write %s: pattern=%s (%zu bytes) x %" PRIu32 " = %" PRIu64 " bytes, offset=0x%" PRIx32
           " (no erase)\n",
           device, data, pat_len, nums, total_len, offset);

    while (written < total_len) {
        size_t chunk_len = sizeof(chunk);
        uint64_t chunk_off = (uint64_t)offset + written;

        if ((uint64_t)chunk_len > total_len - written)
            chunk_len = (size_t)(total_len - written);

        oem_fill_pattern(chunk, chunk_len, pattern, pat_len, written);

        if (OEM_ERR_OK != oem_pwrite_all(fd, chunk, chunk_len, chunk_off))
            goto out;

        if (OEM_ERR_OK != oem_mtd_verify_range(fd, chunk, chunk_len, chunk_off, verify_buf)) {
            printf("Hint: NOR can only program bits 1->0; run raw-erase on the target block(s) first, "
                   "or use raw-update to keep existing data\n");
            goto out;
        }

        written += chunk_len;
    }

    printf("%" PRIu64 " bytes written to %s at offset 0x%" PRIx32 " (verified)\n", written, device, offset);
    ret = OEM_ERR_OK;

out:
    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}

/*
 * oem_mtd_nor_raw_update - Write a repeated hex pattern to an MTD NOR partition
 *                          with read-modify-erase-write, preserving data outside
 *                          the requested range.
 *
 * @device : MTD char device path (e.g. "/dev/mtd6")
 * @data   : hex pattern string, e.g. "0xA5" / "0x1234"
 *           (at most OEM_RAW_PATTERN_MAX bytes)
 * @offset : starting byte offset inside the partition
 * @nums   : number of times the pattern is repeated (must be > 0)
 *
 * Total bytes written = pattern_len * @nums.
 *
 * For every erase block touched by [offset, offset + total_len):
 *   1. read the whole block into RAM     (backup data outside the range)
 *   2. overlay the pattern bytes         (pattern phase kept across blocks)
 *   3. MEMERASE the block                (block becomes 0xFF)
 *   4. write the whole block back
 *   5. read back and compare             (mtdchar does not verify)
 *
 * A power loss between steps 3 and 4 loses the rest of that erase block.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_mtd_nor_raw_update(const char *device, const char *data, uint32_t offset, uint32_t nums)
{
    struct mtd_info_user info;
    uint8_t pattern[OEM_RAW_PATTERN_MAX];
    uint8_t *block_buf = NULL;
    uint8_t *verify_buf = NULL;
    size_t pat_len = 0;
    uint64_t total_len = 0;
    uint64_t range_end;
    uint64_t block_start;
    uint32_t block_count = 0;
    int fd;
    int ret = OEM_ERR_FAIL;

    if (OEM_ERR_OK != oem_raw_prepare_pattern(data, nums, pattern, &pat_len, &total_len))
        return OEM_ERR_FAIL;

    fd = oem_mtd_open_range(device, O_RDWR, MTD_NORFLASH, offset, total_len, &info);
    if (fd < 0)
        return OEM_ERR_FAIL;

    block_buf = malloc(info.erasesize);
    verify_buf = malloc(info.erasesize);
    if (NULL == block_buf || NULL == verify_buf) {
        printf("Error: failed to allocate %" PRIu32 " bytes for erase block buffer\n", info.erasesize);
        goto out;
    }

    range_end = (uint64_t)offset + total_len;

    printf("Raw update %s: pattern=%s (%zu bytes) x %" PRIu32 " = %" PRIu64 " bytes, offset=0x%" PRIx32
           ", erasesize=0x%" PRIx32 "\n",
           device, data, pat_len, nums, total_len, offset, info.erasesize);

    /* Walk every erase block that intersects [offset, range_end) */
    for (block_start = (uint64_t)offset - ((uint64_t)offset % info.erasesize); block_start < range_end;
         block_start += info.erasesize) {
        uint64_t block_end = block_start + info.erasesize;
        uint64_t mod_start = (block_start > offset) ? block_start : offset;
        uint64_t mod_end = (block_end < range_end) ? block_end : range_end;

        /* 1. Backup the whole block so bytes outside the range survive */
        if (OEM_ERR_OK != oem_pread_all(fd, block_buf, info.erasesize, block_start))
            goto out;

        /* 2. Overlay pattern; phase = bytes of the range already emitted */
        oem_fill_pattern(block_buf + (mod_start - block_start), (size_t)(mod_end - mod_start), pattern, pat_len,
                         mod_start - offset);

        /* 3. Erase (NOR cannot program bits 0 -> 1 without erase) */
        if (OEM_ERR_OK != oem_mtd_erase_block(fd, (uint32_t)block_start, info.erasesize))
            goto out;

        /* 4. Program the whole block back */
        if (OEM_ERR_OK != oem_pwrite_all(fd, block_buf, info.erasesize, block_start))
            goto out;

        /* 5. Verify */
        if (OEM_ERR_OK != oem_mtd_verify_range(fd, block_buf, info.erasesize, block_start, verify_buf))
            goto out;

        block_count++;
    }

    printf("%" PRIu64 " bytes updated in %s at offset 0x%" PRIx32 " (%" PRIu32
           " erase blocks read/erased/written/verified)\n",
           total_len, device, offset, block_count);
    ret = OEM_ERR_OK;

out:
    free(block_buf);
    free(verify_buf);
    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}

/*
 * oem_mtd_nor_raw_erase - Erase whole erase blocks of an MTD NOR partition.
 *
 * @device : MTD char device path (e.g. "/dev/mtd6")
 * @block  : index of the first erase block (0-based, relative to the partition)
 * @nums   : number of erase blocks to erase (must be > 0)
 *
 * Erases bytes [block * erasesize, (block + nums) * erasesize); every byte
 * in that range reads back as 0xFF afterwards.  The erase block size comes
 * from MEMGETINFO (4 KB with CONFIG_MTD_SPI_NOR_USE_4K_SECTORS).
 * Blocks are erased one by one so a failure reports the exact block.
 *
 * Returns OEM_ERR_OK on success, OEM_ERR_FAIL otherwise.
 */
int oem_mtd_nor_raw_erase(const char *device, uint32_t block, uint32_t nums)
{
    struct mtd_info_user info;
    uint64_t start;
    uint64_t len;
    uint32_t i;
    int fd;
    int ret = OEM_ERR_FAIL;

    if (0 == nums) {
        printf("Error: nums must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    fd = oem_mtd_open(device, O_RDWR, MTD_NORFLASH, &info);
    if (fd < 0)
        return OEM_ERR_FAIL;

    /* uint64_t: block/nums (<=UINT32_MAX) * erasesize (<=UINT32_MAX) cannot overflow */
    start = (uint64_t)block * info.erasesize;
    len = (uint64_t)nums * info.erasesize;

    if (OEM_ERR_OK != oem_mtd_check_range(device, &info, start, len)) {
        printf("Hint: %s has %" PRIu32 " erase blocks of 0x%" PRIx32 " bytes (valid block 0..%" PRIu32 ")\n", device,
               info.size / info.erasesize, info.erasesize, info.size / info.erasesize - 1);
        goto out;
    }

    printf("Raw erase %s: block %" PRIu32 "..%" PRIu64 " (offset 0x%08" PRIx64 "..0x%08" PRIx64
           "), erasesize=0x%" PRIx32 "\n",
           device, block, (uint64_t)block + nums - 1, start, start + len - 1, info.erasesize);

    for (i = 0; i < nums; i++) {
        if (OEM_ERR_OK != oem_mtd_erase_block(fd, (uint32_t)(start + (uint64_t)i * info.erasesize), info.erasesize))
            goto out;
    }

    printf("%" PRIu32 " erase blocks erased in %s\n", nums, device);
    ret = OEM_ERR_OK;

out:
    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}

/*
 * oem_mtd_nor_raw_stress - Repeatedly erase, program and read back a range of
 *                          an MTD NOR partition to verify the data.
 *
 * @device : MTD char device path (e.g. "/dev/mtd6")
 * @data   : hex pattern string, e.g. "0xA5" / "0x1234"
 *           (at most OEM_RAW_PATTERN_MAX bytes)
 * @offset : starting byte offset inside the partition
 * @nums   : number of times the pattern is repeated (must be > 0)
 * @loops  : number of erase/write/verify iterations (must be > 0)
 *
 * Each loop:
 *   1. MEMERASE every erase block touched by [offset, offset + pattern_len * nums)
 *   2. read back the erased blocks and check they are all 0xFF
 *   3. program the pattern over the range
 *   4. read the range back and compare with the expected pattern
 *
 * NOR must be erased before it is programmed (programming only clears bits),
 * so the erase is required in every loop.  mtdchar has no page cache, so the
 * read-back always comes from the flash and no sync is needed.
 *
 * WARNING: the whole erase blocks are erased, so data outside the range but
 * inside those blocks is destroyed.  Use a scratch area only.
 *
 * Stops at the first I/O error or data mismatch.
 *
 * Returns OEM_ERR_OK if all loops pass, OEM_ERR_FAIL otherwise.
 */
int oem_mtd_nor_raw_stress(const char *device, const char *data, uint32_t offset, uint32_t nums, uint32_t loops)
{
    struct mtd_info_user info;
    uint8_t pattern[OEM_RAW_PATTERN_MAX];
    uint8_t chunk[OEM_RAW_CHUNK_SZ];
    uint8_t erased_buf[OEM_RAW_CHUNK_SZ]; /* expected content after erase: all 0xFF */
    uint8_t verify_buf[OEM_RAW_CHUNK_SZ];
    size_t pat_len = 0;
    uint64_t total_len = 0;
    uint64_t erase_start;
    uint64_t erase_end;
    uint64_t pos;
    uint64_t done;
    int fd;
    int ret = OEM_ERR_FAIL;

    if (0 == loops) {
        printf("Error: loops must be greater than 0\n");
        return OEM_ERR_FAIL;
    }

    if (OEM_ERR_OK != oem_raw_prepare_pattern(data, nums, pattern, &pat_len, &total_len))
        return OEM_ERR_FAIL;

    fd = oem_mtd_open_range(device, O_RDWR, MTD_NORFLASH, offset, total_len, &info);
    if (fd < 0)
        return OEM_ERR_FAIL;

    /* Erase blocks covering [offset, offset + total_len) */
    erase_start = (uint64_t)offset - ((uint64_t)offset % info.erasesize);
    erase_end = (uint64_t)offset + total_len;
    erase_end = (erase_end + info.erasesize - 1) / info.erasesize * info.erasesize;

    if (OEM_ERR_OK != oem_mtd_check_range(device, &info, erase_start, erase_end - erase_start))
        goto out;

    printf("Raw stress %s: pattern=%s (%zu bytes) x %" PRIu32 " = %" PRIu64 " bytes, offset=0x%" PRIx32
           ", erase range=0x%08" PRIx64 "..0x%08" PRIx64 ", loops=%" PRIu32 "\n",
           device, data, pat_len, nums, total_len, offset, erase_start, erase_end - 1, loops);

    /* Expected data for the erase check; separate from @chunk, which is overwritten by the pattern */
    memset(erased_buf, 0xFF, sizeof(erased_buf));

    for (uint32_t loop = 0; loop < loops; loop++) {
        /* 1. Erase */
        for (pos = erase_start; pos < erase_end; pos += info.erasesize) {
            if (OEM_ERR_OK != oem_mtd_erase_block(fd, (uint32_t)pos, info.erasesize))
                goto out;
        }

        /* 2. Check the erased area reads back as 0xFF */
        for (pos = erase_start; pos < erase_end; pos += sizeof(chunk)) {
            size_t chunk_len = sizeof(chunk);

            if ((uint64_t)chunk_len > erase_end - pos)
                chunk_len = (size_t)(erase_end - pos);

            if (OEM_ERR_OK != oem_mtd_verify_range(fd, erased_buf, chunk_len, pos, verify_buf)) {
                printf("Error: loop %" PRIu32 " erase check failed\n", loop + 1);
                goto out;
            }
        }

        /* 3. Program the pattern */
        for (done = 0; done < total_len;) {
            size_t chunk_len = sizeof(chunk);

            if ((uint64_t)chunk_len > total_len - done)
                chunk_len = (size_t)(total_len - done);

            oem_fill_pattern(chunk, chunk_len, pattern, pat_len, done);

            if (OEM_ERR_OK != oem_pwrite_all(fd, chunk, chunk_len, (uint64_t)offset + done))
                goto out;

            done += chunk_len;
        }

        /* 4. Read back and compare */
        for (done = 0; done < total_len;) {
            size_t chunk_len = sizeof(chunk);

            if ((uint64_t)chunk_len > total_len - done)
                chunk_len = (size_t)(total_len - done);

            oem_fill_pattern(chunk, chunk_len, pattern, pat_len, done);

            if (OEM_ERR_OK != oem_mtd_verify_range(fd, chunk, chunk_len, (uint64_t)offset + done, verify_buf)) {
                printf("Error: loop %" PRIu32 " verify failed\n", loop + 1);
                goto out;
            }

            done += chunk_len;
        }

        printf("Loop %" PRIu32 "/%" PRIu32 ": erased, %" PRIu64 " bytes written and verified\n", loop + 1, loops,
               total_len);
    }

    ret = OEM_ERR_OK;

out:
    if (OEM_ERR_OK != oem_dev_close(fd, device))
        ret = OEM_ERR_FAIL;
    return ret;
}
