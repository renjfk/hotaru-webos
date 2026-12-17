/* ui/batt_notice.c - see batt_notice.h */
#include "batt_notice.h"

#include <stdio.h>

#include "../input/input.h"
#include "../log.h"
#include "theme.h"
#include "widgets.h"

#include <SDL.h>

#define POLL_MS  30000
#define FIRST_MS 3000 /* the first reading, soon after a stream starts */
#define SHOW_MS  6000
#define MARGIN   5 /* percent above a step before a charging pad is warned for it again */

static int step_of(int pct) { return pct <= 5 ? 5 : pct <= 10 ? 10 : pct <= BATT_LOW ? BATT_LOW : 0; }

int batt_warn_check(batt_warn_t *st, int pct, uint32_t now_ms) {
    int step = step_of(pct);
    if (st->step && pct >= st->step + MARGIN) { /* charged past the step warned last: start over from there */
        st->step = step && step > st->step ? step : 0;
        if (!st->step) return 0;
    }
    if (!step) return 0;
    if (!st->step || step < st->step) {
        st->step = step;
        st->warned_at = now_ms;
        return step;
    }
    if (step == 5 && now_ms - st->warned_at >= BATT_WARN_REPEAT_MS) {
        st->warned_at = now_ms;
        return 5;
    }
    return 0;
}

static struct {
    lv_obj_t *pill, *label;
    bool streaming, shown;
    uint32_t next_poll, hide_at;
    batt_warn_t warn;
} g;

static void build(void) {
    g.pill = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(g.pill);
    lv_obj_set_size(g.pill, LV_SIZE_CONTENT, 64);
    lv_obj_set_style_radius(g.pill, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(g.pill, lv_color_hex(COL_SHEET), 0);
    lv_obj_set_style_bg_opa(g.pill, 235, 0);
    lv_obj_set_style_border_width(g.pill, 2, 0);
    lv_obj_set_style_pad_hor(g.pill, 32, 0);
    lv_obj_set_flex_flow(g.pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g.pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_clear_flag(g.pill, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(g.pill, LV_ALIGN_TOP_MID, 0, 48);
    g.label = lv_label_create(g.pill);
    lv_obj_set_style_text_font(g.label, FONT_BODY, 0);
    lv_obj_add_flag(g.pill, LV_OBJ_FLAG_HIDDEN);
}

void batt_notice_show(int pct, int step) {
    if (!g.pill) build();
    char text[96];
    uint32_t col = step <= BATT_CRIT ? COL_DANGER_TEXT : COL_WARN;
    snprintf(text, sizeof(text), "%s   Controller battery %d%%%s",
             step <= 5 ? LV_SYMBOL_BATTERY_EMPTY : LV_SYMBOL_BATTERY_1, pct,
             step <= 5           ? ": it turns off soon, charge it now"
             : step <= BATT_CRIT ? ": charge it soon"
                                 : "");
    lv_label_set_text(g.label, text);
    lv_obj_set_style_text_color(g.label, lv_color_hex(col), 0);
    lv_obj_set_style_border_color(g.pill, lv_color_hex(col), 0);
    lv_obj_clear_flag(g.pill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g.pill);
    g.shown = true;
    g.hide_at = SDL_GetTicks() + SHOW_MS;
    log_event(step <= BATT_CRIT ? LOG_WARN : LOG_INFO, "INPUT", "controller battery %d%%: warning shown", pct);
}

void batt_notice_hide(void) {
    if (g.pill) lv_obj_add_flag(g.pill, LV_OBJ_FLAG_HIDDEN);
    g.shown = false;
}

void batt_notice_tick(bool streaming) {
    uint32_t now = SDL_GetTicks();
    if (streaming != g.streaming) {
        g.streaming = streaming;
        g.warn = (batt_warn_t){ 0 }; /* each stream starts with no warning shown */
        g.next_poll = now + FIRST_MS;
        if (!streaming) batt_notice_hide();
    }
    if (g.shown && (int32_t)(now - g.hide_at) >= 0) batt_notice_hide();
    if (!streaming || (int32_t)(now - g.next_poll) < 0) return;
    g.next_poll = now + POLL_MS;
    int pct;
    if (!input_pad_battery(&pct)) return;
    if (input_pad_charging()) { /* on a charger: no warning, and a fresh start once it comes off */
        g.warn = (batt_warn_t){ 0 };
        return;
    }
    int step = batt_warn_check(&g.warn, pct, now);
    if (step) batt_notice_show(pct, step);
}

bool batt_notice_visible(void) { return g.shown; }
