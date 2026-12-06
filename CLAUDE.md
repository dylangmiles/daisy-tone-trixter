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

## The SD card template lives HERE now — `sdcard_template/`

`config.txt`, `presets.txt`, `songs.txt`, IR WAVs, backing tracks (~10 MB, WAVs under LFS). Sync it to
the card with the pedal in USB drive mode:

```
rsync -rtv --size-only --exclude .DS_Store --exclude README.md sdcard_template/tonetrix/ /Volumes/VOLUME1/tonetrix/
```

⚠ **Moved from `pico/sdcard_template/` on 2026-09-14, and the reasoning inverted with it.** While both
pedals were being built the template lived once, under `pico/`, so one physical card could not drift
between two firmwares. The Pico build has stopped, so the copy there is now a **frozen snapshot that
still works with the last Pico firmware**, and this one is the live artifact: it evolves with the
Daisy (song mode, and whatever a song becomes) with **no obligation to stay Pico-readable.**

### ⚠ `bk.level` is a Daisy-only preset key

`presets.txt` may carry `bk.level = <0..2>` per preset (backing-track level). **The Pico's parser
ignores unknown keys**, so the card stays readable by both pedals.

⚠ **This is a DELIBERATE, ACCEPTED fork** (decided 2026-09-06) — `dsp_chain.h` and `tt_store.cpp`
differ from the RP2350 copies here and are **not** to be reconciled. Do not "fix" the divergence.
The shared-source rule that governs `sd_spi.c` and `menu.cpp` does not extend to this key: the cost
of the fork is bounded because the card format stays compatible in both directions, which is the
property that actually matters when one physical card feeds both pedals.

⚠ `bk_level` of **0 means "not specified"**, not "silence". The built-in preset table predates the
field and zero-initialises it, so treating 0 as a real level would mute the backing track on every
preset that has not opted in.

## SD card: presets and IRs

Ported from the RP2350 build: `sd_spi.c` (bit-banged SPI), `sd_diskio.c`, `tt_store.cpp` (preset
parsing) and `wav_load.c`. ⚠ **Everything here is OPTIONAL** — no card, no presets, no IR, and the
pedal still boots and passes audio. A missing SD card must never be the difference between a working
pedal and a dead one.

### USB drive mode — the card never leaves the box

**Gesture: hold the encoder switch while applying power.** `BootGestureUsbDrive()` in `main.cpp`
reads the switch twice, 30 ms apart, after the pull-up settles, and `UsbDriveMode()` then runs
instead of the pedal: display, `sd_init()`, the MSC device — no console, no audio, no FatFs, no
encoder sampler. The panel shows the card size, whether the host has connected, and read/write/error
counts; the LED goes solid on activity. **The only exit is a power cycle.**

⚠ **Two rules, both structural.** (1) Decided *before* `StartLog()` — the CDC console and the disk
share the one USB port, and whichever claims it first wins. (2) Entered before `f_mount` and never
left live — the host holds raw block access and caches it; a pedal that was ever both a FatFs client
and a USB disk in one power cycle corrupts the card.

