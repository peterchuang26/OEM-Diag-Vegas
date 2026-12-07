/*
 * Copyright (C) 2026
 * OEM Factory CLI - Register command handler
 *
 * Purpose : Read and write OEM-specific hardware registers (MAC and CPU) for factory configuration.
 * CLI tree:
 *  oem-reg get mac <STRING:address>
 *  oem-reg set mac <STRING:address> <STRING:value>
 *  oem-reg get cpu <STRING:address>
 *  oem-reg set cpu <STRING:address> <STRING:value>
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
#include <ioal/ioal_init.h>
#include <ioal/mem32.h>
#include <hal/chipdef/allreg.h>
#include <rtk/unm/unm_diag.h>
#include <dal/rtrpc/rtrpc_diag.h>

/* -------------------------------------------------------------------------
 * Parser / diag headers
 * ------------------------------------------------------------------------- */
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <diag_util.h> //TOKEN_NUM USED

/* -------------------------------------------------------------------------
 * OEM module headers
 * ------------------------------------------------------------------------- */
#include <common.h>

/* =========================================================================
 * MAC GET REG command
 * ========================================================================= */
// #if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)

/* negative array index represents 'show all' */
#define DIAG_RTK_REG_ARRAY_IDX(array_idx) ((array_idx >= 0) ? array_idx : RTK_DIAG_REG_IDX_NO_FILTER)

/* REG ARRAY 1-dimension indexed by index2 */
#define DIAG_IS_REG_ARRAY_1D_IDX2(info) (((info.harray - info.larray) > 0) && ((info.hport - info.lport) == 0))
/* REG ARRAY 1-dimension indexed by index1 */
#define DIAG_IS_REG_ARRAY_1D_IDX1(info) (((info.harray - info.larray) == 0) && ((info.hport - info.lport) > 0))
/* REG ARRAY 2-dimension */
#define DIAG_IS_REG_ARRAY_2D(info) (((info.harray - info.larray) > 0) && ((info.hport - info.lport) > 0))
/* Check if a REG ARRAY */
#define DIAG_IS_REG_ARRAY(info) (((info.harray - info.larray) > 0) || ((info.hport - info.lport) > 0))

#define DIAG_RTK_REG_FIELD_IDX(pReg, field_idx) pReg->pFields[field_idx].name

#define DIAG_RTK_REG_FIELD_NAME(pReg, field_idx) pReg->pFields[field_idx].field_name
#define DIAG_IS_REG_ARRAY(info)                  (((info.harray - info.larray) > 0) || ((info.hport - info.lport) > 0))
#define DIAG_RTK_REG_FIELD_IDX(pReg, field_idx)  pReg->pFields[field_idx].name

#define DIAG_RTK_REG_FIELD_NAME(pReg, field_idx) pReg->pFields[field_idx].field_name

typedef enum reg_target_e {
    CPU = 0,
    MAC = 1
} reg_target_t;

int32 _oem_register_name_parse(char *reg_str, rtk_diag_regArrFilter_t *usr_input)
{
    char *token;
    int32 array_idx;
    int32 reg_array_idx[2];

    if ((NULL == reg_str) || (NULL == usr_input)) {
        return OEM_ERR_FAIL;
    }

    if ((token = strtok(reg_str, ".")) == NULL) {
        return OEM_ERR_FAIL;
    }
    strncpy(usr_input->name, token, (sizeof(usr_input->name) - 1));
    usr_input->name[sizeof(usr_input->name) - 1] = '\0';

    // Parse the REG ARRAY index
    for (array_idx = 0; array_idx < RTK_DIAG_REG_ARRAY_IDX_MAX; array_idx++) {
        token = strtok(NULL, ".");
        if (token) {
            if (1 != sscanf(token, "%d", &reg_array_idx[array_idx])) {
                return OEM_ERR_FAIL;
            }
        } else {
            reg_array_idx[array_idx] = -1;
        }
    }
    usr_input->filter_1 = reg_array_idx[0];
    usr_input->filter_2 = reg_array_idx[1];

    /* Register name to upper case */
    diag_util_str2upper(usr_input->name);
    return OEM_ERR_OK;
}

