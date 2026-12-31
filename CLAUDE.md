# Tone Trixter — Daisy Seed3 variant

Firmware for the Daisy Seed3 (STM32H750) build of the Tone Trixter. This is a **platform variant
of the RP2350 build, not a replacement** — the two run in parallel, and the analogue front end is
shared between them.

## Status

**THE PEDAL IS PLAYING (2026-09-06).** Guitar in, DSP chain + SD-loaded IR, backing tracks, tuner,
OLED menu — all running on hardware from the 9 V jack. It has stopped being a bring-up and is now an
instrument being refined.

### Measured headroom

| Figure | Reading | Means |
|---|---|---|
| **Round-trip latency, EVERY mode** | **3.06 ms** (147 samples) | ⚠ measured 2026-09-16 on two GC-8 channels sharing one clock, 20 impulses each in bypass / comp / 2048-tap IR / song PLAY + looper: **147, 147, 148, 148 — zero jitter**. = 2 × 64-sample blocks + 19 samples codec group delay. The IR head partition and the looper both run inside the callback, so neither adds a block. V1 was 7.1 ms. Nothing hidden in the libDaisy path |
| Response, pedal alone | **flat +0.05 / −0.63 dB 500 Hz–10 kHz, −3 dB at 39 Hz** | 2026-09-16 sweep. The "200 Hz shoulder" was the bench dongle (1 nF ∥ its own 1 MΩ), never the pedal; the K&K meters **24.5 nF → 6.5 Hz** into Rin 1 MΩ. Rin stays 1 MΩ |
| Audio CPU, bypass | **1 %** | metering + encoder debounce + copy — the floor |
| Audio CPU, default preset (comp only) | **1 %** | the compressor is free |
| Audio CPU, chain + 2048-tap IR | **16 % avg, 44 % peak** | ⚠ **the H750 carries the IR inline** — the Pico's Core-1 tail offload is not needed here, which had been an assumption. Unchanged 2026-09-06 → 2026-09-16 |
| **Audio CPU, worst case** — IR + backing, or IR + **8 looper layers + metronome** | **16 / 45** and **19 % avg, 48 % peak** | ⚠ 2026-09-16: **52 % headroom** at the heaviest thing the pedal can do. Eight summed layers and the click cost 3 % avg / 4 % peak over the IR alone |
| Backing ring | **98–99 %, 0 underruns** | `SERVICE_BUDGET_US` (2000) vs `CHUNK_BYTES` (256) verified — the Pico's silent-2 % failure does **not** occur. ⚠ 0 *after* `b793908`: the encoder-hold branches used to `System::Delay(60)` per pass, starving the ring during the hold — every stats-screen open during a track was a ~100 ms dropout. Diagnosed from `bk under` arriving in multiples of ~70 with 60 s of untouched play adding none |
| Encoder decode | **4 transitions per count** | one full quadrature cycle per detent, exactly right |
| Foreground `w=` | **0** | timings are wrap-clean; a non-zero `w` is now a real stall |

⚠ **Two different budgets, and only one is under pressure.** Audio has ~84 % spare. The FOREGROUND
is the tight one — a full OLED flush is ~28 ms, and `svc=` peaks near 5.5 ms. That is why menu work
felt tight while audio never glitched, and it is where the next optimisation belongs if any does.

### Verified on hardware (2026-09-05 bring-up, still true)

| Subsystem | Evidence |
|---|---|
| Board identity | reports **Daisy Seed3** — confirms the pinned `seed3-updates` branch |
| OLED | answers at **`0x3C`** — proves the I²C conversion, the `DC` ground strap (not `0x3D`), and both cut-and-jumper power runs |
| microSD | **CMD0 = `0x01`** with a card, **`0xFF`** without — and ⚠ *not* `0x00`, so MISO is not shorted |
| Encoder | A/B show **correct quadrature** — lead/lag swaps with direction — plus SW |
| Footswitches | both give clean edges, **no crosstalk** between the two ribbon leads |
| GPIO rows | no shorts, established on the bare board before anything was attached |
| Power | jack → D1 → rail → VIN, loaded at **8.86 V** from a 9.12 V supply |

⚠ An elegant cross-check falls out of this: the row 24 cut isolates the OLED's `DC` **and** encoder
`SW1` still works on D14. If that cut had failed, the `DC` strap would ground D14 and `SW` would read
stuck LOW. Both halves of the D14 conflict confirmed by independent readings.

### ⚠ Three faults hid behind one symptom, and the lesson is the point

"Menu is sluggish" survived four rounds of display and timing fixes because it was **three separate
faults stacked**: libDaisy's quadrature decoder cannot decode a PEC11R; the encoder was sampled at
750 Hz from the audio callback, too slow to see a fast detent; and a leg broken during the build had
a dry joint. Each fix changed the behaviour barely at all.

⚠ **That pattern — every fix helps a little, nothing settles it — is itself the signal to stop
fixing and start measuring.** What ended it was a *mechanical* test: pulling the shaft changed the
electrical behaviour, and no software fault can do that. Run that test early on any intermittent.

A second class showed up the same day: **numbers that were lying.** `%f` printed nothing because
newlib-nano omits float conversion (`-u _printf_float` now in the Makefile), and `System::GetUs()`
rolls over at ~21.47e6 rather than `2^32`, which was starving the backing track once every 21.5 s.
⚠ On this platform, **a blank or absurd number is a build-flag or clock symptom before it is a logic
bug**.

### Open

- ~~Rev D op-amp daughter~~ ✅ **built and running** (2026-09-10). Vref 2.73 V, ADC clips first.
- ~~Front-end SNR session~~ ✅ **done** (2026-09-11) — see the front-end section above. Front end
  decided; the JFET path is dropped.
