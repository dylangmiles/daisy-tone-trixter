// audio/app_hooks.h — thin bridge so the menu (audio/) can drive preset + IR
// selection whose state actually lives in main.cpp: the IR table and the cross-core-
// safe IR switch (g_pending_ir). main.cpp implements these; menu.cpp calls them.
#ifndef TT_APP_HOOKS_H
#define TT_APP_HOOKS_H

#ifdef __cplusplus
extern "C" {
#endif

// ⚠ CHANNEL FOCUS (2026-12-07). The encoder + menu edit ONE channel at a time: CH_A or CH_B
// (dsp_chain.h). Double-click on home toggles it. Every preset / IR / IR-dry / BYP / stage row below is
// for the focused channel; the preset list is filtered to the presets that channel can run.
int         app_focus(void);

// 48 V phantom. ⚠ A preset only ever turns it OFF; ON needs the confirmed menu row (or `phantom on`).
bool        app_phantom_on(void);
bool        app_phantom_wanted(void);     // CH B's preset asks for it
void        app_phantom_set(bool on);

// Presets of the FOCUSED channel (index = position in its filtered list).
int         app_preset_count(void);
const char *app_preset_name(int i);
int         app_preset_current(void);     // index of the last-loaded preset
void        app_preset_load(int i);       // load preset i (params + IR), cross-core safe

// IR override — change the active IR for the current preset without touching params.
int         app_ir_count(void);
const char *app_ir_name(int i);
int         app_ir_current(void);         // active (or pending) IR index
void        app_ir_select(int i);         // switch active IR (cross-core safe)

// Home-screen GR-meter band on/off (UI setting; state lives in main.cpp). Off by default
// because its live repaints couple I2C crosstalk into the analog input on this build.
bool        app_gr_enabled(void);
void        app_gr_set(bool on);

// I2C bus clock, for the crosstalk experiment. ⚠ DAISY ADDITION -- the Pico's menu has no such row.
// Cycling re-initialises the bus AND the panel, so it is a visible, deliberate action.
int         app_i2c_khz(void);
void        app_i2c_cycle(void);

float       app_ir_dry(void);             // dry-piezo blend on the IR, 0..1 (pick attack)
void        app_ir_dry_set(float d);
int         app_hp_vol(void);             // TPA6130A2 headphone volume word, 0..63 (-59.5..+4 dB)
void        app_hp_vol_set(int v);

// SD recorder (audio/recorder.h). Toggle = start a new take / stop the current one; main.cpp owns the
// card state, the OLED marker and the console line, so the menu goes through here.
bool        app_rec_active(void);
int         app_rec_take(void);           // current take number (valid while active)
void        app_rec_toggle(void);

// ES8388 input PGA (reg 0x09, both channels). Nibble 0..8 = 0..+24 dB in 3 dB steps.
// +12 dB (nibble 4) = OPA1642 op-amp daughter; +18 dB (nibble 6) = JFET source-follower
// daughter. State + the live codec write live in main.cpp. Driven by UART 'pga' + the menu.
int         app_pga_nib(void);        // current step 0..8
int         app_pga_db(void);         // current gain in dB (= nibble * 3)
void        app_pga_set_nib(int n);   // clamp 0..8, write the codec now

#ifdef __cplusplus
}
#endif

#endif // TT_APP_HOOKS_H