#pragma once

#include <common/rt_type.h>
#include <drv/generalCtrl_gpio.h>

/* =========================================================================
 * LED type definitions (shared across modules)
 * ========================================================================= */



/* LED on/off state */
typedef enum {
    LED_OFF = 0,
    LED_ON  = 1
} oem_led_state_t;

/* LED color */
typedef enum {
    OEM_LED_COLOR_RED = 0,
    OEM_LED_COLOR_GREEN,
    OEM_LED_COLOR_BLUE,
    OEM_LED_COLOR_YELLOW,
    OEM_LED_COLOR_MAX,
    OEM_LED_COLOR_ALL = OEM_LED_COLOR_MAX,
} oem_led_color_t;

/* LED target type */
typedef enum {
    OEM_LED_TYPE_SYS,
    OEM_LED_TYPE_POE,
    OEM_LED_TYPE_WAN,
    OEM_LED_TYPE_SFP,
    OEM_LED_TYPE_PORT,
} oem_led_target_type_t;

/* LED logical initial state */
typedef enum {
    OEM_LED_INIT_OFF = 0,  /* LED starts OFF (physical GPIO level determined by active_high) */
    OEM_LED_INIT_ON  = 1   /* LED starts ON  (physical GPIO level determined by active_high) */
} oem_led_init_state_t;

/* LED GPIO polarity: defines the physical GPIO level that turns the LED ON */
typedef enum {
    OEM_LED_ACTIVE_LOW  = 0,  /* LED ON → GPIO=0, LED OFF → GPIO=1 */
    OEM_LED_ACTIVE_HIGH = 1   /* LED ON → GPIO=1, LED OFF → GPIO=0 */
} oem_led_active_t;

/* =========================================================================
 * LED hardware initialisation
 *
 * oem_led_rtl8231_init() is implemented in oem_cmd_led.c.
 * It builds pin_cfgs from the internal oem_led_list[] (single source of truth)
 * and delegates to oem_rtl8231_gpio_pin_init().
 *
 * Must be called between oem_rtl8231_dev_init() and oem_rtl8231_dev_enable().
 * ========================================================================= */
int32 oem_led_rtl8231_init(uint32 unit, drv_generalCtrlGpio_devId_t devId);