/*
 * Copyright (C) 2026
 * OEM Factory CLI - LED command handler
 *
 * Purpose : Unified LED control for factory hardware testing.
 *           Provides set/get CLI commands for all LED targets:
 *             sys  - System status LED  (R/G/B, via RTL8231 GPIO)
 *             poe  - PoE status LED     (G/Y,   via RTL8231 GPIO)
 *             wan  - WAN port LEDs      (G/Y,   via RTL8231 GPIO, RTL8382B only)
 *             sfp  - SFP port LEDs      (G/Y,   via RTL8231 GPIO, RTL9310 only)
 *             port - MAC port LEDs      (G/Y,   via MAC port SW ctrl)
 *             all  - All of the above
 *
 * CLI tree (set/get aligned with vendor led.cli style):
 *   oem-led set all  ( on | off )
 *   oem-led set sys  ( on | off ) [ ( R | G | B ) ]
 *   oem-led set poe  ( on | off ) [ ( G | Y ) ]
 *   oem-led set wan  ( 24 | 25 | all ) ( on | off ) [ ( G | Y ) ]   [RTL8382B]
 *   oem-led set sfp  ( 0  | 1  | all ) ( on | off ) [ ( G | Y ) ]   [RTL9310]
 *   oem-led set port ( <PORT_LIST:ports> | all ) ( on | off ) [ ( G | Y ) ]
 *   oem-led set auto ( <PORT_LIST:ports> | all )
 *   oem-led get sys  state
 *   oem-led get poe  state
 *   oem-led get wan  ( 24 | 25 | all ) state                         [RTL8382B]
 *   oem-led get sfp  ( 0  | 1  | all ) state                         [RTL9310]
 *   oem-led get port ( <PORT_LIST:ports> | all ) state
 */

/* -------------------------------------------------------------------------
 * System headers
 * ------------------------------------------------------------------------- */
#include <common/sdk_autoconf.h> /* Auto-generated: chip model #defines   */
#include <stdio.h>
#include <string.h>

/* -------------------------------------------------------------------------
 * SDK / driver headers
 * ------------------------------------------------------------------------- */
#include <common/rt_type.h>
#include <common/rt_error.h>
#include <common/debug/rt_log.h>
#include <osal/print.h>
#include <ioal/mem32.h>
#include <hal/common/halctrl.h>
#include <hwp/hw_profile.h>
#include <drv/generalCtrl_gpio.h>
#include <rtk/led.h>
#include <rtk/port.h>
#include <rtk/switch.h>

/* -------------------------------------------------------------------------
 * Parser / diag headers
 * ------------------------------------------------------------------------- */
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <diag_util.h>

/* -------------------------------------------------------------------------
 * OEM module headers
 * ------------------------------------------------------------------------- */
#include <common.h>
#include <oem_cmd_rtl8231.h>
#include <oem_cmd_led.h>

/* MAC port LED entity indices */
#define OEM_LED_ENTITY_GREEN  0
#define OEM_LED_ENTITY_YELLOW 1
#define OEM_LED_ENTITY_MAX    2

/* =========================================================================
 * LED framework - internal type definitions
 *
 * Public types (oem_led_state_t, oem_led_color_t, oem_led_target_type_t)
 * are defined in oem_cmd_led.h and shared with other modules.
 * ========================================================================= */

/* LED object descriptor - one entry per physical LED */
typedef struct {
    const char *name;                  /* Logical name, e.g., "SYS_RED"         */
    oem_led_target_type_t type;        /* Target type, e.g., OEM_LED_TYPE_SYS   */
    oem_led_color_t color;             /* LED color                              */
    uint32 unit;                       /* Hardware unit (MAC or CPU)             */
    drv_generalCtrlGpio_devId_t devId; /* GPIO expander device ID                */
    oem_rtl8231_pin_cfg_t
        pincfg; /* GPIO pin config: pin, direction, default_val (logical OFF/ON), active_high (polarity) */
} oem_led_obj_t;

/* Driver layer - forward declarations */
static int32 _oem_led_driver_mac_port_set(uint32 unit, rtk_port_t port, oem_led_color_t color, oem_led_state_t state);
static int32 _oem_led_driver_mac_port_get(uint32 unit, rtk_port_t port, oem_led_color_t color, oem_led_state_t *pState);

/* =========================================================================
 * LED object table  (single source of truth for all physical LEDs)
 * ========================================================================= */
