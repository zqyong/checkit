// SPDX-License-Identifier: Apache-2.0
/* Read-only accessors over the generated checklist table; thread-safe. */
#include <stddef.h>

#include "checklist_data.h"

const char *app_checklist_id(void)
{
    return g_checklist_id;
}

const char *app_checklist_version(void)
{
    return g_checklist_version;
}

uint16_t app_checklist_count(void)
{
    return g_checklist_count;
}

const app_checklist_item_t *app_checklist_item(uint16_t index)
{
    return index < g_checklist_count ? &g_checklist_items[index] : NULL;
}