Pieces: `audio/usb_msc.{h,cpp}` (start + status), `audio/usbd_msc_storage.c` (the MSC class's
read/write table onto `sd_spi.c`, called **from the OTG interrupt**), `audio/usbd_desc_msc.c` (own
VID:PID `0483:5750`, "Tone Trixter SD Card", device class 0 — libDaisy's set declares a CDC device),
and the four ST MSC class files pulled into the Makefile. `sd_spi.c` gained `sd_write_blocks()`
(CMD25, one path for n ≥ 1) and its data-path timeouts became **iteration-bounded** — a clock-based
timeout inside the USB ISR never expires because SysTick is masked there. FatFs stays read-only.

Expect ~250 kB/s: the bit-bang is the ceiling, one 512-byte block per MSC transfer. Mounting takes a
few seconds: the bootloader's 2 s DFU window comes first, then the host enumerates a removable disk.
The first time a Mac sees the device it asks **"Allow accessory to connect?"** — say yes.

⚠⚠ **Two things that took an evening to find, both invisible from the code:**
1. **USB must be initialised before the display, the I²C bus and the SD card.** With any of them
   ahead of it the host saw nothing, or a half-enumerated device with no strings. Bisected with the
   CDC console standing in for the disk at three points in the path; mechanism not identified.
2. **The OTG_FS core stalls whenever the CPU sleeps unless
   `__HAL_RCC_USB2_OTG_FS_ULPI_CLK_SLEEP_DISABLE()` has been called.** CubeMX emits it; libDaisy
   does not, and never needed to because it never sleeps. Drive mode idles in `__WFI`, so the one
   attempt that worked was the one where the host happened to enumerate during the init delays,
   before the first sleep. Symptoms were `fn0` (idle bus) or `fn` stuck with `st1` (stopped
   answering mid-enumeration). `usb_msc_start()` now calls it; `usb_msc_diag()/diag2()` remain for
   the next time (device state, VBUS seen, frame number, DCTL/GCCFG/GUSBCFG/PWR).

### USB audio interface mode — the Trixie as a USB soundcard INPUT (Phase 1, 2026-11-09)

⚠ **BUILT + compiles, NOT yet bench-tested.** One-way record (pedal → Mac), class-compliant UAC 1.0,
no driver on macOS. First half of "audio + control interface over USB"; the control half (a Mac
tone-shaping GUI driving the chain over CDC) is Phase 2.

**Increment 2 (2026-11-10): now a COMPOSITE Audio+CDC device, ALWAYS-ON — no gesture.** Plug USB and
it enumerates as a 5-in soundcard **and** the serial console at once (device class 0xEF/IAD, PID
0x5752, product "Tone Trixie", mfr "Dylan Miles"). `usb_audio_start()` replaces `StartLog()` at boot
unconditionally; the composite's CDC half **is** libDaisy's CDC (so the logger, `CDC_Transmit_FS` and
`UsbRx` — the whole console + command set — work unchanged), and the audio rides EP 0x83 alongside.
Enumerates as **5-in** / 48 kHz / **24-bit** (`AUDIO_BITS = 24U` in `tt_audio_stream.h`; brought up at 16,
flipped to 24 once it enumerated). 24-bit is the deliberate standing choice: the floor to measure is the
TAC5242's −120 dB, which 24-bit (−144) captures with margin where 16-bit (−96) could not. 32-bit is
impossible on FS (6 ch × 4 B × 48 = 1152 B/frame > the 1023 iso cap) and would measure nothing more.

⚠ **5-ch since 2026-11-22 (`74896d6`) — CH B landed.** MAIN was collapsed from the pointless ch1/ch2 dup to
**mono** to free the channel room CH B dry/wet needs at 24-bit (the FS core can't carry 6 ch × 24-bit). The
FS FIFO was re-carved for the 750 B audio packet (Rx `0x50→0x38`, CDC-data `0x20→0x18`, audio `0x98→0xBC`/188 w
= 316 ≤ 320 — ⚠ the **RxFIFO is now the tight one** at 56 w, min ~54, stressed only when a studio reamp OUT
streams at the same time). `AUDIO_CHANNELS` drives the descriptor bNrChannels + max-packet, and the UAC2
descriptors are fixed-size, so the channel bump needed **no** `CFG_SIZ`/`wTotalLength` change.

| USB ch | Carries |
|---|---|
| 1 | **MAIN** — the full mix out to the jack (processed + looper + backing) — **MONO** |
| 2 | **CH A DRY** — raw piezo, pre-DSP (`in[0]`) |
| 3 | **CH A WET** — processed guitar only, no looper/backing (`g_usb_wet`, snapshot after `dsp_chain_process`) |
| 4 | **CH B DRY** — raw CH B input (`in[1]` = AIN2: mic / hi-Z / stomp box) |
| 5 | **CH B WET** — processed CH B · ⚠ **PLACEHOLDER = dry (`in[1]`)** until a CH B DSP chain exists |

⚠ **This is the "studio / recording" multichannel mode.** A 2nd USB mode — plain **2-ch stereo "streaming"**
(phones etc., likely no CDC/reamp) — is planned as a separate descriptor selected at boot with a USB replug
(drive-mode pattern), **not built yet**. ⚠ The **studio app must be updated** to open the 5-in device + map
ch4/5 to CH B (studio session); it was hardwired for 4-ch.

Pieces: `audio/usb_audio.{h,cpp}` (composite start + FIFO re-carve + status/push), `audio/usbd_composite.c`
(composite class + config descriptor), `audio/usbd_desc_composite.c` (device + strings, PID `0x5752`),
`audio/usbd_audio_in.c` + `audio/tt_audio_stream.h` (SPSC ring in `.sdram_bss`, iso-IN drain, alt handling
the composite calls). The callback taps dry/wet/master and `usb_audio_push()`es them to the ring the OTG
IN interrupt drains. (Phase-1 `usbd_desc_audio.c`, PID 0x5751, is superseded and out of the build.)

⚠ **The pedal is the clock master, so the iso IN endpoint is ASYNCHRONOUS** — ~48 samples/frame
nudged ±1 to centre the ring. No feedback endpoint (that is an OUT-sink concern), no resampler.

⚠⚠ **The FS FIFO is re-carved** (`usb_audio.cpp:RecarveFifo()`): libDaisy's default fills all 320
words (Rx `0x80`+Tx0 `0x40`+Tx1 `0x80`), with no room for a 4th IN endpoint. After `USBD_Init` and
before `USBD_Start` we re-call `HAL_PCDEx_Set*FiFo` (each recomputes its start address from the live
registers): **Rx 0x50 / Tx0 0x20 / Tx1 CDC-data 0x20 / Tx2 CDC-cmd 0x10 / Tx3 audio 0x98 = 312 ≤ 320**.
Tx3 (152 words = 608 B) is sized for the 24-bit worst case, so flipping `AUDIO_BITS` needs no FIFO change.

⚠⚠ **THE COMPOSITE GOTCHA that cost a bench cycle (2026-11-10): `USBD_MAX_NUM_INTERFACES`.** ST's
`USBD_StdItfReq` (usbd_ctlreq.c:181) gates **every** interface request with
`LOBYTE(wIndex) <= USBD_MAX_NUM_INTERFACES`, and libDaisy ships that macro = **1**. So the host's
`SET_INTERFACE(IF3, alt=1)` — the request that *starts* the audio stream — was **stalled by the core**
before reaching the class. Symptom: device enumerates (CDC + 4-in both show up) but recording fails
with "Internal PortAudio error". It's why Phase 1 worked (audio was IF1 ≤ 1) and composite didn't
(audio is IF3). The macro is defined **unguarded**, so `-D` can't override it; its ONLY use in the
whole core is that one comparison. Fix without forking libDaisy: `audio/usbd_override/usbd_conf.h` is a
byte-identical shadow with the value bumped to **8**, placed first on the include path
(`-Iaudio/usbd_override`), and the Makefile recompiles `usbd_ctlreq.c` in-app so it picks it up (the
shared include guard makes the shadow win; our `usbd_ctlreq.o` shadows libDaisy's at link). ⚠ Re-sync
the shadow if libDaisy's pin moves. (`USBD_CoreFindIF` returns 0 in the non-composite build, so the
request then routes to our one class.)

⚠ **No libDaisy fork.** The device is created on libDaisy's own `hUsbDeviceFS`; `usbd_composite.c` is a
single class that dispatches each USB callback to ST's `USBD_CDC` vtable (classId 0 — `CDC.Init` opens
0x81/0x01/0x82 because `USBD_CoreGetEPAdd` is `#ifdef USE_USBD_COMPOSITE`, off here) or to the
`tt_audio_*` ops (`usbd_audio_in.c`). `EP0_RxReady` is forwarded to CDC (SET_LINE_CODING needs it).
The audio streaming logic moved to `usbd_audio_in.c` + `tt_audio_stream.h`; the ring is now int32 at
24-bit scale and `SendFrame` packs 2 or 3 bytes per `AUDIO_BITS`.

⚠ **Power = 9 V jack, USB data-only** (USB power puts the front-end Vref out of spec). Reuses the
drive-mode USB lore: voltage detector + ULPI-sleep-disable in `usb_audio_start()`, idle stays
`Delay(1)` not `__WFI`. Bench guide + failure modes:
`private/docs/debugging/daisy_usb_audio_2026-11-09/README.md`. ✅ **V2 (two inputs) DONE 2026-11-22 (`74896d6`)
— 5 ch** (MAIN mono + CH A dry/wet + CH B dry/wet; see the channel table above).

### Song mode — a set list on the card

`/tonetrix/songs.txt` (`sdcard_template/tonetrix/`): a song is a **name** and a **backing** track (a
file in `/tonetrix/backing`, or none), optionally with a **preset** override. ⚠ The override is normally
absent: **the preset belongs to the guitar** — set once after plugging in, and the whole set list plays
through it (decided 2026-09-18, so there is not a set list per guitar). Parsed by `tt_store_load()`
alongside presets; count 0 with no file, and nothing else changes.

Three states, footswitches only — **tuner hold steps forward, bypass hold steps back**:

```
NORMAL ──tuner hold──▶ SONG SELECT ──tuner hold──▶ SONG PLAY
   ▲                       │  ▲                       │
   └────bypass hold────────┘  └──────bypass hold──────┘
```

**Left** = the bypass switch, **right** = the tuner switch, as the player faces the pedal. In song mode
they are named by side: the beat-critical action goes on the **right (dominant) foot**, on the **press
edge** (a foot landing is timed like a stomp; a lift is not).

| state | left tap | left hold | right press / tap | right hold |
|---|---|---|---|---|
| **normal** | DSP bypass (press edge) | — | tuner (on release) | → song select |
| **song select** | previous song | → normal | next song | → song play |
| **song play** | *(looper: stop)* | *(looper: clear)* · **long** hold → select | **start / stop** (press edge) · *(looper: rec/play/overdub)* | *(looper: undo)* |

Each step in SELECT keeps the current preset (or loads a song's override), so the sound is audible before committing. Encoder turn steps
songs in SELECT; ⚠ **in PLAY the encoder is disabled** (turn and click — a brushed knob was changing
the song or opening the menu mid-loop); the 2 s stats and 5 s DFU holds still work. Hold thresholds: <0.8 s tap · 0.8–1.5 s hold · ≥1.5 s long hold, each firing
while still pressed. ⚠ **No DSP bypass inside song mode** — bench gesture, normal mode only. **Entering SELECT engages the
chain** (`SongPick` clears `g_dsp_bypass`): a song is a performance, and you should never be on stage in a
song with the pedal silently in bypass. Confirmed deliberate 2026-09-18 (the top line now shows BYP/ON so
it is visible). If it ever needs to move, the commitment point is PLAY, not SELECT. Rewritten
2026-09-14 from the flat first version.

### The looper — `type: looping` (2026-09-14; playing on hardware since 2026-09-15)

`audio/looper.{h,cpp}`, host tests in `tools/host_tests/`. One loop per song, up to **8 layers × 60 s
in SDRAM** (int16, 46 MB of the 64). Every record pass is a **new layer**, summed on playback — nothing
is ever mixed into an existing buffer, which is what makes undo free (drop the top layer; no redo).
The first pass sets the length; an overdub records exactly one loop from wherever it starts and
commits itself. Sits in the callback **after the chain, before the backing mix**: a layer is the
sound the player heard. No dry capture — a looping song on `default` is the dry option.

PLAY, looping song: **right press** = empty→**armed**, armed→rec on the first note (input ≥ −40 dBFS,
from that sample), rec→(scheduled end)→play, play→**overdub armed**, od-armed→overdub on the first
note, overdub→play (early commit), stopped→play · **right hold** = undo a layer, any time (during a
pass: discard it) · **left tap** = stop · **left hold** = clear, only while stopped/empty · **left long
hold** = back to select (discards). ⚠ Every record pass — first or overdub — starts on the **input
threshold, never on the foot** (2026-09-14): the press says "the next thing I play is a new layer".
The first pass uses a fixed −40 dBFS (the room is quiet). An **overdub** cannot: the loop is playing
through the amp and a piezo hears the amp, so its bar is the greater of **−30 dBFS** and the input
floor tracked while armed **+12 dB** — a loud amp raises it by itself. The screen shows that floor
(`OD-AR L2 in -38dB`) so a false trigger can be diagnosed by eye.
Screen (2026-09-15, no switch legend — the switches are labelled on the box): SELECT shows what the song
is made of (`bk blues92` / `loop 100bpm 4 bars` / `loop free tempo`); PLAY of a looping song shows a
state line `PLAY L2 100 2.3` (state · layers · bpm · bar.beat) and, on its own row, **bars × 4 beats**
as cells with the current beat filling as it plays (up to 8 bars; a gap after each bar so the eye
counts bars). 4/4 assumed for now. Playback level defaults to **0.6** — a bed sits under the live
guitar and layers add — with an `LP level` menu row beside `BK level`. The first layer gets a 10 ms
equal-power **crossfade at the wrap**, applied once when the pass closes.

⚠ **A hold REVERTS the press that preceded it** (`looper_unpress()` then `looper_undo()`). The press
fires on its edge, 0.8 s before the hold is known; without the revert, press-then-hold on PLAY
started an overdub and then discarded it — visibly nothing, which read as "undo doesn't work"
(2026-09-14). Requests go through a small FIFO so the two arrive in order.

⚠ **The end press SCHEDULES the end; it never cuts.** "That was the last beat" — the loop must run one
more beat so the last note gets its length before beat one comes round; recording continues to the
computed point and closes there (builder's diagnosis 2026-09-14 after the first cut-at-the-press
version ate the last beat). Where the beat comes from:
- `bpm` + `bars`: fixed length, the pass runs on to it.
- `bpm` alone: the end snaps **up** to the next bar line (never down — down is what lost the beat).
  A **metronome** plays from ARMED through the first pass (1.5 kHz downbeat / 1 kHz beats, ~15 ms,
  synthesised on the output so it cannot arm the loop), aligned to the first note, off once playing.
- neither: the gap between the **last two attacks** is the beat; the loop ends one beat after the last
  attack. One attack or none → ends at the press. bpm shown is that beat (or, failing that, a 4/4
  guess from the length, 60–160 nearest 100).
Leaving the song, or stepping to another, discards the loop.

⚠ **No `memset` in the audio callback.** Zeroing a 5.8 MB SDRAM layer is tens of ms — a certain
glitch on the press that starts recording. Each layer instead tracks how far it was *written*
(`s_written[]`) and reads zero beyond that; the one bounded zero-fill is on the rare early-ended
overdub that did not start at the loop top.

### ⚠ Why bit-banged, and why not libDaisy's FatFSInterface

⚠ **UPDATE 2026-11-27: the Rev A PCB CAN do SDMMC.** It routes all six SD lines to D1..D6 = SDMMC1
(DAT3/DAT2/DAT1/DAT0/CMD/CLK, from the netlist). The text below describes the SUPERSEDED perfboard. An
**experimental native driver** is in `audio/sd_sdmmc.c` (same API as `sd_spi.h`, plus multi-block
`sd_read_blocks`). ⚠ **It is the DEFAULT build since 2026-11-27** (`SD_SDMMC ?= 1`, Makefile); `make SD_SDMMC=0`
gets the old bit-bang SPI driver. Bring-up knobs
are `SD_SDMMC_DIV=8` (12.5 MHz) and `SD_SDMMC_1BIT=1`. Changing any of these flags auto-cleans `build/`, so pass the
same flags to `program-dfu`. Notes:
- It's polled (no DMA, so any RAM works and it's ISR-safe for MSC), with hardware flow control on and internal
  pull-ups on CMD/DAT0..3.
- The bit-bang CMD0 diagnostics (`TestSd` CMD0, `sdpu`, `sdreset`, `sdmiso`) are gated off in this build: a CMD0
  with DAT3 low drops the card into SPI mode until the next VDD cycle.
- The goal is recording on the pedal plus a fast FAT scan for macOS auto-mount.
- ✅ **Bench, 2026-11-27, first try at 4-bit / 25 MHz:** it identified the card (SDHC, 30,000 MB) and FatFs
  mounted it with all presets/IRs/backing/songs. In **drive mode the Mac AUTO-MOUNTS the full 31 GB card**,
  which the bit-bang build never managed (the FSKit ~30 s FAT-scan timeout).

**SDMMC is impossible on this board.** The Daisy's SDMMC `CMD` line is **D5**, which the layout wires
to the microSD module's **GND** (row 15, cut and jumpered). The breakout's fixed pin order also
matches no SPI instance. Hence bit-bang, exactly as §3b specified.

That rules out libDaisy's `FatFSInterface`, which only links its own SDMMC driver or USB host. We
use the bundled FatFs directly and register a driver through `FATFS_LinkDriver`.

⚠ **Do NOT define `disk_read`/`disk_write`/`disk_status`/`disk_ioctl` directly** the way the Pico
build does. libDaisy's `diskio.c` already defines those and dispatches to registered drivers —
defining them here is a duplicate-symbol collision. `sd_diskio.c` exposes a `Diskio_drvTypeDef`
instead.

### ⚠ The GPIO shim — why sd_spi.c is not rewritten

`sd_spi.c` is 229 lines of SD protocol: command framing, the CMD0/CMD8/ACMD41 init dance, CSD
parsing, timeouts. That logic is platform-independent and hard-won; only a handful of GPIO calls
underneath it are Pico-specific. `sd_daisy_shim.h` maps those onto libDaisy so **the driver source
stays identical between both builds** and a protocol fix on either platform applies to both.
Rewriting it would fork the file and guarantee they drift.

Pins are Daisy **D** numbers: `CS=D1 · MOSI=D2 · SCK=D4 · MISO=D6 · CD=D7`. ⚠ The breakout
silkscreen is **card-referenced** — its `DO` is MISO at the host, its `DI` is MOSI.

### ⚠ libDaisy gap: FatFs code pages

libDaisy compiles FatFs but **not** its code-page tables, while its `ffconf.h` sets `_USE_LFN 1` and
`_CODE_PAGE 850`. So `ff.c` references `ff_convert` and `ff_wtoupper` and nothing defines them —
the link fails. The Makefile adds `Middlewares/Third_Party/FatFs/src/option/ccsbcs.c` to supply both.

### ⚠ IR sample rate is checked, not assumed

`LoadIr()` **rejects** any IR that is not 48 kHz. On the Pico build a mismatched rate silently ran
the convolver at 2× budget and played a 48 kHz IR an octave high — and it sounded plausible enough
not to be noticed for a while. Refusing beats playing something subtly wrong.

Convolver partitioning matches the Pico: head block **64** (= the audio block size, so the
low-latency path costs exactly one block), tail block **512**, up to **4096** taps.

### ⚠ IR dry-blend (`ir.dry`) — restoring the pick attack the IR eats

⚠ **Daisy-only, added 2026-09-25.** The body IR is a full-wet convolution — it removes the piezo's
nasal quack, but it removes the **percussive pick-on-string "clack"** along with it, because that
transient lives in the same high band the IR reshapes. The player's thumb-pick *thunk* survives; the
string *clack* did not.

The fix is a **high-passed slice of the DRY piezo** summed back onto the wet IR output:

```c
// main.cpp, in the callback, immediately after g_convolver.process():
const float dry = g_ir_dry;              // 0 = pure IR
if(dry > 0.f)
    for(i) g_work[i] = g_conv[i] + dry * biquad_process(&g_dry_hp, g_work[i]);
```

- `g_dry_hp` is a fixed **2.5 kHz, Q 0.707 high-pass** (`biquad_highpass`, set once at init). Only the
  attack band passes, so the quack the IR was there to kill does **not** come back with it.
- `g_ir_dry` is `0` by default — **pure IR, no behaviour change** unless a preset or the player asks
  for it. It only does anything when an IR is actually loaded (otherwise `g_work` is already dry).
- Set it live on the **"IR dry"** menu row (0.05/detent) or with **`irdry <0..1>`** over UART, dial by
  ear, then write the number into the preset as **`ir.dry: <n>`**. Start around **0.15**.
- Preset field: `Preset::dry_mix` (`dsp_chain.h`), parsed as `ir.dry` in `tt_store.cpp`, loaded into
  `g_ir_dry` by `SelectPreset`. ⚠ **The Pico parser ignores the key**, so the card stays cross-readable
  — same fork discipline as `bk.level`.

## SD recording — `audio/recorder.{h,cpp}` (2026-11-29, ✅ WORKING on hardware — CH2 dynamic mic via `ch2mon`, same day)

Records **MAIN** — the final mix handed to the out jack AND the headphone amp, after the tuner mute (=
USB ch1) — to **`/recordings/take-NNNN-main.wav`**: mono, 48 kHz, **24-bit PCM**.

- **Naming.** `NNNN` = take number = 1 + the highest `take-*` already in the folder (never reused, so a
  reboot never overwrites). `main` = the signal-graph NODE, same tokens as the USB routing convention.
  ⚠ **Future streams share the take number**: `take-0007-cha-dry.wav`, `take-0007-chb-wet.wav`, … — one
  file per stream per take, sorting together and sample-aligned. Mono-per-node rather than one
  multichannel file, so each is usable on its own.
- **`/recordings` is at the card ROOT, outside `/tonetrix`** — the studio's Sync only mirrors
  `/tonetrix`, so it never deletes or overwrites a take.
- **Start/stop:** the footswitch chord, L+R held 0.8 s, toggles (above) · menu row **Record** (click
  toggles) · console `rec` / `rec stop` / `rec stat`. Nothing else stops a take — not song changes, not
  leaving PLAY — except `drive`, `dfu` and the DFU hold, which close it cleanly before resetting.
- **Split like backing.cpp, in reverse:** `recorder_push()` in the callback copies into a **2.73 s
  float ring in SDRAM** (never touches the card, counts drops if full); `recorder_service()` in the
  foreground loop packs 24-bit and writes **4096-sample = 12288 B = exactly 24-sector** chunks.
  ⚠ The header is **512 B** (RIFF + fmt + a `JUNK` pad + data) so every chunk starts sector-aligned
  and FatFs hands the buffer straight to a multi-block write.
- **Power-pull safe-ish:** the header length + FAT entry are refreshed every **5 s** (`f_sync`), so
  pulling power or the card keeps everything up to the last refresh. Card pulled mid-take →
  `recorder_abort()` (no I/O).
- ⚠ **`sd_diskio.c` is no longer write-protected** — `tt_sd_write` was `RES_WRPRT` by design; it now
  calls `sd_write_blocks`. The recorder is the only FatFs writer, foreground only.
- ⚠ **SDMMC build only, in practice.** 144 KB/s needed; the bit-bang build (`SD_SDMMC=0`, ~166 KB/s)
  links but has no margin — `rec stat` would show drops.
- ⚠ **No running clock on the OLED** — the home title becomes `REC 0007` (song screen: `… REC`),
  static for the whole take. A ticking timer is I2C traffic, which couples into the very input being
  recorded (GR-meter crosstalk). `rec` on the console prints the elapsed time.
- File dates read 1980: `get_fattime()` is libDaisy's stub (no RTC calendar set).
- **Bench checklist:** `rec stat` during a take with an IR + backing playing → `dropped=0`, ring low,
  worst-write well under the 2.7 s ring; a preset switch mid-take → still `dropped=0`; pull power
  mid-take → file opens with all but the last ≤5 s.

### Playing takes back — menu row **Takes** (`audio/takes.{h,cpp}`, 2026-12-06, ⚠ built, NOT yet bench-tested)

MAIN menu → **Takes** (row 12, after Record) → picker: `stop`, then every `take-NNNN-<stream>.wav`
**newest first**, shown as `0007 main      1:23` (`*` = playing). Click a take = play it once; click
`stop` = stop. The cursor opens on the newest take, so "hear what I just played" is click-click. The
row reads `Takes     >0007` while one plays. Console: `takes` (list) · `take <n>|off`.

- **The player is the backing engine's ONE-SHOT mode** (`backing_play_file()`): same SDRAM ring, same
  post-chain mix point (out jack + headphones), but it plays **once** and stops itself, at **unity**
  (ignores `bk.level` — a take is MAIN as it was heard). End-of-file: the producer sets `s_eof`, the
  callback sets `s_done` when the ring then runs dry (not counted as an underrun), and the next
  `backing_service()` closes the file — never `f_close` from the callback.
- ⚠ **One streaming engine**: a take replaces any backing track, and song mode's `SongPick`/`SongGo`
  stop a take like they stop a backing. `backing_current()` is −1 during a take (BK row shows `off`).
- ⚠ **Recording while a take plays records the take** (MAIN includes the backing mix) — allowed, it is
  overdub-onto-a-take. Playing the take **being recorded** is refused (`! recording it now`).
- Rescanned on every picker entry (one directory read), newest `TAKES_MAX` = 64 listed, `!!` when
  more. Length is from the file size assuming the recorder's format (512 B header, 24-bit mono 48 k).
  Table is in SDRAM (DTCM ~88 %).
- 24-bit takes go through the engine's int16 ring — fine for listening, not a bit-exact path.
- **Bench checklist:** record a take, Takes → newest is selected → click → hear it, row shows
  `>NNNN`, stops by itself at the end with `bk stat` underruns unchanged; play a take with a backing
  track on → backing stops; start a take, then enter song select → take stops.

## Footswitch controls (interim, until there is a menu)

| Control | Does |
|---|---|
| **Encoder — turn** | home: select preset (loads its IR) · menu: navigate |
| **Encoder — short press** | home: open the menu · menu: select. Also prints the full report |
| **Encoder — PRESS + TURN** | **quick volume** (2026-12-06): HP volume overlay; while it is up (2 s after the last touch) a plain turn keeps adjusting and a **click steps HP → BK → CH1 → CH2 → HP** (bottom row shows the order, live one in `[ ]`). **CH1 = the preset's `out.level`** (its own 0..2 / 0.05 range; does nothing while BYPASSED — the overlay says so), **CH2 = `ch2mon`** (CH B → main mix, 0..4). Works on home + song screens, **including song PLAY**, and **inside the menu** (plain turn/click still navigate there; a press that turned never selects the row). A press that turned is never a click/stats/DFU hold; turns in the first 120 ms of a press are dropped (push-rock). ⚠ BK level + out.level are LIVE preset values — the next preset load resets them (copy a dialled value from `dump` into presets.txt); ch2mon persists until reboot (`config.txt ch2mon:` is the power-on default). Takes play at unity and ignore BK. All of them feed the recording (it taps MAIN); HP volume does not |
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
vanished; 48 → 96 on 2026-12-01 at 46/48, with the song tables moved to **SDRAM** — DTCM was 94% full, now 88%), `BACKING_MAX_FILES` **64** (was 16, then 48 until 2026-10-28), and the 32 kB read buffer below. Whenever the card can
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

