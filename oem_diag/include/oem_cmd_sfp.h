#pragma once

#include <common/rt_type.h>
#include <drv/generalCtrl_gpio.h>

/* =========================================================================
 * SFP GPIO hardware initialisation
 *
 * oem_sfp_rtl8231_init() is implemented in oem_cmd_sfp.c.
 * It configures all SFP-related GPIO pins via oem_rtl8231_gpio_pin_init():
 *   - SFP0_TXDIS (pin 0): GPIO_DIR_OUT - host controls TX disable
 *   - SFP0_EXIST (pin 1): GPIO_DIR_IN  - module presence detect
 *   - SFP0_RXLOS (pin 2): GPIO_DIR_IN  - receiver loss-of-signal
 *   - SFP1_TXDIS (pin 3): GPIO_DIR_OUT - host controls TX disable
 *   - SFP1_EXIST (pin 4): GPIO_DIR_IN  - module presence detect
 *   - SFP1_RXLOS (pin 5): GPIO_DIR_IN  - receiver loss-of-signal
 *
 * Must be called between oem_rtl8231_dev_init() and oem_rtl8231_dev_enable().
 * ========================================================================= */
int32 oem_sfp_rtl8231_init(uint32 unit, drv_generalCtrlGpio_devId_t devId);
