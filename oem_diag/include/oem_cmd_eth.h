
/*
 * Copyright (C) 2026
 * OEM Factory CLI - Network / Snake VLAN public API
 *
 * Purpose : Expose snake VLAN configuration types and functions used
 *           by other modules (e.g. oem_cmd_snake CLI handlers).
 */
#pragma once

#include <common/rt_type.h>
#include <common/rt_error.h>

/* =========================================================================
 * Snake VLAN configuration
 * =========================================================================
 * Overview:
 *   A "snake chain" routes test packets through a series of switch ports
 *   in an alternating pattern of VLAN-forwarding and hardware wire links.
 *
 *   CPU_PORT mode   : CPU → [VLAN] → P0 → [WIRE] → P1 → [VLAN] → P2 → ...
 *                                                          → PN → [VLAN] → CPU
 *   EXTERNAL mode   : Ext → [WIRE] → P0 → [VLAN] → P1 → [WIRE] → P2 → ...
 *                                                          → PN → [WIRE] → Ext
 *
 *   Each adjacent pair of ports that exchange traffic via VLAN forwarding
 *   is represented as one oem_snake_segment_t with link_type=VLAN.
 *   Hardware wire segments (cable connections) are represented with
 *   link_type=WIRE; they require no VLAN programming and are stored only
 *   for documentation/validation purposes.
 *
 *   Static initialisation pattern:
 *     1. Define a const oem_snake_segment_t[] array per configuration.
 *     2. Reference that array via a pointer in oem_snake_config_t, together
 *        with ARRAY_SIZE() to fill segment_count automatically.
 *     3. Collect all configs in a single oem_snake_config_set_t.
 * ========================================================================= */

#define OEM_SNAKE_MAX_CONFIGS   4
#define OEM_SNAKE_MAX_SEGMENTS  52  /* 50 ports (RTL9310: 48+2 SFP) + 2 CPU ends */

#ifndef ARRAY_SIZE
#define ARRAY_SIZE(arr)  (sizeof(arr) / sizeof((arr)[0]))
#endif

/* -------------------------------------------------------------------------
 * Enumerations
 * ------------------------------------------------------------------------- */
typedef enum {
    OEM_SNAKE_MODE_CPU_PORT = 0,    /* CPU port participates; chain forms a loop   */
    OEM_SNAKE_MODE_EXTERNAL = 1,    /* External device drives traffic; no CPU port */
} oem_snake_mode_t;

typedef enum {
    OEM_SNAKE_LINK_VLAN = 0,        /* Segment uses VLAN forwarding (programmed)   */
    OEM_SNAKE_LINK_WIRE = 1,        /* Segment is a physical cable (no VLAN needed)*/
} oem_snake_link_type_t;

/* -------------------------------------------------------------------------
 * Segment: describes a single hop between two ports
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32              port_a;
    uint32              port_b;
    oem_snake_link_type_t link_type;
    uint32              vlan_id;    /* Meaningful only when link_type == OEM_SNAKE_LINK_VLAN */
} oem_snake_segment_t;

/* -------------------------------------------------------------------------
 * Configuration: one complete snake chain definition
 * ------------------------------------------------------------------------- */
typedef struct {
    char                        name[32];
    oem_snake_mode_t            mode;
    uint32                      segment_count;
    const oem_snake_segment_t  *segments;   /* Points to a static segment array */
    uint32                      is_applied; /* 1 = currently programmed into HW */
} oem_snake_config_t;

/* -------------------------------------------------------------------------
 * Configuration set: collection of up to OEM_SNAKE_MAX_CONFIGS chains
 * ------------------------------------------------------------------------- */
typedef struct {
    uint32               config_count;
    oem_snake_config_t   configs[OEM_SNAKE_MAX_CONFIGS];
    int32                current_index;  /* Index of the applied config, or -1 */
} oem_snake_config_set_t;

/* =========================================================================
 * Public API
 * ========================================================================= */

/*
 * oem_snake_config_apply
 *   Programme the VLAN entries described by *config into the switch chip.
 *   Sets config->is_applied = 1 on success.
 */
int oem_snake_config_apply(oem_snake_config_t *config);

/*
 * oem_snake_config_remove
 *   Remove all VLAN entries created by oem_snake_config_apply() and
 *   restore affected ports to their default state (PVID=1, VLAN 1 member).
 *   Clears config->is_applied on success.
 */
int oem_snake_config_remove(oem_snake_config_t *config);

/*
 * oem_snake_config_set_apply
 *   If a configuration is currently applied, remove it first; then apply
 *   the configuration at *index* from *set*.
 *   Updates set->current_index on success.
 */
int oem_snake_config_set_apply(oem_snake_config_set_t *set, uint32 index);

/*
 * oem_snake_config_set_remove_current
 *   Remove the currently applied configuration (if any).
 *   Resets set->current_index to -1.
 */
int oem_snake_config_set_remove_current(oem_snake_config_set_t *set);

/*
 * oem_snake_config_set_get_current
 *   Return the index of the currently applied configuration, or -1.
 */
int oem_snake_config_set_get_current(const oem_snake_config_set_t *set);

/*
 * oem_enable_all_ports
 *   Enable all ports on the switch chip.
 */
int oem_enable_all_ports(void);