## ⚠ We do NOT use libDaisy's OledDisplay

`libDaisy`'s `SSD130xI2CTransport::SendData` sends **one blocking I²C transaction per byte**
(`src/dev/oled_ssd130x.h`): **1024 transactions** for a 128×64 frame, each with address, control byte
and ACKs — roughly **77 ms per full flush** at 400 kHz.

Measured consequence (2026-09-06): with the menu redrawing at 100 ms the foreground loop was **~77 %
blocked**, which starved `g_enc.Debounce()` (encoder missed clicks), starved `backing_service()`
(backing track broke up), and made the menu itself sluggish. ⚠ The home screen redrew at 500 ms and
was fine — that asymmetry is what pointed at the display rather than at any of the four subsystems
that appeared broken.

`audio/oled_shim.cpp` is our own SH1106 driver writing **a whole page per transaction**: 16
transactions instead of 1024. ⚠ It also handles the **SH1106's 2-column offset** — its RAM is 132
columns wide with the visible 128 centred, so a driver written for an SSD1306 shifts the image and
wraps the right edge.

⚠ **Redraw ON CHANGE, not on a timer.** Even batched, a full frame is real bus traffic. The menu now
repaints the instant the encoder moves — which feels *faster* than the old 100 ms timer while doing
far less work. Only the home screen still ticks, because its meters change on their own.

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