- **Mains hum at the input** — 31 dB above the electronics floor, and the whole measurable noise
  budget. ⚠ Both halves of V1's recorded EMI mitigation — **copper lining** and a **board ground
  plane** — are absent from this build. Enclosure work is next; lining first, measured on its own.
- **I²C crosstalk** — measured at −67.0 dBFS, periodic at the 1000 ms home refresh, **7.4 dB below
  the hum**. Inaudible today; becomes the next limit once the hum is fixed. `meters off` stays
  mandatory for measurement.
- **Enclosure** — ✅ done 2026-09-12/13: battery box, USB extender, copper lining bonded at (11,1).
  Hum gone; usable DR ≥96 dB on either source with the battery return on the **TSout** ring.
- **USB drive mode** — ✅ **WORKING 2026-09-13.** Hold the encoder while powering up (USB alone
  is enough to power it) → the card mounts on the Mac as a 31.9 GB FAT32 volume; written files
  survive a power cycle. Power-cycle to leave. The microSD panel extender is deleted (pinmap §4m).
- **Song mode** — ✅ **working 2026-09-14** on the footswitches; set list in `sdcard_template/tonetrix/songs.txt`.
- **Latency + CPU headroom + response** — ✅ **measured 2026-09-16** (table above; session
  `private/docs/debugging/daisy_latency_response_2026-09-16/`). 3.06 ms every mode, 48 % worst-case
  peak, flat. **Nothing from it goes on the PCB brief** — that stays at the I²C tick and the return
  path / ground plane. Bench dongle needs a rev (C1 22 nF, R1 10 MΩ) before its next use.
- **PCB design** — next.
- Encoder diagnostics (`enc`, `encwatch`, `encdet`, the `enc:` summary field) are still compiled in.
  They cost nothing idle and would name a dry leg immediately. Keep until the enclosure closes.

## Related repos

All under `/Users/dylan/dev/dylangmiles.github.com/`, opened together via the `tone-trixter/`
umbrella directory:

| Path | Repo | Holds |
|---|---|---|
| `tone-trixter/daisy/` | `daisy-tone-trixter` (public) | this — Daisy firmware |
| `tone-trixter/pico/` | `pico-tone-trixter` (public) | RP2350 firmware |
| `tone-trixter/blog/` | `tone-trixter` (public) | the build-log site, both platforms |
| `tone-trixter/private/` | `tone-trixter-private` | bench docs, debug sessions, per-build BOMs |
| `../electronics-inventory-private/` | `electronics-inventory-private` | parts stock, orders, receipts |

Debug material and work-in-progress go in the **private** repo. Only finished, polished stories
get published to the blog.

## Hardware

**Daisy Seed3** — STM32H750, Cortex-M7 @ 480 MHz, 64 MB SDRAM, USB-C. Pin-to-pin compatible with
the earlier Daisy Seed, so external circuitry is unchanged.

Codec is the **TI TAC5242**: 32-bit / 192 kHz, −120 dB noise floor. On the RP2350 build the ES8388
was a real part of the noise budget; here the codec is not, and **the analogue front end sets the
noise floor.**

**A front-end buffer is required** — the Daisy's codec input is line-level and the K&K pickup is
high-Z (≥1 MΩ), so a buffer sits in front of the ADC exactly as on the Pico build.

⚠ **THE FRONT END IS THE OPA1642 OP-AMP DAUGHTER, REV D — NOT THE JFET.** Decided 2026-09-11 on
the strength of a measured A/B on 2026-09-01 (9 V, both at unity, bracketed): the op-amp won **every
axis** — hiss +3.2 dB (4.9 floor-corrected), HF +2.2 dB, THD 0.036 % vs 0.058 %, mains, and
manufacturability. That **reversed** the July 5 V verdict, which had been measured with the op-amp
at ×2.11 gain and 1.1 V past its common-mode ceiling, i.e. distorting. The JFET's penalty is its
**3.2 MΩ gate-bias divider** against the op-amp's 1 MΩ input — thermal noise ∝ √R, predicted
5.05 dB, measured 5.07 — the price of the operating point that bought it headroom.

⚠ **Rev D specifically:** `Rb1 1 MΩ / Rb2 470 kΩ` (Vref ≈ 2.73 V, ratiometric), unity gain, on the
9 V rail. Rev C's Vref of 4.5 V put the **CM ceiling** at 1.00 V, *below* the ADC's 1.35 V — the
buffer clipped first. Rev D moves that to +2.2 dB *over* the ADC, so the converter clips first, which
is recoverable with a pad where buffer clipping is not. ⚠ **Buffer crossover rail = 7.79 V** — below
it the buffer becomes the clipping element again. Relevant to battery operation.

**Measured on this board, 2026-09-11** (battery, farm bench): electronics floor **≈ −94 dBFS**
(instrument-corrected; the GC-8 sits at −95.2), connected-input floor **−59.7 dBFS** — all of it
mains pickup below 200 Hz at the high-Z node — SNR **51.2 dB** at reference. ⚠ **Above 2 kHz the
shorted and connected inputs are identical**: nothing in the signal path contributes measurably.
The noise you can measure is the input path, and shielding is what addresses it.

The v1.6 JFET daughter is retained as a **spare**, socket-compatible. The connector pinout is frozen
and shared. Design docs, both A/B sessions and the baseline live in the private repo.

**Debug header:** on the Seed3 the JTAG/SWD header is an *unpopulated through-hole footprint* — a
header must be soldered on before ST-LINK SWD debugging is possible. Flashing over USB DFU needs
no header and no probe.

## Environment

| Tool | Status |
|---|---|
| `arm-none-eabi-gcc` | ✅ 12.3 at `/Applications/ArmGNUToolchain/12.3.rel1/arm-none-eabi/` |
| `dfu-util` | ✅ `/opt/homebrew/bin/dfu-util` — this is the normal flashing path |
| `cmake` | ✅ `/opt/homebrew/bin/cmake` |
| `openocd` | ❌ **not installed** — needed only for ST-LINK SWD step/breakpoint debug |
| libDaisy | ✅ `/Users/dylan/dev/sdk/daisy/libDaisy` — ⚠ **branch `seed3-updates`, pinned to `e1f740a`** |
| DaisySP | ✅ `/Users/dylan/dev/sdk/daisy/DaisySP`, built |