#define DIAG_PRINT_REG_NAME(info, idx1, idx2)                                                                          \
    diag_util_printf("%s", info.name);                                                                                 \
    if (DIAG_IS_REG_ARRAY_1D_IDX1(info)) {                                                                             \
        diag_util_printf(".%d", idx1);                                                                                 \
    } else if (DIAG_IS_REG_ARRAY_1D_IDX2(info)) {                                                                      \
        diag_util_printf(".%d", idx2);                                                                                 \
    } else if (DIAG_IS_REG_ARRAY_2D(info)) {                                                                           \
        diag_util_printf(".%d.%d", idx1, idx2);                                                                        \
    } else {                                                                                                           \
        diag_util_printf("[0x%x]", info.offset);                                                                       \
    }

#define DIAG_PRINT_REG_VAL(i, reg_words, value)                                                                        \
    diag_util_printf("0x");                                                                                            \
    for (i = 0; i < reg_words; i++) {                                                                                  \
        if (i != 0) {                                                                                                  \
            diag_util_printf("-");                                                                                     \
        }                                                                                                              \
        diag_util_printf("%08x", value[i]);                                                                            \
    }

#define DIAG_PRINT_FIELD_NAME(info) diag_util_printf("%s", info.field_name);

#define DIAG_PRINT_FIELD_VAL(info, value)                                                                              \
    if (info.len == 1) {                                                                                               \
        diag_util_printf("%d", value);                                                                                 \
    } else {                                                                                                           \
        diag_util_printf("0x%x", value);                                                                               \
    }

/* Input: reg, usr_input
 * Output: idx1_start,idx1_end, idx2_start,idx2_end
 * Determine the array dim1 and dim2 start and end
 */