`help` · `status` · `presets` · `preset <n|name>` · `bypass on|off` · `tuner on|off` · `gr on|off` ·
`bk` · `bk <n>|off` · `takes` · `take <n>|off` · `bklevel <0..2>` · `lplevel <0..2>` · `irdry <0..1>` · `irs` · `ir <name>` ·
`irfreq` · `ircomb` · `irtaps` · `iron on|off` · `fsend <path>` · `reamp` · `reampmix <live> <reamp>` ·
`phantom on|off` · `ch2` · `ch2gain <g>` · `ch2mon <gain>` ·
`usbstat` · `heartbeat on|off` · `drive` · `dfu` — plus every `dsp_chain` command.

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

⚠ **USB REAMP OUT — bit-exact digital reamp, WORKING on hardware (2026-11-12).** The host streams a mono
signal INTO the pedal over a new UAC2 **iso-OUT endpoint (IF4, EP 0x03)** and it is summed into the
**chain input**: `chain_in = in[0]*live + reamp*reamp_level` (set with **`reampmix`**: `1 0` normal play,
`0 1` bit-exact A/B — the recorded DRY replayed through the chain exactly as the DSP saw it live, more
faithful than a cable, `1 1` play-over). ADAPTIVE sync, NO feedback EP (ring absorbs drift) — proven to
work on macOS, so no FIFO re-carve (mono 24-bit OUT ≤150 B fits the existing RxFIFO). ⚠ The Audio **IAD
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

