# UzePOKEY

POKEY music player for Uzebox, derived from the UzePSG player UI/runtime and the UzeSID 6502 pre-emulation architecture.

## Architecture

UzePOKEY has one normal playback path: POKEY register events from a VGM stream are rendered by the AVR POKEY synthesizer.

- `.VGM` — loaded directly and played. POKEY command `0xBB` is supported, including VGM dual-POKEY selection.
- `.SAP` — on the first play, the SAP's 6502 code is run by the extracted UzeSID CPU core and POKEY writes are captured into a VGM 1.61 stream. The generated VGM is appended to a persistent cache in `UZEPOKEY.UZE`.
- Cached `.SAP` — later plays look up the source fingerprint + subtune and load the generated VGM directly. The 6502 emulator is not run on a cache hit.

The 6502 emulator is therefore a converter, not part of normal audio playback.

## First-pass SAP compatibility

Currently implemented:

- SAP TYPE B
- SAP TYPE C
- PAL and NTSC clock selection
- FASTPLAY timing
- mono POKEY
- stereo/dual POKEY (`D200` and `D210` register sets)
- default SAP subtune
- `TIME` metadata when present; 3-minute fallback otherwise
- GTIA PAL/CONSOL compatibility reads
- ANTIC VCOUNT compatibility read
- POKEY RANDOM read
- AUDF/AUDC/AUDCTL/STIMER/SKCTL audio-write capture
- redundant register-write suppression while preserving repeated STIMER writes

Not yet implemented:

- SAP TYPE D
- SAP TYPE S
- SAP TYPE R
- POKEY timer IRQ execution during SAP pre-emulation
- WSYNC/VCOUNT cycle-accurate timing
- COVOX/digital sample output
- subtune selection in the UI (the SAP `DEFSONG` is currently used)
- ICE or other unrelated compression wrappers

## POKEY renderer

The AVR playback core runs at the normal Uzebox DAC rate of 262 samples/frame × 60 Hz = 15.72 kHz.

It supports:

- four channels per POKEY
- dual POKEY
- 15 kHz / 64 kHz divisors
- 1.79 MHz high-clock channels
- joined 16-bit channels
- AUDC pure tone / POLY4 / POLY9 / POLY17-style noise modes
- POLY5 gating
- volume-only mode
- AUDCTL high-pass filters
- STIMER divider restart

The renderer is intentionally sample-domain rather than cycle-exact. Multiple high-frequency POKEY transitions inside one 15.72 kHz DAC sample are collapsed, and polynomial noise is advanced at output-sample rate. This is substantially cheaper on the ATmega644 and is the current performance/accuracy tradeoff to validate on hardware.

## Persistent cache

The build creates an 8 MiB `UPKC` cache, fills it with supported bundled SAP captures, and embeds it in the packed UZE at byte 61952 (512-byte UZE header + padded 60 KiB program area).

The cache contains:

- 256 fixed directory entries
- source fingerprint + subtune key
- generated VGM offset and size
- length and POKEY clock metadata
- append-only VGM data

Cache writes use Petit FatFs write support and modify the `UZEPOKEY.UZE` file on the SD card. Keep that file on the SD card under that name if persistent SAP caching is desired.

The cache is append-only in this first pass. There is no garbage collection yet.

## SPI RAM usage

A 128 KiB SPI RAM configuration is the initial target.

During SAP pre-emulation:

- bank 0 (`0x00000-0x0FFFF`) is the Atari 6502 address space
- bank 1 (`0x10000+`) temporarily holds the generated VGM

After conversion, the CPU state is discarded and the generated/cached VGM is loaded at `0x0400` for normal playback.

The 524-byte UzePSG scratch buffer is phase-shared with the 512-byte 6502 block cache and cache-sector I/O so UzePOKEY does not allocate a second 512-byte AVR buffer.

A generated VGM still has to fit in the available SPI RAM in this first pass. Repeated audio-register writes are suppressed to reduce captured size, but very long or very register-active SAPs can still overflow. Streaming cached VGM playback is a later optimization.

## Building

Place the directory at:

```text
uzebox-master/demos/UzePOKEY/
```

Then:

```sh
cd uzebox-master/demos/UzePOKEY/default
make clean && make
```

The Makefile:

1. creates `cache-tool/UzePOKEY.cache` if missing,
2. builds `UzePOKEY.elf/.hex/.uze`,
3. checks the 60 KiB packed program limit,
4. checks static SRAM while reserving 512 bytes for stack,
5. pads the program area to 60 KiB and appends the writable cache dependency.

