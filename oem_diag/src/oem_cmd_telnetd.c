/*
 * Copyright (C) 2026
 * OEM Factory CLI - telnetd command handler
 *
 * Purpose : Start/stop telnetd service for remote shell access
 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <osal/print.h>
#include <parser/oem_cparser_tree.h>

/*
 * oem-telnetd start
 *   - Start telnetd daemon with /bin/sh as login shell
 */
cparser_result_t
cparser_cmd_oem_telnetd_start(cparser_context_t *context)
{
    FILE *fp;
    char buf[32];

    if (NULL == context)
        return CPARSER_NOT_OK;

    /* Check if telnetd is already running */
    fp = popen("ps | grep '[t]elnetd'", "r");
    if (NULL != fp)
    {
        if (fgets(buf, sizeof(buf), fp) != NULL)
        {
            pclose(fp);
            osal_printf("telnetd is already running\n");
            return CPARSER_OK;
        }
        pclose(fp);
    }

    /* Start telnetd */
    if (system("telnetd -l /bin/sh") != 0)
    {
        osal_printf("Error: failed to start telnetd\n");
        return CPARSER_NOT_OK;
    }

    osal_printf("telnetd started (login shell: /bin/sh)\n");
    return CPARSER_OK;
}

/*
 * oem-telnetd stop
 *   - Stop telnetd daemon
 */
cparser_result_t
cparser_cmd_oem_telnetd_stop(cparser_context_t *context)
{
    FILE *fp;
    char buf[32];

    if (NULL == context)
        return CPARSER_NOT_OK;

    /* Check if telnetd is running */
    fp = popen("ps | grep '[t]elnetd'", "r");
    if (NULL != fp)
    {
        if (fgets(buf, sizeof(buf), fp) == NULL)
        {
            pclose(fp);
            osal_printf("telnetd is not running\n");
            return CPARSER_OK;
        }
        pclose(fp);
    }

    /* Kill telnetd */
    if (system("killall telnetd") != 0)
    {
        osal_printf("Error: failed to stop telnetd\n");
        return CPARSER_NOT_OK;
    }

    osal_printf("telnetd stopped\n");
    return CPARSER_OK;
}