## The menu

`menu.cpp` and `menu.h` ported **unchanged**. It only used three of the Pico OLED driver's
functions — `oled_clear`, `oled_text`, `oled_text_inv` — so `oled_shim.cpp` provides those on top of
libDaisy's `OledDisplay` and the menu compiles as-is. A layout fix on either platform then applies
to both, rather than the two versions drifting.

⚠ **`oled_text_inv` is a filled bar plus text drawn "off"** — libDaisy has no inverted-text call, and
the selected row depends on it to be readable at a glance. Without it every row looks identical and
the menu is unusable.

⚠ **The Pico's async/DMA flush machinery is deliberately NOT reproduced.** It existed because the
RP2350 convolved in a Core 0 foreground loop that a blocking 180 ms I²C flush would stall
([[project_oled_async_dma_flush]]). Here audio runs in a DMA-driven callback the main loop cannot
stall, so a plain blocking flush is harmless.

⚠ **The menu redraws at 100 ms, the home screen at 500 ms.** Navigation has to feel immediate under
the fingers; glanceable data does not.

**Level rows on MAIN** (all Daisy additions, all live, none saved to the card): `BK level` (backing
bed), `LP level` (looper playback), **`BYP level`** (bypass make-up, 2026-09-18 — the A/B trim: stomp
the bypass switch while turning until engaged and bypassed match at *playing* level, then copy the
number into the preset's `byp.level`), **`IR dry`** (2026-09-25 — the high-passed dry-blend above;
copy into the preset's `ir.dry`). 0.05 per detent; click to leave.

### ⚠ Two hooks that are honest stubs

- **`app_pga_*` — there is NO PGA on this board.** The Pico drove the ES8388's input PGA (0..+24 dB
  in 3 dB steps); the Seed3's TAC5242 is hardware-strapped with no software gain control, and the
  front-end level is set by the analogue daughter instead. Reporting 0 dB keeps the menu honest
  rather than showing a control that does nothing.