Use unmodified upstream Uzebox commit `0d8af44` or newer. `NO_CHANNELS=1` omits the unused stock synth channels; the player retains its custom PCM mixer. A clean build uses 53,250 bytes flash and 3,293 bytes static SRAM and passes the 512-byte stack-reserve check.

The cache is embedded using packrom's `dependency=` support. Copy only **`UZEPOKEY.UZE`** to the SD-card root. Open the player file browser and select a bundled SAP entry; those entries and their converted streams come from the same UZE. No separate runtime SAP, VGM or cache file is required.

The default source collection produces 135 cached subtunes and 54 selectable default-subtune entries. Streams that exceed the 128 KiB playback target are omitted rather than advertised as playable. Optional additional SAP/VGM files can still be selected from SD.

## Host-side checks performed on this pass

The source modules were syntax checked with warning-as-error host stubs. A synthetic TYPE B SAP was also executed through the extracted 6502 core and verified to generate this event order:

```text
INIT POKEY writes -> FASTPLAY wait -> PLAYER writes -> wait -> ... -> 0x66
```

The cache generator/packer was tested with a synthetic UZE, and a 700-byte SPI-RAM payload was saved to the persistent cache, looked up, reloaded, and byte-compared successfully.

The AVR build is now verified against unmodified upstream Uzebox; the earlier host-only notes describe the initial port.

## Files

- `UzePOKEY.c/.h` — UI, VGM loader/parser, audio-buffer integration
- `Pokey.c/.h` — low-cost POKEY synthesis
- `Pokey6502.c/.h` — extracted/adapted UzeSID 6502 core
- `Sap.c/.h` — SAP parser, Atari memory hooks, SAP-to-VGM pre-emulation
- `PokeyCache.c/.h` — persistent generated-VGM cache
- `cache-tool/make_cache.py` — creates blank UPKC cache
- `cache-tool/pack_uze_dependency.py` — retained legacy helper; the normal build uses native packrom `dependency=` support
- `default/Makefile` — Uzebox build

## Next compatibility work

The most useful next steps after a real build/hardware test are:

1. measure actual frame-time margin on additional workloads;
2. test representative ASMA TYPE B/C tunes and tune the POKEY renderer;
3. add SAP subtune controls and per-subtune cache entries;
4. add POKEY timer IRQ support for more SAPs;
5. add a streaming/chunked generated-VGM path so long SAP captures are not limited by temporary SPI RAM.

## Pass 1b build fixes

- Replaced the unavailable Petit FatFs `FR_INVALID_OBJECT` return with `FR_NOT_READY`; SAP-specific errors are still printed separately.
- Corrected Uzebox graphics API pointer types to `const char *`.
- Removed the unused `stop_vgm()` helper.
- Removed the cursor signed/unsigned comparison warning without changing cursor behavior.


## Pass 1c playback timing fix

The VGM wait conversion was verified correct: a 60 Hz wait of 735 VGM/44.1-kHz samples becomes exactly 262 Uzebox DAC samples.  The apparent slow-motion playback on hardware was instead traced to the POKEY renderer's high-frequency divider path.  Very small 1.79-MHz periods could execute up to roughly 28 subtraction-loop iterations per channel per DAC sample, causing missed buffer deadlines.  Pass 1c replaces that unbounded loop with a single 8-bit quotient/remainder operation only when multiple divider events occur; the normal audible-frequency path remains divide-free.

## Pass 1d: dual-POKEY / joined-channel performance fix

Hardware testing with `LOGINSKA.VGM` (Atari Tetris, dual POKEY) exposed a second
renderer deadline problem.  The file uses AUDCTL=$78 on both POKEYs: CH1+CH2 and
CH3+CH4 are both joined into 16-bit 1.79-MHz channels.  The previous renderer
still clocked CH1 and CH3 independently using their low-byte AUDF+4 periods even
though those channels are the discarded low halves of the joined pairs.  It
also stepped all four noise polynomials every DAC sample even though the audible
channels are pure tones (AUDC=$A3).

Pass 1d:

* does not independently clock joined low halves;
* tracks whether any audible channel actually needs polynomial noise and skips
  all LFSR work for all-pure-tone states;
* preserves the combined 16-bit high-channel divider path;
* lets VGM waits shorter than one 15.72-kHz DAC sample accumulate fractionally
  instead of rounding every wait command up to one DAC sample.

