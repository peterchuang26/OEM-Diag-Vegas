#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <parser/cparser.h>
#include <diag_util.h>
#include <common.h>

/*
 * oem-fan set state ( disable | enable )
 */
cparser_result_t
cparser_cmd_oem_fan_set_state_disable_enable(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    rtk_enable_t enable;

    if ('e' == TOKEN_CHAR(3, 0)) {
        enable = ENABLED;
    } else {
        enable = DISABLED;
    }

    if (get_board_type() == BOARD_TYPE_24P) {
        /* Config GPIO[3:2] pins to MDC/MDIO */
        reg_write_field(UNIT_ID_8382, MAC_8382_INTF_SEL_CTRL_REG, MAC_8382_INTF_SEL_CTRL__GPIO2_FUNC_SEL, 0x1); // GPIO2 as MDC
        reg_write_field(UNIT_ID_8382, MAC_8382_INTF_SEL_CTRL_REG, MAC_8382_INTF_SEL_CTRL__GPIO3_FUNC_SEL, 0x1); // GPIO3 as MDIO

        /* Enable direct access mode with MDX4 */
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_GLB_CTRL_REG, MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_EN, 0x1);
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_GLB_CTRL_REG, MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_ACC_MOD, 0x1);

        /* Config direction to output for IO-Exp GPIO 14 pin 21 */
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_DIR_CTRL_1_REG, BIT(14), 0x1);

        /* Enable or disable IO-Exp GPIO 14 pin 21 */
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_DATA_CTRL_1_REG, BIT(14), enable? 0x0 : 0x1); //Fan is low active
    } else {
        /* Config GPIO[2:1] pins to MDC/MDIO */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_GLB_CTRL_REG, MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_EN, 0x1); // GPIO[2:1] as GPIO_MDC/GPIO_MDIO

        /* Enable direct access mode with MDX4 */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_GLB_CTRL_REG, MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_EN, 0x1);
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_GLB_CTRL_REG, MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_ACC_MOD, 0x1);

        /* Config direction to output for IO-Exp GPIO 14 pin 21 */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_DIR_CTRL_1_REG, BIT(14), 0x1);

        /* Enable or disable IO-Exp GPIO 14 pin 21 */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_DATA_CTRL_1_REG, BIT(14), enable? 0x0 : 0x1); //Fan is low active
    }

    printf("Set fan %s successfully\n", enable? "enabled" : "disabled");

    ret = OEM_ERR_OK;

    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-fan set pwm <UINT:duty>
 */
cparser_result_t
cparser_cmd_oem_fan_set_pwm_duty(cparser_context_t *context, uint32_t *duty_ptr)
{
    int ret = OEM_ERR_FAIL;

    if (*duty_ptr > 100) {
        printf("Invalid duty value. It should be between 0 and 100.\n");
        goto end;
    }

    /* Swtich the pinmux to PWM3 */
    reg_write_field(OEM_CPU_UNIT, CPU_8285_IO_CTRL_1_REG, CPU_8285_IO_CTRL_1__GPIO20_FUNC_SEL, 0x2);

    /* Enable PWM3 output */
    reg_write_field(OEM_CPU_UNIT, CPU_8285_PWM3_CTRL_REG, CPU_8285_PWM3_CTRL__PWM3_OE, 0x1);

    /* Setup PWM duty ratio */
    reg_write_field(OEM_CPU_UNIT, CPU_8285_PWM3_CTRL_REG, CPU_8285_PWM3_CTRL__PWM3_DUTY_RATIO, *duty_ptr);

    ret = OEM_ERR_OK;

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/*
 * oem-fan get state
 */
cparser_result_t
cparser_cmd_oem_fan_get_state(cparser_context_t *context)
{
    int ret = OEM_ERR_FAIL;
    uint32_t val;

    if (get_board_type() == BOARD_TYPE_24P) {
        /* Config GPIO[3:2] pins to MDC/MDIO */
        reg_write_field(UNIT_ID_8382, MAC_8382_INTF_SEL_CTRL_REG, MAC_8382_INTF_SEL_CTRL__GPIO2_FUNC_SEL, 0x1); // GPIO2 as MDC
        reg_write_field(UNIT_ID_8382, MAC_8382_INTF_SEL_CTRL_REG, MAC_8382_INTF_SEL_CTRL__GPIO3_FUNC_SEL, 0x1); // GPIO3 as MDIO

        /* Enable direct access mode with MDX4 */
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_GLB_CTRL_REG, MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_EN, 0x1);
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_GLB_CTRL_REG, MAC_8382_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_ACC_MOD, 0x1);

        /* Config direction to output for IO-Exp GPIO 14 pin 21 */
        reg_write_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_DIR_CTRL_1_REG, BIT(14), 0x1);

        /* Read IO-Exp GPIO 14 pin 21 */
        reg_read_field(UNIT_ID_8382, MAC_8382_EXT_GPIO_DATA_CTRL_1_REG, BIT(14), &val);

    } else {
        /* Config GPIO[2:1] pins to MDC/MDIO */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_GLB_CTRL_REG, MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_EN, 0x1); // GPIO[2:1] as GPIO_MDC/GPIO_MDIO

        /* Enable direct access mode with MDX4 */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_GLB_CTRL_REG, MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_EN, 0x1);
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_GLB_CTRL_REG, MAC_9313_EXT_GPIO_GLB_CTRL__EXT_GPIO_MDX4_ACC_MOD, 0x1);

        /* Config direction to output for IO-Exp GPIO 14 pin 21 */
        reg_write_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_DIR_CTRL_1_REG, BIT(14), 0x1);

        /* IO-Exp GPIO 14 pin 21 */
        reg_read_field(UNIT_ID_9313, MAC_9313_EXT_GPIO_DATA_CTRL_1_REG, BIT(14), &val);
    }

    printf("Fan is %s\n", (val == 0x0) ? "enabled" : "disabled");

    ret = OEM_ERR_OK;

    OEM_RESULT_PRINT(ret);
    return ret;
}