- ~~`backing_*`~~ ✅ **ported** — see below.

## Backing tracks

`backing.cpp` ported with only **two** platform calls shimmed: `I2S_SAMPLE_RATE` (a constant) and
`time_us_32()`. The streaming engine itself is portable.

⚠ **`backing_mix()` runs AFTER the chain**, exactly as on the Pico — *"drums AFTER the chain: no
IR/EQ/comp on the bed"*. The track is already-produced audio; running it through the guitar's
processing would be both wrong and a waste of the budget.

⚠ **`backing_service()` runs in the FOREGROUND, never the audio callback.** It reads the SD card,
which blocks; `SERVICE_BUDGET_US` caps how long it may spend per pass.

⚠ **The backing folder is scanned into a fixed table — `BACKING_MAX_FILES`, now 64 (was 16, then 48 until 2026-10-28).** Past
the limit the scan just stops, in directory order, and the missing loops show up only as `backing not
found` on whichever songs name them (2026-09-18: 18 files, `soul150` and `blues71` gone). The scan
now prints `!! … more than N files` when it fills. Same class as the `presets.txt` buffer: a silent
cap on the card's contents.

### ⚠ The 64 KB ring lives in SDRAM

`s_ring[32768]` int16 fitted in the RP2350's main RAM but **overflowed DTCMRAM by 976 bytes here and
refused to link**. It is now `DSY_SDRAM_BSS`. The Daisy has 64 MB of SDRAM nothing else touches, and
a streamed audio ring is exactly what it suits — sequential access, refilled in the foreground,
never on a latency-critical path.

