# Current published build

The source now builds against unmodified upstream Uzebox commit `0d8af44` with
`NO_CHANNELS=1`: 53,250 bytes flash and 3,293 bytes static SRAM. The native host
converter rebuilds the bundled cache from the included SAP inputs. packrom's
`dependency=` support embeds that cache in the single padded `UZEPOKEY.UZE`.

An AVR emulator with 128 KiB SPI RAM loads a bundled SAP entry from that UZE
without loose SAP/VGM/cache files, reproduces the cached VGM bytes in SPI RAM,
displays its filename fallback, advances the timer and generates audio. The
shared title scroller and fresh-checkout binary comparison also pass.

The following sections retain earlier database/conversion development notes;
the current default uses the UPKC cache and a 128 KiB playback target.

# UzePOKEY first-pass status

## Implemented

- SAP type B and C loading and 6502 pre-emulation
- PAL/NTSC FASTPLAY timing
- 32-register mono/dual-POKEY capture
- Native 15,720 Hz POKEY synthesis
- Root-directory `.SAP` browser
- ASMA directory database builder using SAP `TIME` metadata
- Full detected SPI-RAM use for prebuilt cached streams; packaged target is
  64 banks (4 MiB)
- Explicit rejection of SAP type D and S in this first pass

## Validation completed

- Host converter builds with `-Wall -Wextra -Werror`.
- NTSC type B: `Archon.sap`, 60 Hz, 1,789,773 Hz POKEY clock.
- PAL type C: `Fire_Power.sap`, 50 Hz, 1,773,447 Hz POKEY clock.
- Dual POKEY: `Babbies_First_RMT.sap`, second-chip register writes captured.
- Multisong type B: `Pinhead.sap`, subtune index 5 captured correctly.
- Deterministic sample of 100 supported ASMA files: 100/100 two-second captures passed;
  maximum observed ordered writes in one tick was 22, below the AVR capture limit of 27.
- Bundled LIDX/USDC database validates with two UZPD v3 streams and both source SAP files.

## Still requires Uzebox testing

The current environment did not contain the Uzebox kernel tree or AVR toolchain, so the
final AVR flash/RAM figures and hardware audio output have not been verified. The first
hardware pass should check packed flash size, SRAM stack margin, POKEY timbre, stereo
level, dense-register performance, and SPI-RAM probing.

## Player display fix

- Previous/Next now restores the normal 24-row player display after cached-stream
  copies and raw-SAP pre-emulation.
- Both success and error returns restore the player display, so a failed track load
  cannot leave rendering at the temporary 16-row or 8-row loading height.
- Long title scrolling uses the inherited UzeSID timing and is visible again after
  adjacent-track changes.

## Expanded database and SPI-RAM target

- The normal database reserves 1,024 USDC directory entries, enough for the
  reported 972-subtune set with 52 entries left for additions.
- Cached-stream conversion and playback target 64 SPI-RAM banks (4 MiB).
- `gameinfo.properties` advertises `spiram=4096` KiB.
- `--tail-size auto` still grows the concatenated dependency to fit every
  generated stream, and the normal build now adds a 4 MiB writable reserve.
- Large source sets automatically disable the 63-entry AVR filename lookup and
  remain fully browsable through the USDC directory.

## Merged file browser

- The main SAP browser now combines loose `.SAP` files from the SD root with
  every subtune-zero entry in the USDC database.
- Database rows are paged directly from SD, so the 972-subtune build no longer
  depends on the disabled AVR filename table.
- START opens at the loose-SD entries; SELECT opens at the first database row.
- The former separate cache browser was removed, reducing host-object text size
  despite the merged-browser support.

## SAP zero-page entry points

SAP addresses are now validated by tag presence rather than by treating address
`$0000` as missing. This is required by `Games/Arex.sap`, which loads an actual
initializer at `$0000`. Both Arex subtunes and all 972 supported B/C subtunes in
the ASMA Games directory pass host conversion.