`LOGINSKA.VGM` contains 5,736,064 VGM samples, or 130.069 seconds at 44.1 kHz,
which is a useful hardware timing regression target.

## Build-time SAP preconversion

Put `.sap` files in `cache-tool/saps/` (subdirectories are allowed).  The normal
`make` in `default/` builds a native host converter from the same `Sap.c` and
`Pokey6502.c` used by the AVR, converts every supported subtune to POKEY VGM,
and packs those streams into `cache-tool/UzePOKEY.cache` before appending it to
`UZEPOKEY.UZE`.

The cache key is identical to the runtime SAP fingerprint, so a matching SAP on
SD goes directly to `CACHE HIT` without AVR pre-emulation.  Files not bundled
(or unsupported/too large) still fall back to the existing first-play runtime
conversion and persistent writable cache.

The default prebuild playback limit targets 128 KiB SPI RAM.  Override it for a
larger target with, for example:

    make UZEPOKEY_TARGET_SPI_KIB=512

Current SAP conversion support remains TYPE B/C.

## Build-time SAP pre-conversion

Place SAP files under `db-tool/saps/` (the UzePOKEY equivalent of UzeSID's
`db-tool/sids/`) and run `make` from `default/`. Subdirectories are scanned
recursively and the `.SAP` extension is matched case-insensitively. The older
`cache-tool/saps/` directory is also scanned for compatibility.

Use `make cache-status` to show how many source SAPs were found and how many
prebuilt cache entries currently exist. `make cache-rebuild` forces a rebuild.

### Prebuilt SAP browser entries

SAPs placed in `db-tool/saps/` (or legacy `cache-tool/saps/`) are not only
pre-converted into the appended UPKC cache: the build also regenerates
`db-tool/prebuilt_saps.inc`.  At runtime those filenames are merged into the
root file browser, like UzeSID's prebuilt SID list, so the original `.SAP`
files do not need to be copied to the SD card.  A same-named SAP on the card is
de-duplicated against the bundled row.  Only files whose default subtune was
successfully cached are advertised as virtual browser entries.

## Shared metadata and title display

The identical headers in [`player_common/`](player_common/README.md) are shared with UzePSG, UzeVBP, UzeGBP, UzeWSP and UzePOKEY. VGM files use the same bounds-checked GD3 reader; metadata-free files fall back to their selected filename. Titles use an 18-column field, a 120-frame initial hold, one step per eight frames, and a three-space wrap gap. The common code allocates no persistent text buffer; each player retains its own storage and audio path.

## Shared networking

Open the SD browser and press **R** to browse the player’s UNFS music mount.
Use UNTool to configure the saved Wi-Fi/account/TLS connection. Search includes
filenames, embedded GD3 metadata and curated server descriptions; for example,
`author:alice` or `game:demo`. Transfers pause audio and validate packet and file
checksums. Cancelling a partial download reloads the bundled fallback.

`make -C default PLAYER_NETWORK=0` omits networking and its UART buffers.
The default uses 115200 baud temporarily; `PLAYER_NETWORK_BAUD=9600` keeps the
saved baud. Build flags, the PCM backend, GD3 decoding, title scrolling and the
network browser are maintained together in [player_common](player_common/README.md).
Every repository includes its own copy and builds with the unmodified upstream
kernel. Deploy only the padded `.uze`; packrom appends its bundled data using
`dependency=`. No separate runtime data file is required.

## Keyboard, mouse and joypad input

Port 1 accepts a joypad or SNES/Hyperkin mouse. Port 2 accepts an Uzebox keyboard
interface, or a second joypad/mouse. Mouse buttons and movement work on either
port; a mouse on port 1 can be used with the keyboard on port 2.

- **Arrows:** move the pointer; **Enter/Space:** activate the pointed control.
- **O:** open the bundled/SD browser; **Escape:** close the browser or cancel.
- **N:** open Network from the SD browser. In Network, **S** opens search
  and **Page Up/Page Down** change pages. Type the query directly; **Enter**
  accepts, **Backspace/Delete** erases, and **Escape** restores the old query.
- Shift and Caps Lock work for text, including punctuation such as `author:`.

Keyboard polling runs once per VSync and cannot relatch the controller bus
between a mouse's standard and extended words. Mouse events use separate UI
bits so a click cannot also become joypad X/A. The input implementation and
decoder are shared in `player_common/player_input.*` and `player_keyboard.*`.
Only the single padded `.uze` is needed on the SD card.