✅ **`SERVICE_BUDGET_US` (2000) vs `CHUNK_BYTES` (256) VERIFIED on this board, 2026-09-06.**
`bk stat` with a track playing reports **ring 98–99 %, 0 underruns** in steady state. The Pico's
failure — *the budget must exceed one chunk read or the ring silently sits at 2 %* — **does not occur
here**; the bit-bang read is fast enough that granularity is not the constraint. No change needed.

⚠ `svc=` peaks around **6 ms**, well over the 2000 µs budget, and that is expected rather than a
fault: the budget is checked **before starting** each chunk, so one slow card read overshoots it. It
bounds when to stop issuing reads, not the duration of one. With the ring at 99 % and no underruns
there is nothing to chase.

## Tuner and GR meter

### ⚠ Tuner: three findings from 2026-09-10, all measured not guessed

**1. The subharmonic lock was `TUNER_MAXLAG`, not the noise gate.** YIN's difference function keeps
getting *lower* at MULTIPLES of the true period — `d'(2T)` and `d'(3T)` are routinely smaller than
`d'(T)`. With `TUNER_MAXLAG = TUNER_WIN/2` the search ran down to 23 Hz, so whenever no dip cleared
the threshold the global-minimum fallback landed on 2× or 3× the period. An E2 (82.4 Hz) produced a
stream of **41.2 Hz and 27.5 Hz** readings — exactly E2/2 and E2/3. ⚠ **Capping the search at 60 Hz
(`TUNER_MAXLAG 200`) makes those lags unreachable**, fixing it at source. A downstream band-limit can
only ever discard them, which is what made it look like a gate problem for three attempts.

**2. The raw estimate jitters ±40 cents on a sustained note.** Measured on one E2: `-44, -29, -48,
-20, -9, -37, -7`. ⚠ That is the *signal*, not the code — a piezo with strong inharmonic content and
an 85 ms window (~7 periods at 82 Hz). Smoothing is therefore **weighted by `clarity`** (0.5 → 12 %
of rate, 1.0 → full): confident frames move the display, doubtful ones barely nudge it. ⚠ Chosen over
*discarding* low-clarity frames, which just reinstates the drop-outs.