## ⚠ APP_TYPE = BOOT_SRAM — the app does NOT run from internal flash

The STM32H750 has only **128 KB of internal flash**, and the ported DSP chain overflows it: the
diagnostics alone were ~102 KB, and `dsp_chain` + the FFTConvolver add ~40 KB more.

`APP_TYPE = BOOT_SRAM` runs the app from **480 KB of internal SRAM** instead — currently **~24 %
used**. Chosen over `BOOT_QSPI` because code runs from fast internal SRAM rather than external
flash, which matters for a convolver.

⚠ **ONE-TIME SETUP, required before the first flash:**

```
make program-boot      # installs the Daisy bootloader (needs the board in DFU)
```

After that `make flash` works as before. ⚠ Startup is slightly slower — the bootloader copies the
app into SRAM first. And hold-to-DFU now uses `BootloaderMode::DAISY`, not `STM`: jumping to the
STM ROM bootloader would bypass the Daisy bootloader the app depends on.

## The ported DSP chain

`dsp_chain.cpp`, `biquad.h` and the HiFi-LoFi **FFTConvolver** compiled for the H750 **with no
changes at all** — the RP2350 implementation was written against `stdio/string/stdlib/math` only.

⚠ **Order matches the Pico: IR convolution FIRST, then the chain** (EQ → Dynamics → Output level).

⚠ **Default boot state is COMPLETE PASSTHROUGH** — `dsp_chain_init(48000, 1.0)` then
`g_dsp_bypass = true`. The pedal always starts transparent, so anything measured at boot reflects
the **front end alone** with no DSP on top. That matters while the analogue path is still being
characterised.

⚠ **And bypass stays unity AFTER a preset loads** (fixed 2026-09-07). It did not used to: the OUT
stage was deliberately left running in bypass (*"level stays"*), so a bypass measurement was the
front end **times the preset's make-up gain**. Any SNR figure taken that way describes the preset,
not the buffer.

⚠ **The IR is NOT embedded.** It lives on the SD card and loads when a preset asks for one, so it
costs nothing until wanted. Boot is IR-less by design, which is why embedding was dropped.

Block size is **64** (1.33 ms at 48 kHz) — FFT convolution needs a real block, not the 4 the
diagnostics used.

⚠ **The Pico's Core-1 tail offload does NOT port.** The H750 is single-core; the convolver runs
inline. It is a 480 MHz M7 with an FPU against a 150 MHz M33, so the budget should be there — but
that is an assumption until measured with an IR actually loaded.

## Audio-module notes live in `audio/CLAUDE.md`

SD card template + presets/IRs, USB drive and USB audio modes, song mode, looper, bit-bang SD
and IR gotchas, recorder + takes, the OLED shim, the menu, backing tracks, tuner/GR meter and
mains hum. That file loads automatically when work touches `audio/`; read it before changing
any of those features from elsewhere (e.g. `main.cpp`).

## Footswitch controls (interim, until there is a menu)

| Control | Does |
|---|---|
| **Encoder — turn** | home: select a preset for the **focused channel** (`A>`/`B>` on the home line; A lists inst presets only) · menu: navigate |
| **Encoder — DOUBLE-CLICK** (home) | **toggle channel focus A ↔ B** (2026-12-07). Zero added latency: the 1st click opens the menu as always; a 2nd click within 350 ms with no turn closes it and flips focus. The menu (`MAIN A inst` / `MAIN B voice`), preset/IR/IR-dry/BYP rows and stage list all follow focus |
| **Encoder — short press** | home: open the menu · menu: select. Also prints the full report |
| **Encoder — PRESS + TURN** | **quick volume** (2026-12-06): HP volume overlay; while it is up (2 s after the last touch) a plain turn keeps adjusting and a **click steps HP → BK → CH1 → CH2 → HP** (bottom row shows the order, live one in `[ ]`). **CH1 = the preset's `out.level`** (its own 0..2 / 0.05 range; does nothing while BYPASSED — the overlay says so), **B = CH B's `b.out.level`** (since 2026-12-07; was `ch2mon`). Works on home + song screens, **including song PLAY**, and **inside the menu** (plain turn/click still navigate there; a press that turned never selects the row). A press that turned is never a click/stats/DFU hold; turns in the first 120 ms of a press are dropped (push-rock). ⚠ BK level + out.level are LIVE preset values — the next preset load resets them (copy a dialled value from `dump` into presets.txt); ch2mon persists until reboot (`config.txt ch2mon:` is the power-on default). Takes play at unity and ignore BK. All of them feed the recording (it taps MAIN); HP volume does not |
| **Encoder — hold 2 s** | **stats screen** (bk ring/underruns, cpu, flush, loop) · short click to leave |
| **Encoder — hold 5 s** | enter DFU |

⚠ **DFU uses `DAISY_INFINITE_TIMEOUT`, not plain `DAISY`.** Plain `DAISY` leaves the bootloader's
normal window — a few seconds — then jumps to the app, so you lose the race and hold the switch
again. Infinite parks it in DFU until something flashes it: no window to miss, no number to tune.
⚠ The cost is that an accidental entry sits there until a power cycle, which is acceptable given it
takes a deliberate 5 s hold to get there.

