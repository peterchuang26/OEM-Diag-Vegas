/*
 * Copyright (C) 2026
 * OEM Factory CLI - RTL8231 External GPIO Helpers
 *
 * Purpose : Thin wrappers around the SDK drv_generalCtrlGPIO_* layer for
 *           initialising an RTL8231 GPIO expander connected via MDC/MDIO.
 *
 * Intended call order from oem_diag_init():
 *   1. oem_rtl8231_dev_init()       – register device on bus
 *   2. oem_rtl8231_gpio_pin_init()  – init all pins (OUT or IN)
 *   3. oem_rtl8231_dev_enable()     – enable device
 */
#include <common/rt_type.h>
#include <common/rt_error.h>
#include <osal/lib.h>
#include <drv/generalCtrl_gpio.h>
#include <oem_cmd_led.h>
#include <oem_cmd_rtl8231.h>
#include <common.h>

/* Convert logical LED state to the physical GPIO level required by the pin's
 * active polarity. Active-high LEDs use the logical value directly; active-low
 * LEDs invert it so that LED_ON drives LOW and LED_OFF drives HIGH. */
uint32 _oem_rtl8231_logical_to_gpio_level(const oem_rtl8231_pin_cfg_t *pin_cfg, uint32 logical_value)
{
    switch (pin_cfg->active_high) {
    case OEM_LED_ACTIVE_HIGH:
        return logical_value ? 1 : 0; /* ON→GPIO=1, OFF→GPIO=0 */
    case OEM_LED_ACTIVE_LOW:
        return logical_value ? 0 : 1; /* ON→GPIO=0, OFF→GPIO=1 */
    default:
        return 0;
    }
}

/*
 * oem_rtl8231_dev_init - Step 1: register RTL8231 device on MDC/MDIO bus.
 *
 * @unit  : hardware unit id
 * @devId : generalCtrlGPIO device id (0 = GEN_GPIO_DEV_ID0, 1 = GEN_GPIO_DEV_ID1, …)
 * @bus   : MDC/MDIO bus number (0 = GPIO_MDC_A, 1 = GPIO_MDC_B)
 * @addr  : PHY address of the RTL8231 on the bus
 *
 * Equivalent to CLI: gpio set dev id<devId> access mdc bus <bus> address <addr>
 */
int oem_rtl8231_dev_init(uint32 unit, uint32 devId, uint32 bus, uint32 addr)
{
    drv_generalCtrlGpio_devConf_t conf;

    osal_memset(&conf, 0, sizeof(conf));
    conf.direction = GPIO_DIR_OUT;
    conf.ext_gpio.access_mode = EXT_GPIO_ACCESS_MODE_MDC;
    conf.ext_gpio.bus = bus;
    conf.ext_gpio.address = addr;

    if (drv_generalCtrlGPIO_dev_init(unit, (drv_generalCtrlGpio_devId_t)devId, &conf) != RT_ERR_OK)
        return OEM_ERR_FAIL;

    return OEM_ERR_OK;
}

/*
 * oem_rtl8231_gpio_pin_init - Steps 2+4: for each entry in pins[]:
 *   a) drv_generalCtrlGPIO_pin_init()      – register pin, set default value and direction
 *   b) drv_generalCtrlGPIO_direction_set() – explicitly force direction
 *
 * @unit  : hardware unit id
 * @devId : generalCtrlGPIO device id
 * @pins  : array of pin configurations (pin, direction, default_val)
 * @count : number of entries in pins[]
 *
 * Returns RT_ERR_OK on success, the first non-OK error code otherwise.
 */
int oem_rtl8231_gpio_pin_init(uint32 unit, uint32 devId, const oem_rtl8231_pin_cfg_t *pins, uint32 count)
{
    drv_generalCtrlGpio_pinConf_t pin_conf;
    drv_generalCtrlGpio_devId_t dev = (drv_generalCtrlGpio_devId_t)devId;
    uint32 i;
    int ret = OEM_ERR_FAIL;

    for (i = 0; i < count; i++) {
        osal_memset(&pin_conf, 0, sizeof(pin_conf));
        pin_conf.default_value = _oem_rtl8231_logical_to_gpio_level(&pins[i], pins[i].default_val);
        pin_conf.direction = pins[i].direction;
        pin_conf.int_gpio.function = GPIO_CTRLFUNC_NORMAL;
        pin_conf.int_gpio.interruptEnable = GPIO_INT_DISABLE;
        pin_conf.ext_gpio.direction = pins[i].direction;

        /* Step 2: pin_init – configure pin, direction and default value */
        ret = drv_generalCtrlGPIO_pin_init(unit, dev, pins[i].pin, &pin_conf);
        if (ret != RT_ERR_OK)
            return OEM_ERR_FAIL;

        /* Step 4: explicitly set direction */
        ret = drv_generalCtrlGPIO_direction_set(unit, dev, pins[i].pin, pins[i].direction);
        if (ret != RT_ERR_OK)
            return OEM_ERR_FAIL;
    }

    return OEM_ERR_OK;
}

/*
 * oem_rtl8231_dev_enable - Step 3: enable the RTL8231 device.
 *
 * Must be called AFTER oem_rtl8231_gpio_pin_init() to ensure all pins
 * are in a defined state before the device starts driving the MDC/MDIO bus.
 *
 * @unit  : hardware unit id
 * @devId : generalCtrlGPIO device id
 */
int oem_rtl8231_dev_enable(uint32 unit, uint32 devId)
{
    if (drv_generalCtrlGPIO_devEnable_set(unit, (drv_generalCtrlGpio_devId_t)devId, ENABLED) != RT_ERR_OK)
        return OEM_ERR_FAIL;

    return OEM_ERR_OK;
}
