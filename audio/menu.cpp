// audio/menu.cpp — see menu.h.

#include "audio/menu.h"
#include "audio/dsp_chain.h"
#include "audio/app_hooks.h"
#include "audio/oled_shim.h"
#include "audio/backing.h"
#include "audio/looper.h"
#include "audio/takes.h"

#include <stdio.h>

enum { M_STAGES, M_PARAMS, M_EDIT, M_PRESET, M_IR, M_PGA, M_BACKING, M_BKLEVEL, M_LPLEVEL, M_BYPLEVEL, M_IRDRY, M_HPVOL, M_TAKES, M_PHANTOM };

static int s_mode  = M_STAGES;
// ⚠ DAISY PORT: the PGA row is REMOVED. The Pico drove the ES8388's input PGA in 3 dB steps; the
// Seed3's TAC5242 is hardware-strapped with no software gain control at all, so the row was a
// control that did nothing. Front-end level is set by the analogue daughter instead.
static int s_sel   = 0;   // main rows: 0 back,1 Preset,2 IR,3 BK,4 BK level,5 LP level,6 BYP level,7 IR dry,8 Meters,9 I2C,10 HP vol,11 Record,12 Takes,13+ stage
static int s_stage = 0;   // entered stage (PARAMS / EDIT levels)
static int s_item  = 0;   // selected item in PARAMS: 0 = "< back", 1 = enable, 2+ = param[item-2]
static int s_pick  = 0;   // selected entry in the PRESET / IR picker
static bool s_go_home = false;
// ⚠ QUICK 48V (2026-12-09): set by menu_open_phantom() -- the menu was opened from HOME while CH B's preset wants
// 48 V and it is off, with the cursor ON the 48V row, so the NEXT click arms it at once (no NO/YES screen) and
// goes home. The intent is already explicit (the preset asked, the user clicked); any turn cancels the shortcut
// and the row reverts to its normal confirm-on-NO behaviour.
static bool s_quick48 = false;  // set when "< back" clicked at MAIN; consumed by menu_take_home()

#define N_SPECIAL 14      // rows before stages: back,Preset,IR,BK,BK level,LP level,BYP level,IR dry,Meters,I2C,HP vol,Record,Takes,48V
#define VIS_ROWS  7       // visible list rows below the title (8 text rows total, row 0 = title)

void menu_init(void) { s_mode = M_STAGES; s_sel = 0; s_stage = 0; s_item = 0; s_pick = 0; s_go_home = false; }

// Open MAIN at the top ("< back") — so a click on the home screen enters the menu, and the
// next click (on the now-selected "< back") returns to home.
void menu_open(void) { s_mode = M_STAGES; s_sel = 0; s_quick48 = false; }
void menu_open_phantom(void) { s_mode = M_STAGES; s_sel = 13; s_quick48 = true; }   // 13 = the 48V row

bool menu_take_home(void) { bool h = s_go_home; s_go_home = false; return h; }

// The backing picker carries an explicit "off" at index 0, so entry i maps to file i-1.
// Mirrors how the IR table reserves index 0 for "no IR".
static int         bk_count(void)      { return backing_count() + 1; }
static const char *bk_name(int i)      { return i <= 0 ? "off" : backing_name(i - 1); }
static int         bk_active(void)     { return backing_playing() ? backing_current() + 1 : 0; }

// The TAKES picker likewise carries "stop" at index 0, so entry i maps to take i-1 (newest first).
// s_take_msg is a one-line status shown in the picker title after a refused / failed play.
static const char *s_take_msg = 0;
static int  tk_count(void)  { return takes_count() + 1; }
static int  tk_active(void) { int p = takes_playing(); return p >= 0 ? p + 1 : 0; }

static void clamp(int *v, int n) { if (*v < 0) *v = 0; if (*v >= n) *v = n - 1; }

// Items in a stage's PARAMS list: "< back", "enable", then each param.
static int params_count(Stage *st) { return 2 + st->n_params; }

