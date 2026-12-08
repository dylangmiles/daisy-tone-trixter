// Build identity (2026-12-08). Recompiled on EVERY link (Makefile: FORCE), so each firmware image gets
// a unique id -- unlike __DATE__/__TIME__ in main.cpp, which only moves when main.cpp recompiles.
// The banner and the watchdog crash report print it; `make program-dfu` archives the flashed ELF as
// elf_archive/<id>.elf, so a crash PC can be resolved against the exact image that ran, any time later:
//   arm-none-eabi-addr2line -fe elf_archive/<id>.elf 0x<PC>
#ifndef TT_BUILD_ID
#define TT_BUILD_ID "unknown"
#endif
// Stored with a "TTBUILD=" tag so `make archive-elf` can read the id back out of the .bin it flashes.
__attribute__((used)) static const char tt_build_tag[] = "TTBUILD=" TT_BUILD_ID;
const char *const tt_build_id = tt_build_tag + 8;
