# Tone Trixter — Daisy audio modules

Moved verbatim from `../CLAUDE.md` (2026-12-07) so it loads only when work touches `audio/`.
Project status, hardware, build/flash and board-level gotchas stay in the root file.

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
| 4 note | ch4 is **raw** `in[1]` (no trim since 2026-12-07) |
| 5 | **CH B WET** — CH B after its chain incl. `out.level` (`g_wb`; `ref` = dry × in.level; `off` = silence). ✅ real since 2026-12-07 |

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

⚠ **The backing folder is scanned into a fixed table — `BACKING_MAX_FILES`, now 96 (was 16, then 48 until 2026-10-28, 64 until 2026-12-31).** Past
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
