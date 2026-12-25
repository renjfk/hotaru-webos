/* ui/batt_notice.c - see batt_notice.h */
#include "batt_notice.h"

#include <stdio.h>

#include "../input/input.h"
#include "../log.h"
#include "controls.h"
#include "theme.h"

#include <SDL.h>

#define POLL_MS  30000
#define FIRST_MS 3000 /* the first reading, soon after a stream or a controller starts */
#define SHOW_MS  6000
#define MARGIN   5 /* percent above a step before a charging pad is warned for it again */

#define PILL_H      64
#define PILL_OPA    235
#define PILL_BORDER 2
#define PILL_PAD    32
#define PILL_Y      54 /* the top of the TV's safe area, Home's HOME_SAFE_Y */

static int step_of(int pct) { return pct <= BATT_CRIT ? BATT_CRIT : pct <= BATT_LOW ? BATT_LOW : 0; }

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
    if (step == BATT_CRIT && now_ms - st->warned_at >= BATT_WARN_REPEAT_MS) {
        st->warned_at = now_ms;
        return BATT_CRIT;
    }
    return 0;
}

static struct {
    lv_obj_t *pill, *label;
    bool streaming, shown;
    unsigned pad_serial; /* the controller the warnings are for */
    uint32_t next_poll, hide_at;
    batt_warn_t warn;
} g;

static void build(void) {
    g.pill = ctl_rect(lv_layer_top(), LV_SIZE_CONTENT, PILL_H, LV_RADIUS_CIRCLE, COL_SHEET, PILL_OPA);
    lv_obj_set_style_border_width(g.pill, PILL_BORDER, 0);
    lv_obj_set_style_pad_hor(g.pill, PILL_PAD, 0);
    lv_obj_set_flex_flow(g.pill, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(g.pill, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(g.pill, LV_ALIGN_TOP_MID, 0, PILL_Y);
    g.label = ctl_label(g.pill, FONT_BODY, COL_TEXT, "");
    lv_obj_add_flag(g.pill, LV_OBJ_FLAG_HIDDEN);
}

/* the level alone; the colour says how low: amber at BATT_LOW, red from BATT_CRIT down, as on the
 * stream menu's Controller card */
void batt_notice_show(int pct, int step) {
    if (!g.pill) build();
    uint32_t col = step <= BATT_CRIT ? COL_ERR : COL_WARN;
    lv_label_set_text_fmt(g.label, "%s   Controller battery %d%%",
                          step <= BATT_CRIT ? LV_SYMBOL_BATTERY_EMPTY : LV_SYMBOL_BATTERY_1, pct);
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
    unsigned serial = input_pad_serial();
    if (streaming != g.streaming || serial != g.pad_serial) {
        /* each stream, and each controller grabbed during one (a takeover too, which never goes
         * offline), starts with no warning shown */
        g.streaming = streaming;
        g.pad_serial = serial;
        g.warn = (batt_warn_t){ 0 };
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

const char *batt_notice_text(void) { return g.label ? lv_label_get_text(g.label) : ""; }
