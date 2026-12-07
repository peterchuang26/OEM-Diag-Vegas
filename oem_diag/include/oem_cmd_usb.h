#pragma once

#define USB_MOUNT_POINT   "/mnt/usb"
#define USB_STRESS_SOURCE "/tmp/usb_stress_source.bin"
#define USB_STRESS_TARGET USB_MOUNT_POINT "/usb_stress_target.bin"

int oem_usb_mount(void);
int oem_usb_umount(void);
int oem_usb_file_copy(char *src_path, char *dst_path);
int oem_usb_copy(char *src_path, char *dst_path);