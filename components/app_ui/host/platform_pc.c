// SPDX-License-Identifier: Apache-2.0
/* Simulator backend: drives the real app_ui controller with a fake session.
 * The AI button does not exist in the simulator, so timers simulate it: each check
 * waits SIM_READY_TICKS (ready), a press starts recording for SIM_RECORD_TICKS, a
 * second press finishes it. During check 2 a long-press redo is simulated once.
 * Touch events are real. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "app_checklist.h"
#include "app_ui.h"
#include "gsp_sim_bridge.h"

enum {
    TICK_MS = 250,
    TICKS_PER_SECOND = 1000 / TICK_MS,
    SIM_CONNECT_TICKS = 6,
    SIM_READY_TICKS = 16,
    SIM_RECORD_TICKS = 24,
    SIM_FLASH_TICKS = 8,
    SIM_SPEAK_TICKS = 12,
};

typedef enum { SIM_HOME, SIM_CONNECTING, SIM_INSPECTING, SIM_FINISH_DIALOG, SIM_DONE } sim_state_t;

static struct {
    app_ui_handle_t ui;
    void *timer;
    sim_state_t state;
    uint32_t ticks;          /* Ticks in current state. */
    uint32_t elapsed_ticks;  /* Recording time. */
    uint16_t step;
    uint16_t done;
    uint32_t flash_left;
    uint32_t speak_left;
    uint32_t frame;
    bool recording;
    uint32_t record_ticks;
    bool redo_done;
    uint16_t pixels[2][APP_UI_PREVIEW_WIDTH * APP_UI_PREVIEW_HEIGHT];
    bool busy[2];
    unsigned events;
} sim;

static void preview_released(void *ctx)
{
    sim.busy[(uintptr_t)ctx] = false;
}

static void push_test_pattern(void)
{
    const unsigned slot = sim.frame & 1U;
    if (sim.busy[slot]) {
        return;
    }
    uint16_t *px = sim.pixels[slot];
    for (unsigned y = 0; y < APP_UI_PREVIEW_HEIGHT; ++y) {
        for (unsigned x = 0; x < APP_UI_PREVIEW_WIDTH; ++x) {
            const unsigned band = ((x + y + sim.frame * 6U) / 26U) & 1U;
            px[y * APP_UI_PREVIEW_WIDTH + x] = band ? 0x4228 : 0x3186;   /* dark diagonal stripes */
        }
    }
    sim.busy[slot] = true;
    if (app_ui_push_preview(sim.ui, px, preview_released, (void *)(uintptr_t)slot) != ESP_GSP_OK) {
        sim.busy[slot] = false;
    }
    ++sim.frame;
}

static void enter(sim_state_t state)
{
    sim.state = state;
    sim.ticks = 0;
}

static void simulate_start_press(void)
{
    sim.recording = true;
    sim.record_ticks = 0;
    app_ui_set_recording(sim.ui, true, 0);
    enter(SIM_INSPECTING);
}

static void simulate_redo_long_press(void)
{
    const app_checklist_item_t *item = app_checklist_item(sim.step);
    char text[64];
    snprintf(text, sizeof(text), "↺ Redo %s", item->title);
    sim.recording = false;
    app_ui_show_step(sim.ui, sim.step);
    app_ui_flash_text(sim.ui, text);
    sim.flash_left = SIM_FLASH_TICKS;
    sim.redo_done = true;
    enter(SIM_INSPECTING);
}

static void simulate_stop_press(void)
{
    const app_checklist_item_t *item = app_checklist_item(sim.step);
    sim.recording = false;
    ++sim.done;
    sim.flash_left = SIM_FLASH_TICKS;
    if (sim.step + 1U < app_checklist_count()) {
        app_ui_show_step(sim.ui, ++sim.step);
        app_ui_flash_done(sim.ui, item->title);
        app_ui_set_guide_speaking(sim.ui, true);
        sim.speak_left = SIM_SPEAK_TICKS;
        enter(SIM_INSPECTING);
    } else {
        app_ui_set_recording(sim.ui, false, 0);
        app_ui_flash_done(sim.ui, item->title);
        app_ui_show_finish_dialog(sim.ui, true, sim.done, app_checklist_count());
        enter(SIM_FINISH_DIALOG);
    }
}