⚠ **DFU moved from a 2 s to a 5 s hold (2026-09-09).** It is barely used — the normal flow is
`make flash-wait` then a power cycle — so it has no business owning the short end of the hold, where
the gestures you actually reach for live. ⚠ And the countdown used to start at **400 ms**, which
swallowed every longer gesture and then said *"release to cancel"*, so a long press appeared to do
nothing but threaten DFU. Each zone now announces itself on the panel.
| **Bypass footswitch** | toggle the whole chain — the A/B this project turns on |
| **Tuner footswitch** | toggle the tuner |
| **LEFT + RIGHT held together 0.8 s** | **toggle an SD recording take** — start when idle, stop when recording; any mode. See *SD recording* |

⚠ **The record chord suppresses everything else** from the moment both feet are down until both are up
(taps on release, the 0.8 s song-mode holds). The first foot's press edge has already run and is
**undone the instant the second foot lands**: the left's bypass flip (normal mode), or a right looper
press (looping song). ⚠ A right press that started/stopped a **backing** song in PLAY cannot be undone —
land LEFT first there. (Briefly on 2026-11-29 left press was bypass in every mode and a right press
stopped a take; both REVERTED the same day so song select / loop stop keep the left taps.)

⚠ Preset selection moved from the tuner footswitch to the **encoder**, which is what the encoder is
for, and frees the tuner switch to do its actual job. Cycling presets on a footswitch was a stopgap
that existed only because there was no other way to reach a preset with an IR.

⚠ **The `default` preset names no IR by design**, so at boot there is nothing to load and the OLED
shows `ir-`. Cycling with the tuner switch is the only way to reach a preset that has one. That is
not a fault — it is why preset cycling had to exist before the IR could be heard at all.

⚠ **Preset switching is NOT audio-safe, deliberately.** Reading a WAV off the card blocks for a few
hundred milliseconds and the convolver is re-initialised under a running callback — the Pico records
the same "multi-100 ms dropout". `g_ir_active` is cleared **first** so the callback stops touching
the convolver before it is re-initialised. ⚠ Never call `SelectPreset()` from the audio callback.

⚠ **Three fixed caps on the card's contents, all now with a `!!` warning when hit** (each bit us
silently once): `TT_MAX_SONGS` **96** (was 16 — the set list reached 22 on 2026-09-21 and songs 17+
vanished; 48 → 96 on 2026-12-01 at 46/48, with the song tables moved to **SDRAM** — DTCM was 94% full, now 88%), `BACKING_MAX_FILES` **96** (was 16, then 48 until 2026-10-28, 64 until 2026-12-31 at 62 files), and the 32 kB read buffer below. Whenever the card can
hold more of a thing than a fixed array, it must say when it fills.

⚠ **The card files are read into one 32 kB buffer, and a longer file is TRUNCATED SILENTLY** — the last
preset just inherits `default` for every key past the cut, while its early keys (name, ir) look fine.
Bit on 2026-09-18 at 8 kB: `slg110s` loaded the garrison IR with default EQ/comp, and the console
`dump` was the only thing that showed it. The reader now prints `!! … TRUNCATED` when it happens;
comments count toward the size.

⚠ **Installing presets is not the same as reading them.** `tt_store_load()` reads the card;
`dsp_chain_install_presets()` hands them to the chain. Without the second call
`dsp_chain_find_preset()` searches the built-in table and returns −1 for every name on the card —
which silently produced "3 presets, no IR" for a while. If the named boot preset is missing, fall
back to the **first** rather than to none.

## ⚠ libDaisy gotcha: System::GetUs() wraps every ~21.5 seconds

```c
uint32_t GetUs() { return GetTick() / (GetFreq() / 1000000); }
```

`GetTick()` is a 32-bit hardware counter. Divided down to microseconds it **wraps roughly every 21.5
seconds**, and because it is a *divided* counter it does **not** wrap cleanly at `2^32` — so ordinary
unsigned delta arithmetic is wrong across a wrap. Observed 2026-09-06 as a period reading of
`4273494460` µs, i.e. a 21.5 s jump backwards.

**Rules:**
- ⚠ Use **`System::GetNow()`** (HAL_GetTick, clean milliseconds, wraps at 49.7 days) for anything
  longer than a few seconds, or for any duration that might straddle a wrap.
- ✅ **The foreground instrumentation now uses `tt_shim_now_us()`, not `GetUs()`** (2026-09-06), so
  `w=` should read **0**. A non-zero `w=` after this means a genuinely long stall, not a rollover.
- `GetUs()` is still fine for genuinely short intervals, but **discard implausible results** rather
  than reporting them.
- ✅ **`tt_shim_now_us()` no longer uses `GetUs()`** (fixed 2026-09-06). It accumulates raw
  `GetTick()` deltas into a 64-bit counter, so the microseconds it returns roll over cleanly at
  `2^32` and delta arithmetic is correct. ⚠ It is **foreground-only** — the static state is not
  reentrant. `backing.cpp` and `sd_spi.c` are the only callers.
  The bug it fixes was not cosmetic: `backing_service()` bounds its work with
  `(time_us_32() - t0) < SERVICE_BUDGET_US`, and across a `GetUs()` rollover that went true
  immediately, so **once every 21.5 s the backing track was starved for no reason**. It also
  produced `max service=4273495447 us` in `bk stat`.

## Terminal commands

⚠ Restored from the RP2350 build. `dsp_chain_command()` was already ported and implements the whole
stage/param language — it only ever needed a line of text delivered to it. Board-level commands sit
in front of it in `HandleCommand()`.

`help` · `status` · `presets` · `bypass on|off` · `tuner on|off` · `gr on|off` ·
`bk` · `bk <n>|off` · `takes` · `take <n>|off` · `bklevel <0..2>` · `lplevel <0..2>` ·
`fsend <path>` · `reamp` · `reampmix <live> <reamp>` ·
`phantom on|off` · `focus [a|b]` · per channel (`a.` / `b.` prefix): `preset` `ir` `irs` `iron` `irdry` `irnorm` `irtaps` `byplevel` `compauto` `cgr` + every stage `a.eq.mid_gain 3` / `b.reverb on` · CH B: `b.meter` ·
`usbstat` · `heartbeat on|off` · `drive` · `dfu` — plus every `dsp_chain` command.

