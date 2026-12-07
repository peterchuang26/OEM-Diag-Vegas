#pragma once

#include <common/rt_type.h>
#include <drv/generalCtrl_gpio.h>

#define OEM_RTL8231_GPIO_PIN_NUM_MAX 37
#define OEM_RTL8231_PIN_REG(_sv_pin, _r31_0, _r63_32, _r73_64)                                                         \
    (_sv_pin <= 31) ? (_r31_0) : ((_sv_pin <= 63) ? (_r63_32) : (_r73_64))
#define OEM_RTL8231_PIN_OFFSET(_sv_pin) (_sv_pin % 32)
#define OEM_RTL8231_PIN_MASK(_sv_pin)   (0x1 << (_sv_pin % 32))

/* RTL8231 GPIO pin configuration */
typedef enum {
    OEM_RTL8231_GPIO_0 = 0,
    OEM_RTL8231_GPIO_1,
    OEM_RTL8231_GPIO_2,
    OEM_RTL8231_GPIO_3,
    OEM_RTL8231_GPIO_4,
    OEM_RTL8231_GPIO_5,
    OEM_RTL8231_GPIO_6,
    OEM_RTL8231_GPIO_7,
    OEM_RTL8231_GPIO_8,
    OEM_RTL8231_GPIO_9,
    OEM_RTL8231_GPIO_10,
    OEM_RTL8231_GPIO_11,
    OEM_RTL8231_GPIO_12,
    OEM_RTL8231_GPIO_13,
    OEM_RTL8231_GPIO_14,
    OEM_RTL8231_GPIO_15,
    OEM_RTL8231_GPIO_16,
    OEM_RTL8231_GPIO_17,
    OEM_RTL8231_GPIO_18,
    OEM_RTL8231_GPIO_19,
    OEM_RTL8231_GPIO_20,
    OEM_RTL8231_GPIO_21,
    OEM_RTL8231_GPIO_22,
    OEM_RTL8231_GPIO_23,
    OEM_RTL8231_GPIO_24,
    OEM_RTL8231_GPIO_25,
    OEM_RTL8231_GPIO_26,
    OEM_RTL8231_GPIO_27,
    OEM_RTL8231_GPIO_28,
    OEM_RTL8231_GPIO_29,
    OEM_RTL8231_GPIO_30,
    OEM_RTL8231_GPIO_31,
    OEM_RTL8231_GPIO_32,
    OEM_RTL8231_GPIO_33,
    OEM_RTL8231_GPIO_34,
    OEM_RTL8231_GPIO_35,
    OEM_RTL8231_GPIO_36,
    OEM_RTL8231_GPIO_MAX,
} oem_rtl8231_gpio_t;

/* =========================================================================
 * RTL8231 External GPIO initialisation helpers
 *
 * These functions wrap the SDK drv_generalCtrlGPIO_* layer and are intended
 * to be called in this order from oem_diag_init():
 *
 *   1. oem_rtl8231_dev_init()             – register device on MDC/MDIO bus
 *   2. oem_rtl8231_gpio_pin_init() – init each pin (OUT or IN) + default value
 *   3. oem_rtl8231_dev_enable()           – enable device (after pins are safe)
 *
 * devId: 0 = GEN_GPIO_DEV_ID0, 1 = GEN_GPIO_DEV_ID1, …
 * ========================================================================= */

/*
 * oem_rtl8231_pin_cfg_t - per-pin configuration passed to
 * oem_rtl8231_gpio_pin_init().
 *
 * - direction  : GPIO_DIR_OUT or GPIO_DIR_IN
 * - default_val: logical initial LED state (0=OFF, 1=ON); ignored for DIR_IN.
 *                oem_rtl8231_gpio_pin_init() converts this to the physical GPIO
 *                level using active_high before writing to hardware.
 * - active_high: polarity (OEM_LED_ACTIVE_HIGH=1 or OEM_LED_ACTIVE_LOW=0);
 *                ignored for DIR_IN.
 */
typedef struct {
    uint32 pin;
    drv_gpio_direction_t direction; /* GPIO_DIR_OUT or GPIO_DIR_IN */
    uint32 default_val; /* logical initial state (0=OFF, 1=ON); converted to physical GPIO level by active_high */
    uint32 active_high; /* polarity: OEM_LED_ACTIVE_HIGH(1) or OEM_LED_ACTIVE_LOW(0); ignored for DIR_IN */
} oem_rtl8231_pin_cfg_t;

/*
 * _oem_rtl8231_logical_to_gpio_level - Convert logical LED state to physical GPIO level.
 * Active-high LEDs use the logical value directly; active-low LEDs invert it so
 * that LED_ON drives LOW and LED_OFF drives HIGH.
 */
uint32 _oem_rtl8231_logical_to_gpio_level(const oem_rtl8231_pin_cfg_t *pin_cfg, uint32 logical_value);

/*
 * oem_rtl8231_dev_init - Step 1: register RTL8231 device on MDC/MDIO bus.
 * Equivalent to CLI: gpio set dev id<devId> access mdc bus <bus> address <addr>
 */
int oem_rtl8231_dev_init(uint32 unit, uint32 devId, uint32 bus, uint32 addr);

/*
 * oem_rtl8231_gpio_pin_init - Steps 2+4: for each pin in the array,
 * call pin_init (sets default value / direction) then direction_set().
 * Supports both GPIO_DIR_OUT and GPIO_DIR_IN.
 */
int oem_rtl8231_gpio_pin_init(uint32 unit, uint32 devId, const oem_rtl8231_pin_cfg_t *pins, uint32 count);

/*
 * oem_rtl8231_dev_enable - Step 3: enable the RTL8231 device.
 * Must be called AFTER oem_rtl8231_gpio_pin_init().
 */
int oem_rtl8231_dev_enable(uint32 unit, uint32 devId);
