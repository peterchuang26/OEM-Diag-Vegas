#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <parser/cparser.h>
#include <diag_util.h>
#include <common.h>
#include <drv/generalCtrl_gpio.h>

volatile sig_atomic_t stop = 0;

static void sigint_handler(int sig) { stop = 1; }

/*
 * oem-dgasp test
 */
cparser_result_t cparser_cmd_oem_dgasp_test(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint32_t value;
    drv_generalCtrlGpio_pinConf_t genCtrl_gpio;
    int power_loss_det_cnt = 0;

    stop = 0;
    signal(SIGINT, sigint_handler);

    /* GPIO[30] initial */
    genCtrl_gpio.default_value = 1;
    genCtrl_gpio.direction = GPIO_DIR_IN;
    genCtrl_gpio.int_gpio.function = GPIO_CTRLFUNC_NORMAL;
    genCtrl_gpio.int_gpio.interruptEnable = GPIO_INT_DISABLE;
    genCtrl_gpio.ext_gpio.direction = GPIO_DIR_IN;
    genCtrl_gpio.ext_gpio.debounce = 0;
    genCtrl_gpio.ext_gpio.inverter = 0;
    drv_generalCtrlGPIO_pin_init(OEM_CPU_UNIT, GEN_GPIO_DEV_ID0_INTERNAL, 30, &genCtrl_gpio);

    printf("Dying Gasp Test perfered, please turn off the power within 10 sec\n");

    for (int i = 0; i < 10 * 1000; i++) {
        if (i % 1000 == 0 && power_loss_det_cnt == 0) {
            printf("Waiting for power off... %d sec\n", (i / 1000) + 1);
        }

        /* Read GPIO[30] to detect the power loss from Dying Gasp IC */
        drv_generalCtrlGPIO_dataBit_get(OEM_CPU_UNIT, GEN_GPIO_DEV_ID0_INTERNAL, 30, &value);
        if (value == 0) {
            printf("Power off detected, time %d ms\n", power_loss_det_cnt++);
        }

        if (stop == 1) {
            printf("Dying Gasp Test stopped by user\n");
            ret = OEM_ERR_FAIL;
            break;
        }
        usleep(1000);
    }

    if (stop != 1) {
        printf("Dying Gasp Test timeout, user did not turn off the power\n");
    }

    OEM_RESULT_PRINT(ret);
    return ret;
}