bool menu_event(int turn, bool click) {
    int nstage = dsp_chain_stage_count(app_focus());
    const bool quick48 = s_quick48;
    s_quick48 = false;          // one shot: only the very next event (a click, not a turn) may use it

    if (s_mode == M_STAGES) {
        int n_top = N_SPECIAL + nstage;
        if (turn) { s_sel += turn; clamp(&s_sel, n_top); }
        if (click) {
            if (s_sel == 0)      { s_go_home = true; }                // "< back" → home/splash
            else if (s_sel == 1) { s_mode = M_PRESET; s_pick = app_preset_current(); }
            else if (s_sel == 2) { s_mode = M_IR;     s_pick = app_ir_current(); }
            else if (s_sel == 3) { s_mode = M_BACKING; s_pick = bk_active(); }
            else if (s_sel == 4) { s_mode = M_BKLEVEL; }              // ⚠ Daisy addition: backing level
            else if (s_sel == 5) { s_mode = M_LPLEVEL; }              // ⚠ Daisy addition: looper level
            else if (s_sel == 6) { s_mode = M_BYPLEVEL; }             // ⚠ Daisy addition: bypass make-up (A/B match)
            else if (s_sel == 7) { s_mode = M_IRDRY; }                // ⚠ Daisy addition: dry-blend on the IR (pick attack)
            else if (s_sel == 8) { app_gr_set(!app_gr_enabled()); }   // toggle ALL home meters in place
            else if (s_sel == 9) { app_i2c_cycle(); }                 // ⚠ Daisy addition: cycle bus clock
            else if (s_sel == 10){ s_mode = M_HPVOL; }                // ⚠ Daisy addition: headphone monitor volume
            else if (s_sel == 11){ app_rec_toggle(); }                // ⚠ Daisy addition: SD recorder start/stop, in place
            else if (s_sel == 12){                                    // ⚠ Daisy addition: play back a recorded take
                // Rescan on every entry (one directory read) so a take just recorded shows up at once.
                // Cursor lands on the playing take, else the NEWEST take -- the usual "hear what I just played".
                takes_scan();
                s_take_msg = 0;
                s_mode = M_TAKES;
                s_pick = tk_active();
                if (s_pick == 0 && takes_count() > 0) s_pick = 1;
            }
            else if (s_sel == 13){                                    // 48 V phantom
                // ⚠ OFF is immediate (always safe). ON goes through a confirm screen that opens on NO --
                // except the QUICK 48V path (see s_quick48): click-click from home arms it and goes home.
                // ON is only offered when CH B's preset wants it (the setter refuses otherwise anyway).
                if (app_phantom_on()) app_phantom_set(false);
                else if (!app_phantom_wanted()) { /* preset has no `phantom: on`: row stays "off", nothing to arm */ }
                else if (quick48 && !turn) { app_phantom_set(true); s_go_home = true; }
                else { s_mode = M_PHANTOM; s_pick = 0; }
            }
            else                 { s_mode = M_PARAMS; s_stage = s_sel - N_SPECIAL; s_item = 0; }
        }
        return turn || click;
    }

    if (s_mode == M_PRESET) {                          // pick a preset (loads params + IR)
        int n = app_preset_count();
        if (turn) { s_pick += turn; clamp(&s_pick, n); }
        if (click) { app_preset_load(s_pick); s_mode = M_STAGES; }
        return turn || click;
    }

    if (s_mode == M_IR) {                              // change the IR for the current preset
        int n = app_ir_count();
        if (turn) { s_pick += turn; clamp(&s_pick, n); }
        if (click) { app_ir_select(s_pick); s_mode = M_STAGES; }
        return turn || click;
    }

    if (s_mode == M_BKLEVEL) {                         // ⚠ Daisy addition: live backing level
        if (turn) {
            float v = backing_level() + 0.05f * turn;   // 0.05 per detent, clamped in the setter
            backing_set_level(v);
        }
        if (click) s_mode = M_STAGES;
        return turn || click;
    }
    if (s_mode == M_LPLEVEL) {                         // ⚠ Daisy addition: live looper level
        if (turn) looper_set_level(looper_level() + 0.05f * turn);
        if (click) s_mode = M_STAGES;
        return turn || click;
    }
    if (s_mode == M_BYPLEVEL) {                        // ⚠ Daisy addition: bypass make-up, live.
        // Trim it with the bypass switch under foot until engaged and bypassed match at PLAYING
        // level, then copy the number into the preset's byp.level -- it is not saved to the card.
        if (turn) dsp_chain_set_byp_level(app_focus(), dsp_chain_byp_level(app_focus()) + 0.05f * turn);
        if (click) s_mode = M_STAGES;
        return turn || click;
    }
    if (s_mode == M_IRDRY) {                           // ⚠ Daisy addition: dry-piezo blend on the IR, live.
        // Adds a high-passed (2.5 kHz) slice of the dry piezo back onto the wet IR so the pick-on-string
        // clack returns. Turn up until the attack is there without the quack; copy into the preset's
        // ir.dry -- not saved to the card. Only audible with an IR loaded.
        if (turn) app_ir_dry_set(app_ir_dry() + 0.05f * turn);
        if (click) s_mode = M_STAGES;
        return turn || click;
    }
    if (s_mode == M_PHANTOM) {                         // confirm 48 V ON: 0 = NO (default), 1 = YES
        if (turn) { s_pick += turn; clamp(&s_pick, 2); }
        if (click) { if (s_pick == 1) app_phantom_set(true); s_mode = M_STAGES; }
        return turn || click;
    }
    if (s_mode == M_HPVOL) {                           // ⚠ Daisy addition: live headphone monitor volume
        if (turn) app_hp_vol_set(app_hp_vol() + 2 * turn);   // TPA6130A2 6-bit word, 2/detent (~2 dB)
        if (click) s_mode = M_STAGES;
        return turn || click;
    }
    if (s_mode == M_BACKING) {                         // pick / stop an SD backing track
        int n = bk_count();
        if (turn) { s_pick += turn; clamp(&s_pick, n); }
        if (click) {
            // backing_play() blocks briefly (open + header + prime) -- same class of
            // deliberate glitch as an IR switch, and for the same reason.
            if (s_pick <= 0) backing_stop(); else backing_play(s_pick - 1);
            s_mode = M_STAGES;
        }
        return turn || click;
    }

    if (s_mode == M_TAKES) {                           // ⚠ Daisy addition: play / stop a recorded take
        int n = tk_count();
        if (turn) { s_pick += turn; clamp(&s_pick, n); s_take_msg = 0; }
        if (click) {
            if (s_pick <= 0) { takes_stop(); s_mode = M_STAGES; }
            else {
                // takes_play() blocks briefly (open + header + prime), like a backing pick.
                int rc = takes_play(s_pick - 1);
                if (rc == 0)                        s_mode = M_STAGES;
                else if (rc == TAKES_ERR_RECORDING) s_take_msg = "recording it now";  // stay in the picker
                else                                s_take_msg = backing_err_str(rc);
            }
        }
        return turn || click;
    }

    if (false) {                                       // (PGA mode removed on the Daisy port)
        if (turn)  app_pga_set_nib(app_pga_nib() + turn);
        if (click) s_mode = M_STAGES;
        return turn || click;
    }

    Stage *st = dsp_chain_stage(app_focus(), s_stage);
    if (!st) { s_mode = M_STAGES; return true; }

    if (s_mode == M_PARAMS) {
        int nit = params_count(st);
        if (turn) { s_item += turn; clamp(&s_item, nit); }
        if (click) {
            if (s_item == 0)      s_mode = M_STAGES;            // back
            else if (s_item == 1) st->enabled = !st->enabled;  // toggle the stage
            else                  s_mode = M_EDIT;             // edit param[s_item-2]
        }
        return turn || click;
    }

    // M_EDIT
    if (s_item >= 2 && s_item - 2 < st->n_params) {
        Param *p = &st->params[s_item - 2];
        if (turn) {
            p->value += (float)turn * p->vstep;
            if (p->value < p->vmin) p->value = p->vmin;
            if (p->value > p->vmax) p->value = p->vmax;
            st->dirty = true;                                  // recompute coeffs next block
        }
    }
    if (click) s_mode = M_PARAMS;
    return turn || click;
}