**3. `tunerdbg on` is what settled it**, after two wrong guesses (the gate, then a stale build). It
prints every estimate with its verdict — REJECT invalid / REJECT band / cand / SNAP / track. ⚠ It
should have come first: the fault was visible in one capture.

⚠ Runtime knobs: **`tunergate <rms>`** (default 0.0012 ≈ −58 dBFS) and `tunerdbg`. The gate is
deliberately low — a gate that hides noise hides signal at the same threshold, and noise is a problem
to solve at source. Raise it on a noisy night rather than editing source.

⚠ **`tuner.cpp` is now FORKED from the Pico** (`TUNER_MAXLAG`, runtime gate, fallback 0.45).

**Tuner** (`tuner.cpp`) ported unchanged — it depends only on `math.h`/`string.h`. ⚠ It is fed from
the **RAW INPUT, before any DSP**: you tune the string, not the compressed and EQ'd version of it.
Gated behind `g_tuner_on` so its autocorrelation costs nothing when unused. When armed it takes the
OLED's input line, because tuning matters more than levels at the moment you are doing it.

**GR meter** shares the existing meter line rather than getting its own repaint. ⚠ On the Pico the
GR meter defaulted **off** because its extra I²C repaints coupled EMI into the high-Z input
([[project_home_gr_meter_crosstalk]]).

⚠ **CORRECTED 2026-09-09 — "adds no bus traffic, so it costs nothing to leave on" was wrong.** The
*repaint itself* is the bus traffic, and folding GR into it does not change that. The same coupling
is audible here: a **low blip in time with the meter refresh** and a **buzz on menu changes**, through
GC8 monitor headphones. ⚠ **Much reduced versus V1** — the batched page writes and shadow-compare
partial flush cut I²C transactions by ~32× and take idle traffic to zero — but *reduced* is not
*absent*.

Levers, cheapest first: **`gr off`** drops one changing page · **`meters off`** freezes the periodic
repaint entirely, so an idle pedal sends nothing · the home refresh is now **1000 ms**, was 500.

⚠ **`meters off` is mandatory for any noise measurement.** You cannot characterise a noise floor
while the display repaints into the input — that measures the display.

⚠ **MECHANISM SETTLED BY MEASUREMENT, 2026-09-10: I²C edges RADIATE into the high-impedance input
node.** Not conducted, not the supply. Three tests, and the middle one is the discriminator:

| Test | Result | Conclusion |
|---|---|---|
| Input tip shorted to ground | **silent** | noise enters via the **input**, not generated downstream |
| Input shorted **+ meters ON** | ⚠ **still silent** | the blip arrives the **same way** — so NOT the supply |
| Input normal + `meters off` | blip gone | I²C is the aggressor |

⚠ **Two earlier hypotheses in this file were wrong and are retracted.** (1) *"The gate-in run passes
within a few pitches of SDA/SCL"* — it does not; that misread the pinmap's *length* of the run.
Measured, gate-in is row 43 and SCL/SDA rows 21–22, **~53 mm apart**. (2) *"Therefore it must be
conducted via the shared +3V3D rail"* — disproved above: a supply-borne fault would still be audible
with the input shorted, and it is not.

⚠ **The error underneath both was weighting distance and ignoring impedance.** At a **1 MΩ** node,
53 mm of separation is no defence — weak coupling still develops real voltage. Impedance is what
makes this input sensitive, and it cannot be lowered: the K&K needs it.

**So the fix is shielding the high-Z input path, and both halves of the recorded V1 mitigation are
still missing on this build:**

1. ⚠ **The enclosure is bare plastic.** V1's *"Thank You" box was copper-tape-lined* and measured
   well. This build lost that. Line it and bond the copper to **AGND at the star** — one point only.
2. **The board ground plane** was deferred on the argument that a copper-lined enclosure would cover
   it. ⚠ That argument only holds if the enclosure is actually lined, and it is not.
3. Keep the gate-in run **short and dressed**; a grounded guard alongside *that run* is worth it —
   ⚠ but not a guard between it and SDA/SCL, which was the wrong target.
4. ⚠ **Do NOT foil the daughter** — tried and abandoned 2026-07-09 as too fiddly; the recorded
   decision is enclosure copper + ground plane instead, and that still stands.

⚠ `meters off` remains mandatory for any noise measurement — it removes the aggressor entirely.

### ⚠ Mains hum is a SEPARATE problem that enters the same way

Measured 2026-09-10, farm bench. Plugging the **Spark Mini into mains via USB to charge** makes the
**50 Hz hum about twice as loud**. Shorting the input tip kills that too — so it arrives through the
same high-Z node, but it is **not** the I²C blip and has a different cause.

⚠ **The tip-short does NOT distinguish the two candidates**, because a shorted input sits at ground
either way:

- **Radiated 50 Hz** — the charger's SMPS radiates; the 1 MΩ node picks it up. Fix: shielding.
- **Ground loop** — the amp gains a mains earth via the USB charger while the pedal already has one
  through its 9 V adapter. Two earth paths, and current flows in the cable shield between them.

⚠ **The discriminator is BATTERY POWER**, which the PP3 build provides: run the pedal on battery with
the amp still on mains USB. Hum **drops sharply** ⇒ ground loop. **Unchanged** ⇒ radiated field.
That is another reason to finish the battery work, beyond portability.

⚠ Practical either way, and worth stating in the write-up: **do not charge the amp while playing.**
A doubling of hum from a cable that is not part of the signal chain is a large, reproducible effect.

⚠ And for measurement discipline: this is the **farm** bench, which the notes already flag as having
noisy mains ([[project_test_benches]]). Hum figures from here do not transfer to Thornton.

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
