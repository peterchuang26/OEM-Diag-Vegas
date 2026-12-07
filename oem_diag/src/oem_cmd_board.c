
#include <parser/cparser.h>
#include <parser/cparser_priv.h>
#include <common.h>

/*
 * oem-board show
 */
cparser_result_t
cparser_cmd_oem_board_show(cparser_context_t *context)
{
    int board_type;

    board_type = get_board_type();

    switch (board_type) {
        case BOARD_TYPE_24P:
            printf("Board Type: VEGAS_24P\n");
            break;
        case BOARD_TYPE_48P:
            printf("Board Type: VEGAS_48P\n");
            break;
        case BOARD_TYPE_RTK_EVB:
            printf("Board Type: RTK_EVB\n");
            break;
        default:
            printf("Board Type: UNKNOWN\n");
            break;
    }

    return CPARSER_OK;
}