#include <common/sdk_autoconf.h>

#include <stdio.h>
#include <string.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <parser/oem_cparser_tree.h>
#include <common.h>

#if defined(CONFIG_SDK_RTL8382B)
#define OEM_DIAG_ENV "VEGAS_24P"
#endif
#if defined(CONFIG_SDK_RTL9310)
#define OEM_DIAG_ENV "VEGAS_48P"
#endif

#define OEM_DIAG_TOOL_VERSION "1.0.4"

/*
 * oem-version show
 *  - Display OEM diag tool version and build environment
 */
cparser_result_t cparser_cmd_oem_version_show(cparser_context_t *context)
{
    int ret = CPARSER_NOT_OK;

    if (NULL == context)
        goto end;

    printf("Compiled for %s\n", OEM_DIAG_ENV);
    printf("OEM Diag Tool Version: %s\n", OEM_DIAG_TOOL_VERSION);

    ret = CPARSER_OK;

end:
    OEM_RESULT_PRINT(ret);
    return ret;
}
