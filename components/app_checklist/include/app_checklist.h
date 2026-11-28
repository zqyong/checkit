// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One checklist item's display fields (static, immutable strings). */
typedef struct {
    const char *id;        /**< Stable id shared with the companion, e.g. "lic-01". */
    const char *section;   /**< Section title, e.g. "Licences". */
    const char *title;     /**< Short title, <= 24 chars. */
    const char *screen;    /**< Before recording: where to point, <= 2 lines, '\n'-separated. */
    const char *screen_say;/**< While recording: what to say, <= 2 lines, '\n'-separated. */
} app_checklist_item_t;

/** Checklist id and version (e.g. "generic-shop-en", "1.0.0"). */
const char *app_checklist_id(void);
const char *app_checklist_version(void);

/** Number of items, 1..40. */
uint16_t app_checklist_count(void);

/** Item at index 0..count-1, or NULL when out of range. */
const app_checklist_item_t *app_checklist_item(uint16_t index);

#ifdef __cplusplus
}
#endif