int32 _oem_reg_array_dim_loop(rtk_diag_regInfo_t *pReg_info, rtk_diag_regArrFilter_t *usr_input, int32 *idx1_start,
                              int32 *idx1_end, int32 *idx2_start, int32 *idx2_end)
{
    rtk_diag_regInfo_t reg_info;

    if ((NULL == pReg_info) || (NULL == idx1_start) || (NULL == idx1_end) || (NULL == idx2_start) ||
        (NULL == idx2_end) || (NULL == usr_input)) {
        return OEM_ERR_FAIL;
    }

    reg_info = *pReg_info;
    if (DIAG_IS_REG_ARRAY_1D_IDX1(reg_info)) {
        if (usr_input->filter_1 >= 0) { // filter array index
            *idx1_start = *idx1_end = usr_input->filter_1;
        } else { // no filter
            *idx1_start = reg_info.lport;
            *idx1_end = reg_info.hport;
        }
        *idx2_start = *idx2_end = REG_ARRAY_INDEX_NONE;
    } else if (DIAG_IS_REG_ARRAY_1D_IDX2(reg_info)) { // Notice: 1 dimension but use REG idx2, use filter_1
        if (usr_input->filter_1 >= 0) {               // filter array index
            *idx2_start = *idx2_end = usr_input->filter_1;
        } else { // No filter
            *idx2_start = reg_info.larray;
            *idx2_end = reg_info.harray;
        }
        *idx1_start = *idx1_end = REG_ARRAY_INDEX_NONE;
    } else if (DIAG_IS_REG_ARRAY_2D(reg_info)) {
        if (usr_input->filter_1 >= 0) { // filter array index
            *idx1_start = *idx1_end = usr_input->filter_1;
        } else { // No filter
            *idx1_start = reg_info.lport;
            *idx1_end = reg_info.hport;
        }
        if (usr_input->filter_2 >= 0) { // filter array index
            *idx2_start = *idx2_end = usr_input->filter_2;
        } else { // No filter
            *idx2_start = reg_info.larray;
            *idx2_end = reg_info.harray;
        }
    } else {
        // Should not enter here
        return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}

/* =========================================================================
 * MAC GET REG command
 * ========================================================================= */
#if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)
int32 _cparser_register_get_by_name(uint32 unit, char **address_ptr, reg_target_t target)
{
    uint32 rvalue[RTK_DIAG_REG_WORD_NUM_MAX], fvalue;
    int32 ret = OEM_ERR_OK, i, j, k, field_idx;
    int32 idx1_start, idx1_end, idx2_start, idx2_end;

    rtk_diag_regArrFilter_t usr_input;
    rtk_diag_regInfo_t reg_info;
    rtk_diag_regFieldInfo_t *pField_info = NULL;

    /* If address does NOT begin with "0x",
     * get REG by string
     */
    _oem_register_name_parse(*address_ptr, &usr_input);

    /* Get REG information - name, offset, array start/end etc...*/
    if (target == CPU) {
        ret = rtksw_diag_regInfoByStr_get(unit, usr_input.name, (rtksw_diag_regInfo_t *)&reg_info);
    } else {
        ret = rtk_diag_regInfoByStr_get(unit, usr_input.name, &reg_info);
    }

    if (ret != OEM_ERR_OK) {
        printf("Register not found\n");
        return OEM_ERR_FAIL;
    }

    /* Check REG word number */
    if (reg_info.reg_words > RTK_DIAG_REG_WORD_NUM_MAX) {
        printf("Register word number exceeds buffer length.\n");
        return OEM_ERR_FAIL;
    }

    /* Get Field information - name, lsp etc...*/
    pField_info = malloc(reg_info.field_num * sizeof(rtk_diag_regFieldInfo_t));
    if (NULL == pField_info) {
        printf("Memory allocation failed for field info\n");
        return OEM_ERR_FAIL;
    }
    for (field_idx = 0; field_idx < reg_info.field_num; field_idx++) {
        if (target == CPU) {
            ret = rtksw_diag_regFieldInfo_get(unit, reg_info.index, field_idx,
                                              (rtksw_diag_regFieldInfo_t *)&pField_info[field_idx]);
        } else {
            ret = rtk_diag_regFieldInfo_get(unit, reg_info.index, field_idx, &pField_info[field_idx]);
        }

        if (ret != OEM_ERR_OK) {
            // Should not enter here
            printf("Get Field info failed!\n");
            free(pField_info);
            return OEM_ERR_FAIL;
        }
    }

    /* Call RTK API to get value of REG or REG ARRAY and print */
    if (DIAG_IS_REG_ARRAY(reg_info)) {
        ret = _oem_reg_array_dim_loop(&reg_info, &usr_input, &idx1_start, &idx1_end, &idx2_start, &idx2_end);
        if (ret != OEM_ERR_OK) {
            goto exit;
        }
        for (i = idx1_start; i <= idx1_end; i++) {
            for (j = idx2_start; j <= idx2_end; j++) {
                if (target == CPU) {
                    ret = rtksw_diag_regArray_get(unit, reg_info.index, i, j, rvalue);
                } else {
                    ret = rtk_diag_regArray_get(unit, reg_info.index, i, j, rvalue);
                }
                if (ret != OEM_ERR_OK) {
                    goto exit;
                }

                DIAG_PRINT_REG_NAME(reg_info, i, j);
                printf("=");
                DIAG_PRINT_REG_VAL(k, reg_info.reg_words, rvalue);

                printf("   <");
                for (field_idx = 0; field_idx < reg_info.field_num; field_idx++) {
                    // coverity[callee_ptr_arith]
                    if (target == CPU) {
                        ret = rtksw_diag_regArrayField_read(unit, reg_info.index, i, j, pField_info[field_idx].index,
                                                            &fvalue, rvalue);
                    } else {
                        ret = rtk_diag_regArrayField_read(unit, reg_info.index, i, j, pField_info[field_idx].index,
                                                          &fvalue, rvalue);
                    }
                    if (ret != OEM_ERR_OK) {
                        goto exit;
                    }

                    if (field_idx > 0) {
                        printf(",");
                    }
                    DIAG_PRINT_FIELD_NAME(pField_info[field_idx]);
                    printf("=");
                    DIAG_PRINT_FIELD_VAL(pField_info[field_idx], fvalue);
                }
                diag_util_printf(">\n");
            }
        }
    } else { // NOT REG ARRAY
        if (target == CPU) {
            ret = rtksw_diag_reg_get(unit, reg_info.index, rvalue);
        } else {
            ret = rtk_diag_reg_get(unit, reg_info.index, rvalue);
        }
        if (ret != OEM_ERR_OK) {
            goto exit;
        }

        DIAG_PRINT_REG_NAME(reg_info, 0, 0);
        diag_util_printf("=");
        DIAG_PRINT_REG_VAL(k, reg_info.reg_words, rvalue);

        diag_util_printf("   <");
        for (field_idx = 0; field_idx < reg_info.field_num; field_idx++) {

            if (target == CPU) {
                ret = rtksw_diag_regField_read(unit, reg_info.index, pField_info[field_idx].index, &fvalue, rvalue);
            } else {
                ret = rtk_diag_regField_read(unit, reg_info.index, pField_info[field_idx].index, &fvalue, rvalue);
            }

            if (ret != OEM_ERR_OK) {
                goto exit;
            }

            if (field_idx > 0) {
                printf(",");
            }
            DIAG_PRINT_FIELD_NAME(pField_info[field_idx]);
            printf("=");
            DIAG_PRINT_FIELD_VAL(pField_info[field_idx], fvalue);
        }
        printf(">\n");
    }

exit:
    free(pField_info);
    if (ret != OEM_ERR_OK) {
        OEM_RESULT_PRINT(ret);
        return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}
#endif

/*
 * oem-reg get mac <STRING:address>
 * Case: Register get with single address
 *  e.g. oem-reg get mac 0x94E4
 */

cparser_result_t cparser_cmd_oem_reg_get_mac_address(cparser_context_t *context, char **address_ptr)
{
    uint32 unit = OEM_MAC_UNIT; /* Hardware unit */
    uint32 reg = 0, value;
    int32 ret = OEM_ERR_FAIL;

    /*Pre-checks and initialization*/
    DIAG_UTIL_PARAM_CHK();
    DIAG_UTIL_OUTPUT_INIT();

    /* If address begins with "0x",
     * get REG by address
     */
    if ((1 == sscanf(*address_ptr, "0x%x", &reg)) || (1 == sscanf(*address_ptr, "%u", &reg))) {
        /* Check if the register address is a multiple of 4*/
        if (0 != (reg % 4)) {
            printf("\n\rWarning! The address must be a multiple of 4.\n\r\n\r");
            goto end;
        }

        ret = ioal_mem32_reg_read(unit, reg, &value);
        if (ret != OEM_ERR_OK) {
            goto end;
        }
        printf("Register 0x%x : 0x%08x\n", reg, value);
        ret = OEM_ERR_OK;
    } else {
#if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)
        ret = _cparser_register_get_by_name(unit, address_ptr, MAC);
#else
        printf("Not support; Please enable CONFIG_SDK_DUMP_REG_WITH_NAME\n");
#endif
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}

/* =========================================================================
 * MAC SET REG command
 * ========================================================================= */

#if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)
int32 _cparser_register_set_by_name(uint32 unit, char **address_ptr, char **value_ptr, reg_target_t target)
{
    uint32 value[RTK_DIAG_REG_WORD_NUM_MAX], cnt;
    int32 ret = RT_ERR_FAILED, i, j;
    int32 idx1_start, idx1_end, idx2_start, idx2_end;
    rtk_diag_regArrFilter_t usr_input;
    rtk_diag_regInfo_t reg_info;
    /*
     * Get REG by string
     */
    _oem_register_name_parse(*address_ptr, &usr_input);

    /* Get REG information - name, offset, array start/end etc...*/
    if (target == CPU) {
        ret = rtksw_diag_regInfoByStr_get(unit, usr_input.name, (rtksw_diag_regInfo_t *)&reg_info);
    } else {
        ret = rtk_diag_regInfoByStr_get(unit, usr_input.name, &reg_info);
    }

    if (ret != OEM_ERR_OK) {
        printf("Register not found\n");
        return OEM_ERR_FAIL;
    }

    /* Convert the data string to uint32 array */
    cnt = reg_info.reg_words;
    if ((ret = diag_util_convert_mword_string_2_int32_array(*value_ptr, "-", value, &cnt)) != OEM_ERR_OK) {
        printf("Input format error!\n");
        return ret;
    }

    if (cnt != (reg_info.reg_words)) {
        printf("Value length is too short!\n");
        goto exit;
    }

    /* Get value of REG or REG ARRAY and print */
    if (DIAG_IS_REG_ARRAY(reg_info)) {
        ret = _oem_reg_array_dim_loop(&reg_info, &usr_input, &idx1_start, &idx1_end, &idx2_start, &idx2_end);
        if (ret != OEM_ERR_OK) {
            goto exit;
        }
        for (i = idx1_start; i <= idx1_end; i++) {
            for (j = idx2_start; j <= idx2_end; j++) {
                if (target == CPU) {
                    ret = rtksw_diag_regArray_set(unit, reg_info.index, i, j, value);
                } else {
                    ret = rtk_diag_regArray_set(unit, reg_info.index, i, j, value);
                }
                if (ret != OEM_ERR_OK) {
                    goto exit;
                }
            }
        }
    } else { // NOT REG ARRAY
        if (target == CPU) {
            ret = rtksw_diag_reg_set(unit, reg_info.index, value);
        } else {
            ret = rtk_diag_reg_set(unit, reg_info.index, value);
        }
    }

exit:
    if (ret != OEM_ERR_OK) {
        DIAG_ERR_PRINT(ret);
        return OEM_ERR_FAIL;
    }
    return OEM_ERR_OK;
}
#endif

/*
 * oem-reg set mac <STRING:address> <STRING:value>
 * Use it after switching to the MAC chip.
 * Case 1: Register set value in single address.
 *  e.g. oem-reg set mac 0x94E4 0x1
 */

cparser_result_t cparser_cmd_oem_reg_set_mac_address_value(cparser_context_t *context, char **address_ptr,
                                                           char **value_ptr)
{
    uint32 unit = OEM_MAC_UNIT, reg = 0, value = 0;
    int32 ret = OEM_ERR_FAIL;

    DIAG_UTIL_PARAM_CHK();
    DIAG_UTIL_OUTPUT_INIT();

    /* If address begins with "0x",
     * get REG by address
     */

    if (1 == sscanf(*address_ptr, "0x%x", &reg) || 1 == sscanf(*address_ptr, "%u", &reg)) {
        /* Check if the register address is a multiple of 4*/
        if (0 != (reg % 4)) {
            printf("\n\rWarning! The address must be a multiple of 4.\n\r\n\r");
            goto end;
        }

        if ((1 != sscanf(*value_ptr, "0x%x", &value)) && (1 != sscanf(*value_ptr, "%u", &value))) {
            printf("\n\rValue format error!!\n\r\n\r");
            goto end;
        }

        ret = ioal_mem32_reg_write(unit, reg, value);
        if (ret != OEM_ERR_OK) {
            goto end;
        }
        ret = OEM_ERR_OK;
    } else {
#if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)
        ret = _cparser_register_set_by_name(unit, address_ptr, value_ptr, MAC);
#else
        printf("Not support; Please enable CONFIG_SDK_DUMP_REG_WITH_NAME\n");
#endif
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
} /* end of cparser_cmd_oem_reg_set_mac_address_value */

/* =========================================================================
 * CPU GET REG command
 * ========================================================================= */

/*
 * oem-reg get cpu <STRING:address> { <UINT:words> }
 * Case: Register get with single address
 *  e.g. oem-reg get cpu 0x94E4
 */

cparser_result_t cparser_cmd_oem_reg_get_cpu_address(cparser_context_t *context, char **address_ptr)
{
    uint32 unit = OEM_CPU_UNIT; /* Hardware unit */
    uint32 reg = 0, value;
    int32 ret = OEM_ERR_FAIL;

    /*Pre-checks and initialization*/
    DIAG_UTIL_PARAM_CHK();
    DIAG_UTIL_OUTPUT_INIT();

    /* If address begins with "0x",
     * get REG by address
     */
    if ((1 == sscanf(*address_ptr, "0x%x", &reg)) || (1 == sscanf(*address_ptr, "%u", &reg))) {
        /* Check if the register address is a multiple of 4*/
        if (0 != (reg % 4)) {
            printf("\n\rWarning! The address must be a multiple of 4.\n\r\n\r");
            goto end;
        }

        ret = ioal_mem32_reg_read(unit, reg, &value);
        if (ret != OEM_ERR_OK) {
            goto end;
        }
        printf("Register 0x%x : 0x%08x\n", reg, value);
        ret = OEM_ERR_OK;
    } else {
#if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)
        ret = _cparser_register_get_by_name(unit, address_ptr, CPU);
#else
        printf("Not support; Please enable CONFIG_SDK_DUMP_REG_WITH_NAME\n");
#endif
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
} /* end of cparser_cmd_oem_reg_get_cpu_address */

/* =========================================================================
 * CPU SET REG command
 * ========================================================================= */

/*
 * oem-reg set cpu <STRING:address> <STRING:value>
 * Case: Register set value in single address.
 *  e.g. oem-reg set cpu 0x94E4 0x1
 */

cparser_result_t cparser_cmd_oem_reg_set_cpu_address_value(cparser_context_t *context, char **address_ptr,
                                                           char **value_ptr)
{
    uint32 unit = OEM_CPU_UNIT, reg = 0, value = 0;
    int32 ret = OEM_ERR_FAIL;

    DIAG_UTIL_PARAM_CHK();
    DIAG_UTIL_OUTPUT_INIT();

    /* If address begins with "0x",
     * get REG by address
     */

    if (1 == sscanf(*address_ptr, "0x%x", &reg) || 1 == sscanf(*address_ptr, "%u", &reg)) {
        /* Check if the register address is a multiple of 4*/
        if (0 != (reg % 4)) {
            printf("\n\rWarning! The address must be a multiple of 4.\n\r\n\r");
            goto end;
        }

        if ((1 != sscanf(*value_ptr, "0x%x", &value)) && (1 != sscanf(*value_ptr, "%u", &value))) {
            printf("\n\rValue format error!!\n\r\n\r");
            goto end;
        }

        ret = ioal_mem32_reg_write(unit, reg, value);
        if (ret != OEM_ERR_OK) {
            goto end;
        }
        ret = OEM_ERR_OK;
    } else {
#if defined(CONFIG_SDK_DUMP_REG_WITH_NAME)
        ret = _cparser_register_set_by_name(unit, address_ptr, value_ptr, CPU);
#else
        printf("Not support; Please enable CONFIG_SDK_DUMP_REG_WITH_NAME\n");
#endif
    }

end:
    OEM_RESULT_PRINT(ret);
    return ret;
} /* end of cparser_cmd_oem_reg_set_cpu_address_value */
