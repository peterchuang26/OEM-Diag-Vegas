#pragma once

/* POE host command */
#define POE_CMD_GLOBAL_ENABLE_SET   0x00
#define POE_CMD_PORT_ENABLE_SET     0x01
#define POE_CMD_GLOBAL_RESET_SET    0x02
#define POE_CMD_GLOBAL_STATUS_GET   0x40
#define POE_CMD_PORT_STATUS_GET     0x42
#define POE_CMD_PORT_MEASURE_GET    0x44

int oem_poe_rtl8231_init(uint32_t unit, drv_generalCtrlGpio_devId_t devId);
int oem_poe_init(void);