// Top index so that `sel` is within the visible window.
static int scroll_top(int sel, int n, int vis) {
    int top = (sel >= vis) ? sel - vis + 1 : 0;
    if (top > n - vis) top = n - vis;
    if (top < 0) top = 0;
    return top;
}

static void row(int i, int sel, const char *s) {
    int y = 8 + i * 8;
    if (i == sel) oled_text_inv(0, y, s);   // (sel passed already window-relative)
    else          oled_text(0, y, s);
}

// Draw a single-column picker list (preset / IR), marking the active entry with '*'.
static void picker(const char *title, int n, int sel,
                   const char *(*name)(int), int active) {
    oled_text(0, 0, title);
    int top = scroll_top(sel, n, VIS_ROWS);
    char line[24];
    for (int i = 0; i < VIS_ROWS && top + i < n; i++) {
        int it = top + i;
        snprintf(line, sizeof line, "%-12s%s", name(it), it == active ? "*" : "");
        row(i, sel - top, line);
    }
}

void menu_render(void) {
    oled_clear();
    char line[24];

    if (s_mode == M_STAGES) {
        {   // ⚠ The title names the FOCUSED channel + its kind: every row below edits that channel.
            char t[24];
            snprintf(t, sizeof t, "-- MAIN %c %s --", app_focus() == CH_B ? 'B' : 'A',
                     dsp_chain_kind_name(dsp_chain_kind(app_focus())));
            oled_text(0, 0, t);
        }
        int n_top = N_SPECIAL + dsp_chain_stage_count(app_focus());
        int top = scroll_top(s_sel, n_top, VIS_ROWS);
        for (int i = 0; i < VIS_ROWS && top + i < n_top; i++) {
            int it = top + i;
            if (it == 0)      snprintf(line, sizeof line, "< back");
            else if (it == 1) snprintf(line, sizeof line, "P: %s",  app_preset_name(app_preset_current()));
            else if (it == 2) snprintf(line, sizeof line, "IR:%s",  app_ir_name(app_ir_current()));
            else if (it == 3) snprintf(line, sizeof line, "BK:%s",   bk_name(bk_active()));
            else if (it == 4) snprintf(line, sizeof line, "BK level  %.2f", (double)backing_level());
            else if (it == 5) snprintf(line, sizeof line, "LP level  %.2f", (double)looper_level());
            else if (it == 6) snprintf(line, sizeof line, "BYP level %.2f", (double)dsp_chain_byp_level(app_focus()));
            else if (it == 7) snprintf(line, sizeof line, "IR dry    %.2f", (double)app_ir_dry());
            else if (it == 8) snprintf(line, sizeof line, "Meters    %s", app_gr_enabled() ? "on" : "off");
            else if (it == 9) snprintf(line, sizeof line, "I2C     %4dk", app_i2c_khz());
            else if (it == 10) snprintf(line, sizeof line, "HP vol    %2d", app_hp_vol());
            else if (it == 11) {
                if (app_rec_active()) snprintf(line, sizeof line, "Record    REC %04d", app_rec_take());
                else                  snprintf(line, sizeof line, "Record    off");
            }
            else if (it == 12) {
                int p = takes_playing();
                if (p >= 0) snprintf(line, sizeof line, "Takes     >%04d", takes_number(p));
                else        snprintf(line, sizeof line, "Takes");
            }
            else if (it == 13) {
                snprintf(line, sizeof line, "48V       %s", app_phantom_on() ? "ON"
                                                          : app_phantom_wanted() ? "off (arm?)" : "off");
            }
            else {
                Stage *st = dsp_chain_stage(app_focus(), it - N_SPECIAL);
                // value column at char 10, aligned with the "Meters    <on/off>" row above
                snprintf(line, sizeof line, "%-8s  %s", st->name, st->enabled ? "on" : "off");
            }
            row(i, s_sel - top, line);
        }
    } else if (s_mode == M_PRESET) {
        picker("-- PRESET --", app_preset_count(), s_pick, app_preset_name, app_preset_current());
    } else if (s_mode == M_IR) {
        picker("-- IR --", app_ir_count(), s_pick, app_ir_name, app_ir_current());
    } else if (s_mode == M_BKLEVEL) {
        oled_text(0, 0, "-- BK LEVEL --");
        snprintf(line, sizeof line, "%.2f", (double)backing_level());
        oled_text(0, 26, line);
        oled_text(0, 50, "turn to set, click ok");
    } else if (s_mode == M_LPLEVEL) {
        oled_text(0, 0, "-- LOOP LEVEL --");
        snprintf(line, sizeof line, "%.2f", (double)looper_level());
        oled_text(0, 26, line);
        oled_text(0, 50, "turn to set, click ok");
    } else if (s_mode == M_BYPLEVEL) {
        oled_text(0, 0, "-- BYPASS LEVEL --");
        snprintf(line, sizeof line, "%.2f  (1.00 unity)", (double)dsp_chain_byp_level(app_focus()));
        oled_text(0, 26, line);
        oled_text(0, 42, "stomp bypass to A/B");
        oled_text(0, 50, "turn to set, click ok");
    } else if (s_mode == M_IRDRY) {
        oled_text(0, 0, "-- IR DRY BLEND --");
        snprintf(line, sizeof line, "%.2f  (0 = pure IR)", (double)app_ir_dry());
        oled_text(0, 26, line);
        oled_text(0, 42, "adds pick attack");
        oled_text(0, 50, "turn to set, click ok");
    } else if (s_mode == M_PHANTOM) {
        // ⚠ Words, not just a highlight: the choice must read correctly at a glance (colour-blind builder,
        // and a wrong YES can damage a ribbon mic). Opens on NO.
        oled_text(0, 0, "-- 48V PHANTOM ON? --");
        oled_text(0, 12, "condenser mic ONLY");
        oled_text(0, 20, "NO dynamic / ribbon");
        oled_text(0, 28, "on the XLR!");
        if (s_pick == 0) { oled_text_inv(0, 44, "> NO, keep off"); oled_text(0, 52, "  YES, 48V on"); }
        else             { oled_text(0, 44, "  NO, keep off");     oled_text_inv(0, 52, "> YES, 48V on"); }
    } else if (s_mode == M_HPVOL) {
        oled_text(0, 0, "-- HP VOLUME --");
        snprintf(line, sizeof line, "%2d / 63", app_hp_vol());
        oled_text(0, 26, line);
        oled_text(0, 42, "headphone monitor");
        oled_text(0, 50, "turn to set, click ok");
    } else if (s_mode == M_BACKING) {
        picker("-- BACKING --", bk_count(), s_pick, bk_name, bk_active());
    } else if (s_mode == M_TAKES) {
        // "0007 main    1:23*" -- take, stream, length (m:ss), '*' on the one playing. Own renderer
        // rather than picker(): the label is built per row, and picker() pads names to 12 chars.
        if (s_take_msg) { snprintf(line, sizeof line, "! %s", s_take_msg); oled_text(0, 0, line); }
        else if (takes_count() == 0) oled_text(0, 0, "-- TAKES: none --");
        else            oled_text(0, 0, "-- TAKES --");
        int n = tk_count(), act = tk_active();
        int top = scroll_top(s_pick, n, VIS_ROWS);
        for (int i = 0; i < VIS_ROWS && top + i < n; i++) {
            int it = top + i;
            char tl[40];   // 19 chars in practice; sized for the worst case so nothing truncates mid-format
            if (it == 0) snprintf(tl, sizeof tl, "stop%s", act == 0 ? "*" : "");
            else {
                uint32_t s = takes_seconds(it - 1);
                snprintf(tl, sizeof tl, "%04d %-7.7s%3lu:%02lu%s", takes_number(it - 1), takes_stream(it - 1),
                         (unsigned long)(s / 60), (unsigned long)(s % 60), it == act ? "*" : "");
            }
            tl[21] = 0;    // 21 columns of 6x8 on the panel
            row(i, s_pick - top, tl);
        }
    } else if (false) {
        oled_text(0, 0, "-- PGA --");
        snprintf(line, sizeof line, "+%d dB", app_pga_db());
        oled_text(0, 26, line);
        oled_text(0, 42, "12=opamp 18=jfet");
        oled_text(0, 56, "turn=adj click=ok");
    } else if ((s_mode == M_PARAMS || s_mode == M_EDIT) && !dsp_chain_stage(app_focus(), s_stage)) {
        // The focused channel's kind changed under us (preset load / focus toggle) and this stage is
        // gone from its list -- fall back to MAIN rather than dereference NULL.
        s_mode = M_STAGES;
        oled_text(0, 0, "-- stage gone --");
        oled_text(0, 26, "click to continue");
    } else if (s_mode == M_PARAMS) {
        Stage *st = dsp_chain_stage(app_focus(), s_stage);
        snprintf(line, sizeof line, "-- %s --", st->name);
        oled_text(0, 0, line);
        int nit = params_count(st);
        int top = scroll_top(s_item, nit, VIS_ROWS);
        for (int i = 0; i < VIS_ROWS && top + i < nit; i++) {
            int it = top + i;
            if (it == 0)      snprintf(line, sizeof line, "< back");
            else if (it == 1) snprintf(line, sizeof line, "enable    %s", st->enabled ? "on" : "off");
            else {
                Param *p = &st->params[it - 2];
                snprintf(line, sizeof line, "%-7s %6.2f%s", p->name, (double)p->value, p->unit);
            }
            row(i, s_item - top, line);
        }
    } else { // M_EDIT
        Stage *st = dsp_chain_stage(app_focus(), s_stage);
        Param *p  = &st->params[s_item - 2];
        snprintf(line, sizeof line, "%s.%s", st->name, p->name);
        oled_text(0, 0, line);
        snprintf(line, sizeof line, "%.2f %s", (double)p->value, p->unit);
        oled_text(0, 26, line);
        snprintf(line, sizeof line, "[%.2f..%.2f]", (double)p->vmin, (double)p->vmax);
        oled_text(0, 42, line);
        oled_text(0, 56, "turn=adj click=ok");
    }
}