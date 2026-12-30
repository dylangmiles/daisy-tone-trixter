# Tone Trixie — SD card template

Drag the **`tonetrix/`** folder onto the root of a FAT32-formatted microSD card, so
the card ends up with:

```
/tonetrix/
  config.txt        global config (power-on presets for CH A / CH B, headphone volume, GR meter)
  presets.txt       preset definitions (every voiced preset lives here)
  songs.txt         set list for song mode (presets, backing tracks, looper sessions)
  ir/
    *.wav           48 kHz mono impulse responses
    <your own>.wav  drop in any 48 kHz mono WAV (16/24/32-bit or float)
  backing/          backing tracks (see backing/README.md)
/recordings/        created by the pedal: SD recording takes, take-NNNN-main.wav
```

No need to take the card out: hold the encoder while powering up and the pedal
mounts it on your computer as a USB drive.

## How the pedal uses it

- On boot the pedal mounts the card and, if `/tonetrix/` is present, **the card's
  presets and IRs are loaded.** The firmware's only built-in preset is `default`, a
  transparent passthrough; no card (or no `/tonetrix/` folder) → that is what you get.
- Any WAV in `/tonetrix/ir/` becomes selectable — by name from a preset's `ir:` field
  and in the encoder **IR** menu. Add your own cab/body IRs here.
- A preset's `kind:` (`inst` / `voice` / `ref` / `off`) sets which chain a channel runs;
  `config.txt` picks the power-on preset for each channel (`a.preset`, `b.preset`).
- Edit `config.txt` / `presets.txt` / `songs.txt` in any text editor. They're flow-style
  YAML: flat `key: value` lines, inline `[a, b, c]` lists, `#` comments, no indentation
  traps. Each file's header documents its keys.

## Console helpers (USB serial, 115200 baud)

- `preload` — re-read presets, songs and the IR list after editing, without a power cycle
- `irs`     — list the IRs on the card (`*` = current)
- `dump`    — print the live preset, copy-ready for `presets.txt`

Pulling the card out and putting it back in also reloads everything.

## IR file requirements

- **48 kHz** sample rate (the whole chain runs at 48 kHz; other rates play back at the
  wrong pitch/length — the pedal warns over UART).
- **Mono** preferred (stereo is down-mixed to mono).
- Up to **4096 taps** (~85 ms); longer files are truncated. Only ≤2048 taps is
  bench-validated for CPU headroom — watch `stats` `gap` if you push past that.
