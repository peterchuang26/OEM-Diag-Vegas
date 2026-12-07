#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <parser/cparser.h>
#include <diag_util.h>
#include <common.h>
#include <oem_cmd_rtl8231.h>
#include <oem_cmd_psu.h>

static const oem_rtl8231_pin_cfg_t psu_pin_cfg_list[] = {
    { OEM_RTL8231_GPIO_24, GPIO_DIR_IN,  0,  0}, // PWRGD_P12V_INPUT
};

#define PSU_PIN_CFG_LIST_SIZE (sizeof(psu_pin_cfg_list)/sizeof(oem_rtl8231_pin_cfg_t))

int oem_psu_rtl8231_init(uint32_t unit, drv_generalCtrlGpio_devId_t devId)
{
    return oem_rtl8231_gpio_pin_init(unit, devId, psu_pin_cfg_list, PSU_PIN_CFG_LIST_SIZE);
}

int oem_psu_get_power_good_status(uint32_t unit, drv_generalCtrlGpio_devId_t devId, uint32_t *status)
{
    int ret = OEM_ERR_FAIL;
    uint32_t val;

    ret = drv_generalCtrlGPIO_dataBit_get(unit, devId, OEM_RTL8231_GPIO_24, &val);
    if (ret != OEM_ERR_OK) {
        printf("Failed to get PSU power good status\n");
        goto end;
    }

    *status = val;

    ret = OEM_ERR_OK;
end:
    return ret;
}

cparser_result_t cparser_cmd_oem_psu_get_powergood(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint32_t status;

    ret = oem_psu_get_power_good_status(OEM_MAC_UNIT, GEN_GPIO_DEV_ID1, &status);
    if (ret != OEM_ERR_OK) {
        printf("Failed to get PSU power good status\n");
        goto end;
    }

    printf("PSU Power Good Status: %s\n", status ? "GOOD" : "NOT GOOD");

    ret = OEM_ERR_OK;
end:
    OEM_RESULT_PRINT(ret);
    return ret;
}