⚠ **CH B CHAIN (2026-12-07) — CLEAN BREAK, no backward compatibility.** Every chain setting and channel command
is now **prefixed `a.` / `b.`** (`a.eq.mid_gain`, `b.preset busk-vox`); unprefixed stage commands are rejected.
`ch2`→**`b.meter`** (raw input); config `boot_preset`→**`a.preset`** (+ `b.preset`),
songs `preset:`→**`a.preset:`** (+ `b.preset:`). Old keys print a "renamed" warning. A preset's **`kind:`** (inst /
voice / ref) fixes CH B's structure — see `audio/dsp_chain.h` and [[project_chb_chain_design_2026-12-07]].
⚠ **48 V NEVER TURNS ON BY ITSELF** (builder, 2026-12-07 — cycling presets with a dynamic/ribbon plugged in must
not energise it; a delay is not a safeguard). A preset load can only turn phantom **OFF**; `phantom: on` marks it
**wanted** (home `48V? menu`, song screen `48V? arm in menu`). ON = MAIN menu **48V** row → confirm screen (opens on
**NO**) → YES, or console `phantom on`. It stays on only across a direct switch to another preset that also wants
it. Boot / return-from-Sync / song picks never energise it. Bypass bypasses **both** channels. ⚠ The **studio still speaks the old commands**
— its update is a separate session.
⚠ **NO CH B TRIM / MIX (builder, 2026-12-07).** `ch2gain`/`ch2mon` (briefly `b.trim`/`b.mix`) were **REMOVED**: both
channels are `in.level` → chain → `out.level`, summed into MAIN at unity; every level lives in the preset. An unused
CH B is **`kind: off`** (power-on default; `b.preset` missing/unknown = off) — an empty XLR is ~+30 dB of preamp
hiss. `ref` uses only `b.in.level` and is never summed. Quick-volume **B** = `b.out.level` (resets on preset load,
like A). The text below about ch2gain/ch2mon is **historical only**.