#if defined(CONFIG_SDK_RTL8382B)
static const oem_led_obj_t oem_led_list[] = {
    /* System LEDs (controlled by RTL8231) */
    {"SYS_RED",
     OEM_LED_TYPE_SYS,
     OEM_LED_COLOR_RED,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_0, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_HIGH}},
    {"SYS_GRN",
     OEM_LED_TYPE_SYS,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_1, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_HIGH}},
    {"SYS_BLUE",
     OEM_LED_TYPE_SYS,
     OEM_LED_COLOR_BLUE,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_2, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_HIGH}},
    /* PoE LEDs (controlled by RTL8231) */
    {"POE_YLW",
     OEM_LED_TYPE_POE,
     OEM_LED_COLOR_YELLOW,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_3, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"POE_GRN",
     OEM_LED_TYPE_POE,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_4, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    /* WAN Port LEDs (controlled by RTL8231) */
    // MAC PORT ID 25
    {"WAN_25_GRN",
     OEM_LED_TYPE_WAN,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_25, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"WAN_25_YLW",
     OEM_LED_TYPE_WAN,
     OEM_LED_COLOR_YELLOW,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_26, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    // MAC PORT ID 24
    {"WAN_24_GRN",
     OEM_LED_TYPE_WAN,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_27, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"WAN_24_YLW",
     OEM_LED_TYPE_WAN,
     OEM_LED_COLOR_YELLOW,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_28, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
};
#endif
#if defined(CONFIG_SDK_RTL9310)
static const oem_led_obj_t oem_led_list[] = {
    /* System LEDs (controlled by RTL8231) */
    {"SYS_RED",
     OEM_LED_TYPE_SYS,
     OEM_LED_COLOR_RED,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_0, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_HIGH}},
    {"SYS_GRN",
     OEM_LED_TYPE_SYS,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_1, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_HIGH}},
    {"SYS_BLUE",
     OEM_LED_TYPE_SYS,
     OEM_LED_COLOR_BLUE,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_2, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_HIGH}},
    /* PoE LEDs (controlled by RTL8231) */
    {"POE_GRN",
     OEM_LED_TYPE_POE,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_3, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"POE_YLW",
     OEM_LED_TYPE_POE,
     OEM_LED_COLOR_YELLOW,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_4, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    /* SFP Port LEDs (controlled by RTL8231) */
    {"SFP0_GRN",
     OEM_LED_TYPE_SFP,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_5, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"SFP0_YLW",
     OEM_LED_TYPE_SFP,
     OEM_LED_COLOR_YELLOW,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_6, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"SFP1_GRN",
     OEM_LED_TYPE_SFP,
     OEM_LED_COLOR_GREEN,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_7, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
    {"SFP1_YLW",
     OEM_LED_TYPE_SFP,
     OEM_LED_COLOR_YELLOW,
     OEM_MAC_UNIT,
     GEN_GPIO_DEV_ID1,
     {OEM_RTL8231_GPIO_8, GPIO_DIR_OUT, OEM_LED_INIT_OFF, OEM_LED_ACTIVE_LOW}},
};
#endif
#define OEM_LED_LIST_SIZE (sizeof(oem_led_list) / sizeof(oem_led_obj_t))

/* Map logical LED state (ON/OFF) to physical GPIO level by active polarity. */
static uint32 _oem_led_state_to_gpio_level(const oem_led_obj_t *led, oem_led_state_t state)
{
    if (NULL == led)
        return 0;

    switch (led->pincfg.active_high) {
    case OEM_LED_ACTIVE_HIGH:
        return (state == LED_ON) ? 1 : 0; /* ON→GPIO=1, OFF→GPIO=0 */
    case OEM_LED_ACTIVE_LOW:
        return (state == LED_ON) ? 0 : 1; /* ON→GPIO=0, OFF→GPIO=1 */
    default:
        return 0;
    }
}

/* Map physical GPIO level back to logical LED state by active polarity. */
static oem_led_state_t _oem_led_gpio_level_to_state(const oem_led_obj_t *led, uint32 gpio_level)
{
    if (NULL == led)
        return LED_OFF;

    switch (led->pincfg.active_high) {
    case OEM_LED_ACTIVE_HIGH:
        return (gpio_level == 1) ? LED_ON : LED_OFF; /* GPIO=1→ON, GPIO=0→OFF */
    case OEM_LED_ACTIVE_LOW:
        return (gpio_level == 0) ? LED_ON : LED_OFF; /* GPIO=0→ON, GPIO=1→OFF */
    default:
        return LED_OFF;
    }
}

/* =========================================================================
 * Driver layer - implementations
 * ========================================================================= */
/*
 * oem_led_rtl8231_init - Build pin_cfgs from oem_led_list[] and call
 * oem_rtl8231_gpio_pin_init() (Steps 2+4).
 *
 * Called from oem_diag_init() between oem_rtl8231_dev_init() (Step 1)
 * and oem_rtl8231_dev_enable() (Step 3) to ensure all pins have a defined
 * output state before the RTL8231 device is enabled.
 */
int32 oem_led_rtl8231_init(uint32 unit, drv_generalCtrlGpio_devId_t devId)
{
    uint32 i;
    oem_rtl8231_pin_cfg_t pin_cfgs[OEM_LED_LIST_SIZE];

    for (i = 0; i < OEM_LED_LIST_SIZE; i++)
        pin_cfgs[i] = oem_led_list[i].pincfg;

    return oem_rtl8231_gpio_pin_init(unit, devId, pin_cfgs, OEM_LED_LIST_SIZE);
}

/*
 * _oem_led_driver_mac_port_entity_set - Helper to set a single port LED entity
 */
static int32 _oem_led_driver_mac_port_entity_set(uint32 unit, rtk_port_t port, uint32 entity, oem_led_state_t state)
{
    int32 ret;
    rtk_led_swCtrl_mode_t mode = (state == LED_ON) ? RTK_LED_SWCTRL_MODE_BLINKING_CONTINUE : RTK_LED_SWCTRL_MODE_OFF;
    rtk_port_media_t media = (port == 24 || port == 26) ? PORT_MEDIA_FIBER : PORT_MEDIA_COPPER;

    ret = rtk_led_portLedEntitySwCtrlEnable_set(unit, port, entity, ENABLED);
    if (OEM_ERR_OK != ret)
        return ret;

    ret = rtk_led_portLedEntitySwCtrlMode_set(unit, port, entity, media, mode);
    if (OEM_ERR_OK != ret)
        return ret;

    return rtk_led_swCtrl_start(unit);
}

/*
 * _oem_led_driver_mac_port_set - Set MAC Port LED state by color
 */
static int32 _oem_led_driver_mac_port_set(uint32 unit, rtk_port_t port, oem_led_color_t color, oem_led_state_t state)
{
    int32 ret = OEM_ERR_OK;

    if (color == OEM_LED_COLOR_GREEN || color == OEM_LED_COLOR_ALL) {
        ret = _oem_led_driver_mac_port_entity_set(unit, port, OEM_LED_ENTITY_GREEN, state);
    }
    if (color == OEM_LED_COLOR_YELLOW || color == OEM_LED_COLOR_ALL) {
        ret = _oem_led_driver_mac_port_entity_set(unit, port, OEM_LED_ENTITY_YELLOW, state);
    }
    return ret;
}

/*
 * _oem_led_driver_mac_port_get - Get MAC Port LED state by color
 */
static int32 _oem_led_driver_mac_port_get(uint32 unit, rtk_port_t port, oem_led_color_t color, oem_led_state_t *pState)
{
    int32 ret;
    uint32 entity;
    rtk_led_swCtrl_mode_t mode;
    rtk_port_media_t media = (port == 24 || port == 26) ? PORT_MEDIA_FIBER : PORT_MEDIA_COPPER;

    if (pState == NULL)
        return RT_ERR_NULL_POINTER;

    if (color == OEM_LED_COLOR_GREEN)
        entity = OEM_LED_ENTITY_GREEN;
    else if (color == OEM_LED_COLOR_YELLOW)
        entity = OEM_LED_ENTITY_YELLOW;
    else
        return RT_ERR_INPUT; /* Cannot get state for "ALL" */

    ret = rtk_led_portLedEntitySwCtrlMode_get(unit, port, entity, media, &mode);
    if (OEM_ERR_OK != ret) {
        *pState = LED_OFF;
        return ret;
    }

    *pState = (mode == RTK_LED_SWCTRL_MODE_OFF) ? LED_OFF : LED_ON;
    return OEM_ERR_OK;
}

/*
 * _oem_led_get_state_by_type - Get and display the state of LEDs by type
 */
static int32 _oem_led_get_state_by_type(oem_led_target_type_t type)
{
    int i;
    int32 ret = OEM_ERR_OK;
    int32 overall_ret = OEM_ERR_OK;
    uint32 data_value;

    for (i = 0; i < OEM_LED_LIST_SIZE; i++) {
        const oem_led_obj_t *led = &oem_led_list[i];
        if (led->type == type) {
            ret = drv_generalCtrlGPIO_dataBit_get(led->unit, led->devId, led->pincfg.pin, &data_value);
            if (ret != OEM_ERR_OK) {
                printf("  %-12s: Failed to get state\n", led->name);
                overall_ret = ret;
            } else {
                printf("  %-12s: %s\n", led->name,
                       (_oem_led_gpio_level_to_state(led, data_value) == LED_ON) ? "ON" : "OFF");
            }
        }
    }
    return overall_ret;
}

/*
 * _oem_led_get_state_ports - Get and display the state of Port LEDs by portmask
 */
static int32 _oem_led_get_state_ports(uint32 unit, rtk_portmask_t portmask)
{
    rtk_port_t port;
    int32 ret = OEM_ERR_OK;
    oem_led_state_t state_g, state_y;

    RTK_PORTMASK_SCAN(portmask, port)
    {
        ret = _oem_led_driver_mac_port_get(unit, port, OEM_LED_COLOR_GREEN, &state_g);
        if (ret != OEM_ERR_OK) {
            printf("  Port %-2d (G): Failed to get state\n", port);
        }

        ret = _oem_led_driver_mac_port_get(unit, port, OEM_LED_COLOR_YELLOW, &state_y);
        if (ret != OEM_ERR_OK) {
            printf("  Port %-2d (Y): Failed to get state\n", port);
        }

        printf("  Port %-2d: Green=%s, Yellow=%s\n", port, (state_g == LED_ON) ? "ON" : "OFF",
               (state_y == LED_ON) ? "ON" : "OFF");
    }
    return OEM_ERR_OK;
}

/* =========================================================================
 * Logic layer - high-level control functions
 * ========================================================================= */

/*
 * _oem_led_get_all_portmask - Get portmask of all ethernet ports on unit
 */
static int32 _oem_led_get_all_portmask(uint32 unit, rtk_portmask_t *pMask)
{
    int32 ret;
    rtk_switch_devInfo_t devInfo;

    osal_memset(&devInfo, 0, sizeof(rtk_switch_devInfo_t));
    if ((ret = rtk_switch_deviceInfo_get(unit, &devInfo)) != OEM_ERR_OK)
        return ret;
    *pMask = devInfo.ether.portmask;
    return OEM_ERR_OK;
}

/*
 * _oem_led_control_by_type - Control a group of LEDs by their type and color
 */
static int32 _oem_led_control_by_type(oem_led_target_type_t type, oem_led_color_t color, oem_led_state_t state)
{
    int i;
    int32 ret = OEM_ERR_OK;
    int32 overall_ret = OEM_ERR_OK;

    for (i = 0; i < OEM_LED_LIST_SIZE; i++) {
        const oem_led_obj_t *led = &oem_led_list[i];
        if (led->type == type) {
            if (color == OEM_LED_COLOR_ALL || color == led->color) {
                ret = drv_generalCtrlGPIO_dataBit_set(led->unit, led->devId, led->pincfg.pin,
                                                      _oem_led_state_to_gpio_level(led, state));
                if (ret != OEM_ERR_OK) {
                    printf("  Failed to set LED '%s'\n", led->name);
                    overall_ret = ret;
                }
            }
        }
    }
    return overall_ret;
}

/*
 * _oem_led_control_ports - Control a group of Port LEDs by portmask
 */
static int32 _oem_led_control_ports(uint32 unit, rtk_portmask_t portmask, oem_led_color_t color, oem_led_state_t state)
{
    rtk_port_t port;
    int32 ret = OEM_ERR_OK;

    RTK_PORTMASK_SCAN(portmask, port)
    {
        ret = _oem_led_driver_mac_port_set(unit, port, color, state);
        if (ret != OEM_ERR_OK) {
            printf("  Failed to set LED for port %d\n", port);
            /* Continue to set other ports */
        }
    }
    return ret;
}

/* Helper: control WAN LEDs filtered by name prefix "WAN_24" or "WAN_25" */
#if defined(CONFIG_SDK_RTL8382B)
static int32 _oem_led_control_by_wan_port(const char *prefix, oem_led_color_t color, oem_led_state_t state)
{
    int i;
    int32 ret = OEM_ERR_OK;
    int32 overall_ret = OEM_ERR_OK;
    size_t plen = strlen(prefix);

    for (i = 0; i < OEM_LED_LIST_SIZE; i++) {
        const oem_led_obj_t *led = &oem_led_list[i];
        if (led->type != OEM_LED_TYPE_WAN)
            continue;
        if (strncmp(led->name, prefix, plen) != 0)
            continue;
        if (color != OEM_LED_COLOR_ALL && color != led->color)
            continue;
        ret = drv_generalCtrlGPIO_dataBit_set(led->unit, led->devId, led->pincfg.pin,
                                              _oem_led_state_to_gpio_level(led, state));
        if (ret != OEM_ERR_OK)
            overall_ret = ret;
    }
    return overall_ret;
}

/* Helper: print WAN LED state filtered by name prefix */
static void _oem_led_get_state_by_wan_port(const char *prefix)
{
    int i;
    int32 ret;
    uint32 data_value;
    size_t plen = strlen(prefix);

    for (i = 0; i < OEM_LED_LIST_SIZE; i++) {
        const oem_led_obj_t *led = &oem_led_list[i];
        if (led->type != OEM_LED_TYPE_WAN)
            continue;
        if (strncmp(led->name, prefix, plen) != 0)
            continue;
        {
            ret = drv_generalCtrlGPIO_dataBit_get(led->unit, led->devId, led->pincfg.pin, &data_value);
            if (ret != OEM_ERR_OK)
                printf("  %-12s: Failed to get state\n", led->name);
            else
                printf("  %-12s: %s\n", led->name,
                       (_oem_led_gpio_level_to_state(led, data_value) == LED_ON) ? "ON" : "OFF");
        }
    }
}

/* Helper: resolve WAN port token (TOKEN position 3) to name prefix and call control */
static int32 _oem_led_wan_control(char port_second_char, oem_led_color_t color, oem_led_state_t state)
{
    if (port_second_char == '4') /* "24" */
        return _oem_led_control_by_wan_port("WAN_24", color, state);
    else if (port_second_char == '5') /* "25" */
        return _oem_led_control_by_wan_port("WAN_25", color, state);
    else { /* "all" */
        int32 ret = _oem_led_control_by_wan_port("WAN_24", color, state);
        if (ret == OEM_ERR_OK)
            ret = _oem_led_control_by_wan_port("WAN_25", color, state);
        return ret;
    }
}

/* Helper: resolve WAN port token to name prefix and print state */
static void _oem_led_wan_get_state(char port_second_char)
{
    if (port_second_char == '4') {
        _oem_led_get_state_by_wan_port("WAN_24");
    } else if (port_second_char == '5') {
        _oem_led_get_state_by_wan_port("WAN_25");
    } else {
        _oem_led_get_state_by_wan_port("WAN_24");
        _oem_led_get_state_by_wan_port("WAN_25");
    }
}
#endif /* CONFIG_SDK_RTL8382B */

#if defined(CONFIG_SDK_RTL9310)
/* Helper: control SFP LEDs filtered by name prefix "SFP0" or "SFP1" */
static int32 _oem_led_control_by_sfp_port(const char *prefix, oem_led_color_t color, oem_led_state_t state)
{
    int i;
    int32 ret = OEM_ERR_OK;
    int32 overall_ret = OEM_ERR_OK;
    size_t plen = strlen(prefix);

    for (i = 0; i < OEM_LED_LIST_SIZE; i++) {
        const oem_led_obj_t *led = &oem_led_list[i];
        if (led->type != OEM_LED_TYPE_SFP)
            continue;
        if (strncmp(led->name, prefix, plen) != 0)
            continue;
        if (color != OEM_LED_COLOR_ALL && color != led->color)
            continue;
        ret = drv_generalCtrlGPIO_dataBit_set(led->unit, led->devId, led->pincfg.pin,
                                              _oem_led_state_to_gpio_level(led, state));
        if (ret != OEM_ERR_OK)
            overall_ret = ret;
    }
    return overall_ret;
}

/* Helper: print SFP LED state filtered by name prefix */
static void _oem_led_get_state_by_sfp_port(const char *prefix)
{
    int i;
    int32 ret;
    uint32 data_value;
    size_t plen = strlen(prefix);

    for (i = 0; i < OEM_LED_LIST_SIZE; i++) {
        const oem_led_obj_t *led = &oem_led_list[i];
        if (led->type != OEM_LED_TYPE_SFP)
            continue;
        if (strncmp(led->name, prefix, plen) != 0)
            continue;
        {
            ret = drv_generalCtrlGPIO_dataBit_get(led->unit, led->devId, led->pincfg.pin, &data_value);
            if (ret != OEM_ERR_OK)
                printf("  %-12s: Failed to get state\n", led->name);
            else
                printf("  %-12s: %s\n", led->name,
                       (_oem_led_gpio_level_to_state(led, data_value) == LED_ON) ? "ON" : "OFF");
        }
    }
}

/* Helper: resolve SFP port token (TOKEN position 3: "0"/"1"/"all") */
static int32 _oem_led_sfp_control(char port_char, oem_led_color_t color, oem_led_state_t state)
{
    if (port_char == '0') /* "0" */
        return _oem_led_control_by_sfp_port("SFP0", color, state);
    else if (port_char == '1') /* "1" */
        return _oem_led_control_by_sfp_port("SFP1", color, state);
    else { /* "all" */
        int32 ret = _oem_led_control_by_sfp_port("SFP0", color, state);
        if (ret == OEM_ERR_OK)
            ret = _oem_led_control_by_sfp_port("SFP1", color, state);
        return ret;
    }
}

/* Helper: resolve SFP port token and print state */
static void _oem_led_sfp_get_state(char port_char)
{
    if (port_char == '0') {
        _oem_led_get_state_by_sfp_port("SFP0");
    } else if (port_char == '1') {
        _oem_led_get_state_by_sfp_port("SFP1");
    } else {
        _oem_led_get_state_by_sfp_port("SFP0");
        _oem_led_get_state_by_sfp_port("SFP1");
    }
}
#endif /* CONFIG_SDK_RTL9310 */

/* =========================================================================
 * CLI command handlers
 * ========================================================================= */

/*
 * oem-led set all on
 */
cparser_result_t cparser_cmd_oem_led_set_all_on(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t portmask;
    uint32_t unit = OEM_MAC_UNIT;

    if (NULL == context)
        goto end;

    if (_oem_led_get_all_portmask(unit, &portmask) == OEM_ERR_OK)
        _oem_led_control_ports(unit, portmask, OEM_LED_COLOR_ALL, LED_ON);

    _oem_led_control_by_type(OEM_LED_TYPE_SYS, OEM_LED_COLOR_ALL, LED_ON);
    _oem_led_control_by_type(OEM_LED_TYPE_POE, OEM_LED_COLOR_ALL, LED_ON);
#if defined(CONFIG_SDK_RTL8382B)
    _oem_led_control_by_type(OEM_LED_TYPE_WAN, OEM_LED_COLOR_ALL, LED_ON);
#endif
#if defined(CONFIG_SDK_RTL9310)
    _oem_led_control_by_type(OEM_LED_TYPE_SFP, OEM_LED_COLOR_ALL, LED_ON);
#endif
    printf("All LEDs: ON\n");
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set all off
 */
cparser_result_t cparser_cmd_oem_led_set_all_off(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t portmask;
    uint32_t unit = OEM_MAC_UNIT;

    if (NULL == context)
        goto end;

    if (_oem_led_get_all_portmask(unit, &portmask) == OEM_ERR_OK)
        _oem_led_control_ports(unit, portmask, OEM_LED_COLOR_ALL, LED_OFF);

    _oem_led_control_by_type(OEM_LED_TYPE_SYS, OEM_LED_COLOR_ALL, LED_OFF);
    _oem_led_control_by_type(OEM_LED_TYPE_POE, OEM_LED_COLOR_ALL, LED_OFF);
#if defined(CONFIG_SDK_RTL8382B)
    _oem_led_control_by_type(OEM_LED_TYPE_WAN, OEM_LED_COLOR_ALL, LED_OFF);
#endif
#if defined(CONFIG_SDK_RTL9310)
    _oem_led_control_by_type(OEM_LED_TYPE_SFP, OEM_LED_COLOR_ALL, LED_OFF);
#endif
    printf("All LEDs: OFF\n");
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sys on
 */
cparser_result_t cparser_cmd_oem_led_set_sys_on(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    _oem_led_control_by_type(OEM_LED_TYPE_SYS, OEM_LED_COLOR_ALL, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sys on ( R | G | B )
 */
cparser_result_t cparser_cmd_oem_led_set_sys_on_R_G_B(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('R' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_RED;
    else if ('G' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('B' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_BLUE;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_control_by_type(OEM_LED_TYPE_SYS, color, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sys off
 */
cparser_result_t cparser_cmd_oem_led_set_sys_off(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    _oem_led_control_by_type(OEM_LED_TYPE_SYS, OEM_LED_COLOR_ALL, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sys off ( R | G | B )
 */
cparser_result_t cparser_cmd_oem_led_set_sys_off_R_G_B(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('R' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_RED;
    else if ('G' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('B' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_BLUE;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_control_by_type(OEM_LED_TYPE_SYS, color, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led get sys state
 */
cparser_result_t cparser_cmd_oem_led_get_sys_state(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    printf("System LED states:\n");
    _oem_led_get_state_by_type(OEM_LED_TYPE_SYS);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set poe on
 */
cparser_result_t cparser_cmd_oem_led_set_poe_on(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    _oem_led_control_by_type(OEM_LED_TYPE_POE, OEM_LED_COLOR_ALL, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set poe on ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_poe_on_G_Y(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_control_by_type(OEM_LED_TYPE_POE, color, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set poe off
 */
cparser_result_t cparser_cmd_oem_led_set_poe_off(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    _oem_led_control_by_type(OEM_LED_TYPE_POE, OEM_LED_COLOR_ALL, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set poe off ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_poe_off_G_Y(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(4, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_control_by_type(OEM_LED_TYPE_POE, color, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led get poe state
 */
cparser_result_t cparser_cmd_oem_led_get_poe_state(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;
    printf("PoE LED states:\n");
    _oem_led_get_state_by_type(OEM_LED_TYPE_POE);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set wan ( 24 | 25 | all ) on
 */
#if defined(CONFIG_SDK_RTL8382B)
cparser_result_t cparser_cmd_oem_led_set_wan_24_25_all_on(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;
    _oem_led_wan_control(TOKEN_CHAR(3, 1), OEM_LED_COLOR_ALL, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set wan ( 24 | 25 | all ) on ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_wan_24_25_all_on_G_Y(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_wan_control(TOKEN_CHAR(3, 1), color, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set wan ( 24 | 25 | all ) off
 */
cparser_result_t cparser_cmd_oem_led_set_wan_24_25_all_off(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;

    if (NULL == context)
        goto end;
    _oem_led_wan_control(TOKEN_CHAR(3, 1), OEM_LED_COLOR_ALL, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set wan ( 24 | 25 | all ) off ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_wan_24_25_all_off_G_Y(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_wan_control(TOKEN_CHAR(3, 1), color, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led get wan ( 24 | 25 | all ) state
 */
cparser_result_t cparser_cmd_oem_led_get_wan_24_25_all_state(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    printf("WAN LED states:\n");
    _oem_led_wan_get_state(TOKEN_CHAR(3, 1));
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
#endif /* CONFIG_SDK_RTL8382B */

#if defined(CONFIG_SDK_RTL9310)
/*
 * oem-led set sfp ( 0 | 1 | all ) on
 */
cparser_result_t cparser_cmd_oem_led_set_sfp_0_1_all_on(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    _oem_led_sfp_control(TOKEN_CHAR(3, 0), OEM_LED_COLOR_ALL, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sfp ( 0 | 1 | all ) on ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_sfp_0_1_all_on_G_Y(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_sfp_control(TOKEN_CHAR(3, 0), color, LED_ON);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sfp ( 0 | 1 | all ) off
 */
cparser_result_t cparser_cmd_oem_led_set_sfp_0_1_all_off(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    _oem_led_sfp_control(TOKEN_CHAR(3, 0), OEM_LED_COLOR_ALL, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set sfp ( 0 | 1 | all ) off ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_sfp_0_1_all_off_G_Y(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    _oem_led_sfp_control(TOKEN_CHAR(3, 0), color, LED_OFF);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led get sfp ( 0 | 1 | all ) state
 */
cparser_result_t cparser_cmd_oem_led_get_sfp_0_1_all_state(cparser_context_t *context)
{
    int32 ret = OEM_ERR_FAIL;
    if (NULL == context)
        goto end;
    printf("SFP LED states:\n");
    _oem_led_sfp_get_state(TOKEN_CHAR(3, 0));
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
#endif /* CONFIG_SDK_RTL9310 */

/*
 * oem-led set port ( <PORT_LIST:ports> | all ) on
 */
cparser_result_t cparser_cmd_oem_led_set_port_ports_all_on(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t mask;

    if (NULL == context)
        goto end;

    osal_memset(&mask, 0, sizeof(mask));
    if ('a' == TOKEN_CHAR(3, 0)) {
        if (OEM_ERR_OK != (ret = _oem_led_get_all_portmask(unit, &mask))) {
            printf("Error: get port info failed (0x%X)\n", ret);
            goto end;
        }
    } else {
        if (NULL == ports_ptr || NULL == *ports_ptr)
            goto end;
        if (OEM_ERR_OK != (ret = diag_util_str2LPortMask(*ports_ptr, &mask))) {
            printf("Error: invalid port list\n");
            goto end;
        }
    }

    if (OEM_ERR_OK != (ret = _oem_led_control_ports(unit, mask, OEM_LED_COLOR_ALL, LED_ON))) {
        printf("Error: port LED on failed (0x%X)\n", ret);
        goto end;
    }

    printf("Port LED: ON (G+Y)\n");
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set port ( <PORT_LIST:ports> | all ) on ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_port_ports_all_on_G_Y(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t mask;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    osal_memset(&mask, 0, sizeof(mask));
    if ('a' == TOKEN_CHAR(3, 0)) {
        if (OEM_ERR_OK != (ret = _oem_led_get_all_portmask(unit, &mask))) {
            printf("Error: get port info failed (0x%X)\n", ret);
            goto end;
        }
    } else {
        if (NULL == ports_ptr || NULL == *ports_ptr)
            goto end;
        if (OEM_ERR_OK != (ret = diag_util_str2LPortMask(*ports_ptr, &mask))) {
            printf("Error: invalid port list\n");
            goto end;
        }
    }

    if (OEM_ERR_OK != (ret = _oem_led_control_ports(unit, mask, color, LED_ON))) {
        printf("Error: port LED on failed (0x%X)\n", ret);
        goto end;
    }

    printf("Port LED: %c ON\n", TOKEN_CHAR(5, 0));
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set port ( <PORT_LIST:ports> | all ) off
 */
cparser_result_t cparser_cmd_oem_led_set_port_ports_all_off(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t mask;

    if (NULL == context)
        goto end;

    osal_memset(&mask, 0, sizeof(mask));
    if ('a' == TOKEN_CHAR(3, 0)) {
        if (OEM_ERR_OK != (ret = _oem_led_get_all_portmask(unit, &mask))) {
            printf("Error: get port info failed (0x%X)\n", ret);
            goto end;
        }
    } else {
        if (NULL == ports_ptr || NULL == *ports_ptr)
            goto end;
        if (OEM_ERR_OK != (ret = diag_util_str2LPortMask(*ports_ptr, &mask))) {
            printf("Error: invalid port list\n");
            goto end;
        }
    }

    if (OEM_ERR_OK != (ret = _oem_led_control_ports(unit, mask, OEM_LED_COLOR_ALL, LED_OFF))) {
        printf("Error: port LED off failed (0x%X)\n", ret);
        goto end;
    }

    printf("Port LED: OFF\n");
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set port ( <PORT_LIST:ports> | all ) off ( G | Y )
 */
cparser_result_t cparser_cmd_oem_led_set_port_ports_all_off_G_Y(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t mask;
    oem_led_color_t color;

    if (NULL == context)
        goto end;

    if ('G' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_GREEN;
    else if ('Y' == TOKEN_CHAR(5, 0))
        color = OEM_LED_COLOR_YELLOW;
    else {
        printf("Error: unknown color\n");
        goto end;
    }

    osal_memset(&mask, 0, sizeof(mask));
    if ('a' == TOKEN_CHAR(3, 0)) {
        if (OEM_ERR_OK != (ret = _oem_led_get_all_portmask(unit, &mask))) {
            printf("Error: get port info failed (0x%X)\n", ret);
            goto end;
        }
    } else {
        if (NULL == ports_ptr || NULL == *ports_ptr)
            goto end;
        if (OEM_ERR_OK != (ret = diag_util_str2LPortMask(*ports_ptr, &mask))) {
            printf("Error: invalid port list\n");
            goto end;
        }
    }

    if (OEM_ERR_OK != (ret = _oem_led_control_ports(unit, mask, color, LED_OFF))) {
        printf("Error: port LED off failed (0x%X)\n", ret);
        goto end;
    }

    printf("Port LED: %c OFF\n", TOKEN_CHAR(5, 0));
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led get port ( <PORT_LIST:ports> | all ) state
 */
cparser_result_t cparser_cmd_oem_led_get_port_ports_all_state(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = OEM_ERR_FAIL;
    rtk_portmask_t mask;

    if (NULL == context)
        goto end;

    osal_memset(&mask, 0, sizeof(mask));
    if ('a' == TOKEN_CHAR(3, 0)) {
        if (OEM_ERR_OK != (ret = _oem_led_get_all_portmask(unit, &mask))) {
            printf("Error: get port info failed (0x%X)\n", ret);
            goto end;
        }
    } else {
        if (NULL == ports_ptr || NULL == *ports_ptr)
            goto end;
        if (OEM_ERR_OK != (ret = diag_util_str2LPortMask(*ports_ptr, &mask))) {
            printf("Error: invalid port list\n");
            goto end;
        }
    }

    _oem_led_get_state_ports(unit, mask);
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-led set port ( <PORT_LIST:ports> | all ) auto
 */
cparser_result_t cparser_cmd_oem_led_set_port_ports_all_auto(cparser_context_t *context, char **ports_ptr)
{
    uint32 unit = OEM_MAC_UNIT;
    int32 ret = OEM_ERR_FAIL;
    rtk_port_t port;
    rtk_portmask_t mask;

    if (NULL == context)
        goto end;

    osal_memset(&mask, 0, sizeof(mask));

    if ('a' == TOKEN_CHAR(3, 0)) {
        if (OEM_ERR_OK != (ret = _oem_led_get_all_portmask(unit, &mask))) {
            printf("Error: get port info failed (0x%X)\n", ret);
            goto end;
        }
    } else {
        if (NULL == ports_ptr || NULL == *ports_ptr)
            goto end;
        if (OEM_ERR_OK != (ret = diag_util_str2LPortMask(*ports_ptr, &mask))) {
            printf("Error: invalid port list\n");
            goto end;
        }
    }

    RTK_PORTMASK_SCAN(mask, port)
    {
        if (OEM_ERR_OK != rtk_led_portLedEntitySwCtrlEnable_set(unit, port, 0, DISABLED))
            goto end;

        if (OEM_ERR_OK != rtk_led_portLedEntitySwCtrlEnable_set(unit, port, 1, DISABLED))
            goto end;
    }
    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