static void tick(esp_gsp_handle_t ui, void *ctx)
{
    (void)ui;
    (void)ctx;
    ++sim.ticks;
    if (sim.state == SIM_INSPECTING || sim.state == SIM_FINISH_DIALOG) {
        push_test_pattern();
        if (++sim.elapsed_ticks % TICKS_PER_SECOND == 0) {
            app_ui_set_elapsed(sim.ui, sim.elapsed_ticks / TICKS_PER_SECOND);
        }
    }
    if (sim.flash_left && --sim.flash_left == 0) {
        app_ui_flash_done(sim.ui, NULL);
    }
    if (sim.speak_left && --sim.speak_left == 0) {
        app_ui_set_guide_speaking(sim.ui, false);
    }
    if (sim.state == SIM_CONNECTING && sim.ticks >= SIM_CONNECT_TICKS) {
        app_ui_show_step(sim.ui, sim.step);
        app_ui_set_elapsed(sim.ui, 0);
        app_ui_set_guide_speaking(sim.ui, true);   /* greeting */
        sim.speak_left = SIM_SPEAK_TICKS;
        enter(SIM_INSPECTING);
    } else if (sim.state == SIM_INSPECTING && !sim.recording && sim.ticks >= SIM_READY_TICKS) {
        simulate_start_press();
    } else if (sim.state == SIM_INSPECTING && sim.recording) {
        ++sim.record_ticks;
        if (sim.record_ticks % TICKS_PER_SECOND == 0) {
            app_ui_set_recording_time(sim.ui, sim.record_ticks / TICKS_PER_SECOND);
        }
        if (sim.step == 1 && !sim.redo_done && sim.record_ticks == SIM_RECORD_TICKS / 2) {
            simulate_redo_long_press();
        } else if (sim.record_ticks >= SIM_RECORD_TICKS) {
            simulate_stop_press();
        }
    }
}

static void on_ui_event(app_ui_event_t event, void *ctx)
{
    (void)ctx;
    ++sim.events;
    fprintf(stderr, "inspector_backend: event %d in state %d\n", (int)event, (int)sim.state);
    switch (event) {
    case APP_UI_EVT_START:
        if (sim.state == SIM_HOME) {
            sim.step = sim.done = 0;
            sim.recording = sim.redo_done = false;
            sim.elapsed_ticks = 0;
            app_ui_show_busy(sim.ui, "Starting your guide…");
            enter(SIM_CONNECTING);
        }
        break;
    case APP_UI_EVT_FINISH_ASK:
        if (sim.state == SIM_INSPECTING) {
            app_ui_show_finish_dialog(sim.ui, true, sim.done, app_checklist_count());
            enter(SIM_FINISH_DIALOG);
        }
        break;
    case APP_UI_EVT_FINISH_CANCEL:
        if (sim.state == SIM_FINISH_DIALOG && sim.done < app_checklist_count()) {
            app_ui_show_finish_dialog(sim.ui, false, 0, 0);
            sim.recording = false;
            enter(SIM_INSPECTING);
        }
        break;
    case APP_UI_EVT_FINISH_CONFIRM:
        if (sim.state == SIM_FINISH_DIALOG) {
            app_ui_show_done(sim.ui, sim.elapsed_ticks / TICKS_PER_SECOND, sim.done, app_checklist_count(), sim.done);
            app_ui_set_upload_status(sim.ui, "All photos uploaded");
            enter(SIM_DONE);
        }
        break;
    case APP_UI_EVT_NEW_INSPECTION:
        if (sim.state == SIM_DONE) {
            app_ui_show_home(sim.ui, "Wi-Fi connected · Guide ready (simulated)");
            enter(SIM_HOME);
        }
        break;
    }
}

esp_gsp_err_t gsp_bridge_app_init(esp_gsp_handle_t ui)
{
    esp_gsp_err_t err = app_ui_create(ui, on_ui_event, NULL, &sim.ui);
    if (err == ESP_GSP_OK) {
        err = app_ui_set_home_status(sim.ui, "Wi-Fi connected · Guide ready (simulated)");
    }
    if (err == ESP_GSP_OK) {
        sim.timer = esp_gsp_timer_create(ui, TICK_MS, tick, NULL);
        err = sim.timer ? ESP_GSP_OK : ESP_GSP_ERR_NO_MEM;
    }
    return err;
}

void gsp_bridge_app_deinit(esp_gsp_handle_t ui)
{
    if (sim.timer) {
        (void)esp_gsp_timer_delete(ui, sim.timer);
    }
    (void)app_ui_stop_preview(sim.ui);
    fprintf(stderr, "inspector_backend: state=%d step=%u done=%u frames=%u events=%u\n", (int)sim.state,
            (unsigned)sim.step, (unsigned)sim.done, (unsigned)sim.frame, sim.events);
    (void)app_ui_destroy(&sim.ui);
}