⚠ **`ch2gain <g>`** is the **CH B input gain** (default 1.0): scales the raw AIN2 into USB ch4/5 **and
recordings** + the `ch2` meter (one `g_chb = in[1]*g_ch2_gain` buffer, reused by the USB push, the
peak readout and `ch2mon`). Persisted as a GLOBAL default via `config.txt` `ch2gain:` (not per-preset —
it's a hardware channel balance), applied on every card (re)load; also printed in the `dump` board
section as `ch2gain`. The studio's **CH B tab** drives it live and seeds its slider from the dump.
⚠ **`ch2mon <g>`** sums CH B (post-`ch2gain`, raw — no DSP) into the **MAIN** mix, so it reaches the out
jack, the headphones **and SD recordings** (which record MAIN). Power-on default from **`config.txt`
`ch2mon:`** (2026-11-29; template ships **1.0**); unset = 0 = off. Applied on boot and every card reload.

⚠ **`drive`** reboots the pedal INTO USB drive mode from software (for the studio's one-click Sync),
so the card can be written without the encoder-hold-at-boot gesture. It sets a reset-surviving flag
in an **RTC backup register** (`RTC_BKP0R`) then `NVIC_SystemReset()`s; the next boot checks the flag
(before `StartLog`/any `f_mount`), clears it FIRST, and enters `UsbDriveMode()`. Clearing first means a
crash in drive mode can't loop back into it. The backup register is used (not a no-init RAM var) because
`BOOT_SRAM` re-copies the app into SRAM on every reset but leaves the backup domain alone. ⚠ On the H750
the backup registers live in **RTC**, not TAMP.

⚠ **AUTO-RETURN (v2):** drive mode self-resets back to normal when the host **ejects** the card — no power
cycle. The SCSI layer already records the eject (`START_STOP_UNIT` with LOEJ) as `SCSI_MEDIUM_EJECTED` in
the BOT handle, so `usb_msc_host_ejected()` just READS
`hUsbMsc.pClassDataCmsit[classId]->scsi_medium_state` (no fork of ST's `usbd_msc_scsi.c`); the drive-mode
loop polls it ~4 Hz and `NVIC_SystemReset()`s. The studio's Sync ejects at the end, so it comes back on its
own; power-cycle only if it doesn't.
⚠ **2026-11-27: `usbd_msc_scsi.c` IS NOW FORKED** as `audio/usbd_msc_scsi_tt.c` (Makefile builds it in place of
libDaisy's). First real bench eject: Sync unmounted the card but the pedal stayed in drive mode. ST's
`SCSI_StartStopUnit` REJECTS an eject while the medium is LOCKED (PREVENT ALLOW = 1), so the state never reaches
EJECTED — the fork honours eject locked or not (no physical medium to protect). It also counts START STOP /
PREVENT ALLOW commands, shown on the drive-mode panel row 48 as `md<U|L|E> ss<n>:<byte4> pa<n>:<byte4>`
(`ss…:02` = an eject arrived; `ss0` after an unmount = the host never sent one → the lock theory was wrong).
✅ BENCH-VERIFIED 2026-11-27: Sync → eject → the pedal reset itself back to normal, no power cycle. ⚠ Re-sync the fork if the libDaisy pin moves.
⚠ **SYNC RESUMES WHERE YOU WERE (2026-11-27):** `drive` also saves the current preset NAME + bypass state in
`RTC_BKP8R..16R` (`ResumeSave`). The first normal boot after drive mode restores them (`ResumeTake`, one-shot,
via the audio-safe `SelectPreset`) and prints `back from Sync: restored preset "…"`. Before this, every
Sync came back on `default` in BYPASS, and three takes that day were silently WET = DRY. A cold power-up
loses the backup domain, so boot is still transparent on `boot_preset`, by design. If the preset was
deleted during the Sync, it stays on boot_preset, BYPASSED.
⚠ `irs` lists /tonetrix/ir + current; `ir <name>` loads one LIVE (not saved to the preset — same as the
encoder menu pick) — the studio's IR picker dropdown uses these. `irtaps` streams the loaded IR's raw f32
taps (`g_ir_buf`) over the **non-blocking `fsend` transport** (`FsendStartMem`) — the studio runs them
through the EXACT same `mag_db`→`bucketize`→`smooth_freq` as the wet/dry traces, so the IR overlay matches
them bit-for-bit (peak-hold included). This is the overlay source now. `ircomb` (300-pt pedal DFT, 13
lines) + `irfreq` (24-pt ½-octave DFT, 1 line) are the earlier overlay attempts, now dormant. ⚠ Earlier an
`irdump` that blasted ~80 raw-sample lines in ONE foreground burst dropped the wet/dry stream (the long
`TransmitSync` contends with the IRQ-driven audio IN on the shared USB core) — the fix was the paced,
non-blocking `fsend`/`irtaps` pump (double-buffered `CDC_Transmit_FS`, bounded work per main-loop pass). `iron on|off` gates the IR convolution
for quick A/B (keeps the IR loaded; via `dsp_chain_set_ir_enabled`); `irs` reports it as `en=0|1`. ⚠ The 5 s status **heartbeat defaults OFF**
(2026-11-13) to keep a connected console quiet; `heartbeat on` restores it, `status` prints the state on demand.

⚠ **USB FORMATS (2026-12-14): capture 5 ch × 24-bit (one stream), reamp OUT stereo × 16-bit.** The reamp went
16-bit so the 750 B capture packet fits the FS FIFO (`usb_audio.cpp` `RecarveFifo`, 320/320 words) — the reamp is
therefore no longer bit-exact against a 24-bit DRY (~96 dB, far above a DI's floor). Capture at 24-bit makes the
TAC5242 floor measurable over USB. One input + one output format is fine on macOS; only TWO input streams broke it.

⚠ **USB REAMP OUT — bit-exact digital reamp, WORKING on hardware (2026-11-12).** The host streams a mono
signal INTO the pedal over a new UAC2 **iso-OUT endpoint (IF4, EP 0x03)** and it is summed into the
**chain input**: `chain_in = in[0]*live + reamp*reamp_level` (set with **`reampmix`**: `1 0` normal play,
`0 1` bit-exact A/B — the recorded DRY replayed through the chain exactly as the DSP saw it live, more
faithful than a cable, `1 1` play-over). ASYNC with **IMPLICIT FEEDBACK** (2026-12-14): the audio IN EP 0x83 is declared
attr **0x25** (iso + async + implicit feedback) and the OUT 0x03 async **0x05**, so the Mac paces the reamp from
the IN stream's own packet sizes — ONE timebase. ⚠ Was ADAPTIVE with no feedback (to 2026-12-14): the Mac sent a
fixed 48/frame at the USB clock while the codec runs ~−40 ppm slow, and when input + output were open in one process
(the studio) macOS inserted zeros in waves (~125 runs/s = one per 8 ms block) = the reamp crackle. ⚠ **EXPLICIT
feedback (EP 0x84) FAILED THREE TIMES** (12-10 servo; 12-14 servo; 12-14 MEASURED rate, correct to the ppm): output-
only clean, input+output ~125 gaps/s — the separate feedback EP is a second timebase. That code (plus a
DWT/DSTS codec-rate measurement) was REMOVED 2026-12-14 — history in `375b5e7` / `3cd56e4`. ⚠ 4-byte 16.16 feedback at FS: macOS stops the OUT.
⚠ The composite SOF hook runs TWICE per USB frame — count frames from OTG `DSTS.FNSOF`, not calls. ⚠ The Audio **IAD
interface count must cover IF2+IF3+IF4 (=3)** — under-counting it (left at 2) made the host reject the whole
config = "device not recognised"; the descriptor byte-count (277) + AC wTotalLength (75) must also be exact.
Pieces: `usbd_composite.c` (IF4 + terminals + dispatch), `usbd_audio_in.c` (`tt_reamp_*` OUT ring),
`main.cpp` (inject + `reamp`/`reampmix`). The studio drives it: clip player → pedal reamp-IN, monitor WET →
headphones, auto-`reampmix` on play/stop (see [[project_usb_audio_routing_convention]]).

⚠ **`dump` prints the chain stages AND a `--- board ---` section** (2026-09-27): IR file + taps, `ir.dry`, `ir.norm`, `comp.auto` (both added 2026-11-27 — preset keys the studio's Save preset was silently dropping),
`byp.level`, `bk.level`, `lp.level`, `pga` (stub), preset, bypass/tuner. `dsp_chain`'s own dump only
knows the in/eq/comp/out stages; the IR and everything else live in `main.cpp`, so `dump` is
intercepted in `HandleCommand` to append them. Keys match `presets.txt` so a dumped value is copy-ready.

⚠ **Console readability at boot** (2026-09-27): `StartLog(false)` prints before the host's USB CDC has
enumerated, so early bytes drop (`===$$`) and lines merge. libDaisy's CDC exposes no connect flag, so
the fix is best-effort, not a wait: a **400 ms settle + a run of throwaway newlines** before the banner
(so a mid-enumeration drop lands on blanks, not the banner), and the **5 s heartbeat is deferred a full
interval after any command** (`last_report = now` in the command branch) so it can't splice itself into
`dump`/tuning output. Neither blocks on the host, so battery/adapter boot is unaffected.

⚠ **`printf` reaches the console only because `main.cpp` defines `_write`** (2026-09-18). `dsp_chain.cpp`
is shared with the Pico and reports through `printf`; newlib's default `_write` on the H7 is a stub, so
until then `dump` and every `eq.hi_gain 2`-style echo changed the chain and printed nothing. The hook
buffers a line and hands it to the CDC logger; `setvbuf(stdout, NULL, _IONBF, 0)` after `StartLog()`
keeps it immediate. Foreground only — never `printf` from the audio callback.

⚠ Commands beat the encoder for anything diagnostic: **the output goes to the terminal anyway**, so
having the request there keeps question and answer together, and a keyboard beats a rotary encoder
for typing a parameter value.

The USB RX callback runs in **interrupt context** and does the minimum — copy bytes into a line
buffer, set a flag. Parsing happens in the foreground.

## The bypass footswitch is the A/B control

⚠ Interim, until there is a menu. Boot is passthrough; **pressing the bypass footswitch toggles the
chain** (and the IR with it). That is the comparison this whole project turns on — the same playing,
with and without, switched instantly.

### ⚠ Bypass is TRUE UNITY, so the A/B is level-matched by construction

`dsp_chain_process()` disables **every** stage under bypass, the OUT level included. It previously
kept the out stage running, which was exactly backwards: a body IR **attenuates**, so a preset's out
level exists largely to make that loss back up. Applying the make-up *without* the loss left **bypass
louder than engaged** — measured 2026-09-07 on `tanglewood-slide` as `in −68 / out −58` while
bypassed.

⚠ **A loudness difference invalidates an ear A/B completely** — louder reliably reads as "better",
and no amount of careful listening corrects for it. Unity bypass means that whenever a preset's out
level compensates its IR, the two paths match **by construction**, and the only thing that changes
when you stomp is the processing itself.

⚠ If a preset's out level does *not* match its IR loss the two will still differ — but that is now a
**preset tuning** question, visible in `out.level` and adjustable, rather than a hidden asymmetry
built into the bypass path. `out.level` is the control for it.

## Build and flash

- **Build:** `make` (libDaisy's Makefile flow). Override the SDK path with
  `make LIBDAISY_DIR=/path/to/libDaisy` if needed.
- **Flash:** `make program-dfu` — hold BOOT, tap RESET to enter DFU, then run it.
- **Crash PCs → source, any time later (2026-12-08):** every build gets a unique id (`build_id.c`,
  recompiled each `make`; printed in the banner and the watchdog crash report as `build=<id>`). Every
  `program-dfu` — so `make flash-wait` too — first copies the ELF to **`elf_archive/<id>.elf`**
  (gitignored, local only). Resolve a reported `stuck PC=` with
  `arm-none-eabi-addr2line -fe elf_archive/<id>.elf 0x<PC>`. The 2026-12-07 14:28 build (before ids) is
  `elf_archive/20261207-142800-pre-buildid.elf`.
- **Watch:** `screen /dev/tty.usbmodem* 115200`. ⚠ The diagnostics call **`StartLog(false)`** — they
  never wait for a terminal. The verdict is **re-printed every 5 s** in the monitor loop, so a console
  attached at any time sees the state.

  ⚠ **Do not go back to `StartLog(true)`.** It blocks until a PC opens the port, so on a 9 V supply
  with no USB the board hangs before the diagnostics run at all — which makes the onboard LED useless
  as a "did it boot" indicator on adapter or battery power. Cost bench time 2026-09-05.

### LED boot signal

- **6 fast flashes** immediately after `Init()` — booted. Deliberately before anything that can block
  or fail, so it works with no console attached.
- **then 1 Hz** — reached the monitor loop, all checks ran.
- ⚠ **Flashes but no 1 Hz** = hung between `Init()` and the loop, which points at the I²C init — the
  only hardware touched in between.

Verified 2026-09-05 on **both** USB and 9 V-jack power.
- **Debug:** ST-LINK over SWD needs the debug header soldered **and** openocd installed.

### ⚠ libDaisy must be the `seed3-updates` branch

**Seed3 support is not on main.** Main's `BoardVersion` enum stops at `DAISY_SEED_2_DFM` and the
tree contains no TAC5242 reference at all, so a stock libDaisy configures the wrong codec.

The branch adds `DAISY_SEED_1_2` and `DAISY_SEED_3` in a small, focused diff (~76 lines over
`daisy_seed.h/.cpp`, `sai.h/.cpp`). **Pinned to `e1f740a` (2026-08-06, "add 192kHz samplerate to
sai")** on a local branch `seed3-pinned`, because an unmerged branch can be rebased or force-pushed
underneath you. Do not track the branch tip.

⚠ Note the pin is slightly *behind* main — it loses main's post-Aug-6 commits, which at the time of
pinning were a README change and a TCA9534 driver. Neither matters here.

**Seed3 is detected at runtime**, not by a compile-time define: `CheckBoardVersion()` reads `PH6`
tied to GND. So the first diagnostic is simply "does the board say Seed3".

⚠ **There is no TAC5242 driver in libDaisy.** The built codec drivers are `ak4556`, `pcm3060` and
`wm8731`; the branch comment says the Seed3 shares Seed Rev4's SAI configuration. The codec is
therefore hardware-strapped, not software-configured. Do not go looking for a codec init call.

## Bring-up diagnostics

`main.cpp` runs a boot report then a live input monitor. Each check answers one question and
reports pass/fail on its own, so a failure points at a specific joint:

1. **Board identity** — must report Daisy Seed3.
2. **I²C1 bus scan** — expects exactly `0x3C`. This proves the OLED's converted links, its address
   strap and both cut-and-jumper power runs **without any display driver**: a blank screen cannot
   distinguish a bad link from a driver bug, but an address answering can. If `0x3D` answers
   instead, the DC strap went to +3V3D rather than ground.
3. **Digital inputs** — encoder A/B/SW and both footswitches, all active-LOW with internal
   pull-ups, reported idle-state first and then as live edges.
4. **microSD** — bit-banged SPI **CMD0**. ⚠ Bit-banged deliberately: the breakout's fixed pin order
   matches no hardware SPI instance (§3b). Exercises CS/SCK/MOSI/MISO in one shot, and the failure
   modes are distinguishable — `0x01` bus good · `0xFF` no card or CS/SCK/MOSI not arriving ·
   ⚠ `0x00` **MISO stuck low**, which on the Pico build was a solder bridge misread for hours as
   "card not responding" ([[project_sd_card_pinout]]). Meter D6 to GND before suspecting the card.

### Reporting: OLED, periodic line, on-demand detail

The board reports three ways, because no single one is reliable:

| Route | When it matters |
|---|---|
| **OLED** — 8 lines, refreshed 2 Hz | ⚠ the only readout with **no cable attached** — what you use once the enclosure is closed |
| **Periodic serial line**, every 5 s | live state while a console is attached |
| **On-demand report** — *short press the encoder switch* | the full detail, with live input states |

### Encoder switch = the control surface during bring-up

| Action | Result |
|---|---|
| short press | re-print the full report to serial |
| **hold 2 s** | **stats screen** — the panel shows *release for STATS* |
| **hold 5 s** | countdown on the OLED, then **jump to DFU and WAIT** |

⚠ **Hold-to-DFU may be the only way to flash this board.** The Daisy is **under-mounted**, so its
`BOOT` and `RESET` buttons face the perfboard. `System::ResetToBootloader()` removes the need for
them. Then `make flash` builds and programs in one step.

⚠ **It is a convenience layered on the physical buttons, not a replacement.** Firmware that hangs
before the monitor loop never reaches the hold check. The **6 flashes then 1 Hz** LED signal is how
you know the loop was reached and hold-to-DFU is available.

### ⚠ The repeating summary line IS the report

`StartLog(false)` means the board prints its boot report **before USB CDC enumerates on the host**,
so that output is routinely lost or garbled (`===========$$`). Everything a person needs to read must
appear in the **5-second summary line**, which repeats. ⚠ **Adding a check without adding it to that
line makes it invisible in practice** — exactly what happened when the SD test was first added.

### ⚠ The OLED's RESET must be driven

`RES` (D13) is **active low**. Left as an unconfigured input it floats and the SH1106 comes out of
reset — or does not — differently on each power-up. That was masked until 2026-09-05 by
`StartLog(true)` blocking for seconds; switching to `StartLog(false)` exposed it as an intermittent
that **jiggling could not reproduce, because it was never mechanical**. The firmware now asserts
reset, holds 10 ms, releases, waits 50 ms, and leaves the pin **driven high**. ⚠ A longer delay would
also have "fixed" it and would have been the wrong fix — the delay was the disguise, not the cure.

⚠ The encoder is quadrature: one detent moves **both** A and B. Seeing only one is the signature of
a single bad joint, which is why edges are reported raw rather than decoded at this stage.

### ⚠ The idle loop runs hot, and the obvious fix breaks the USB console

**`System::Delay()` is `HAL_Delay()`, which BUSY-WAITS** — it spins at full clock and reduces
nothing. Measured on the 2026-09-05 bring-up, Seed3 standalone, polling five GPIOs and nothing else:

| Idle loop | STM32H750 | USB console |
|---|---|---|
| `System::Delay(1)` | **painful to touch** | ✅ stays connected |
| `__WFI()` | **slightly warm** | ❌ `screen` disconnects at loop entry, every time |
| bootloader (DFU) | cool | n/a |

The bootloader reading proves the heat is the **application, not the board**. Factory-soldered
headers had already made a solder bridge unlikely, so it was never a short.

**Current state: `System::Delay(1)`, heat accepted.** During bring-up a diagnostic that disconnects
is worse than one that runs warm.

⚠ **UNRESOLVED — why `__WFI()` kills the CDC.** libDaisy's USB suspend callback sets `SLEEPDEEP` and
`SLEEPONEXIT` (`src/usbd/usbd_conf.c:314`), which would turn `__WFI()` into STOP mode and gate the
USB clocks. That was the obvious culprit, but **clearing both bits immediately before `__WFI()` did
not fix it** — so the real cause is still unidentified. Do not re-try `__WFI()` assuming SLEEPDEEP
is the answer; it has already been ruled out.

⚠ **REVISIT once the OLED works.** The serial console is only the primary interface while there is
no display. Report diagnostics to the screen instead and `__WFI()` becomes viable again — which
matters, because the DSP chain will spend the thermal headroom this would have bought.

⚠ `Init()` already defaults to **400 MHz**, not boost's 480, so there is no clock win available.
`__WFI()` also idles the **core only** — PLLs, peripherals and the 64 MB SDRAM that
`DaisySeed::Init()` brings up unconditionally keep running regardless.

**Do not copy the RP2350 debug setup.** The Pico build's `openocd.cfg` carries a `gdb-attach` hook
that resumes core1, working around core1 freezing in `__wfe()` when a probe attaches. The H750 is
single-core; that whole problem and its workaround do not apply here.

## What carries over from the RP2350 build

- **Analogue front end** — unchanged, see above.
- **DSP chain** — the biquad EQ / compressor-limiter / 512-tap IR convolution design ports to
  libDaisy + DaisySP (C++). The Pico implementation is in `tone-trixter/pico/audio/`.
- **Bench conventions** — dated debug-session directories with a README per investigation, capture
  filenames that state the setting and the observation, colour-blind-safe plots (distinct dash
  patterns and direct end-labels, never colour alone).

## What to be careful about

- **Sample rate must match end to end.** On the Pico build a 96 kHz double-speed codec setting
  silently ran the convolver at 2× budget and played a 48 kHz IR an octave high. Verify the codec
  rate, the block size and the IR rate agree before trusting any audio result.
- **Builder is colour blind** — meter every resistor value with a DMM, never read colour bands.
