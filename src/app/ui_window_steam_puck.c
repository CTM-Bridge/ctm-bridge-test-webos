/* Steam Controller (puck) detail panel. Placeholder for now: delegates to the
 * generic panel. This file is the home for puck-specific UI as it grows
 * (gamepad-interface selection, lizard/feature controls — mirrors
 * controller_steam_puck in the D2 plan). */

#define _GNU_SOURCE

#include "ui_common.h"

void build_steam_puck_detail(lv_obj_t *parent, const logical_device_t *item, int width)
{
    build_generic_detail(parent, item, width);
}
