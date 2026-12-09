# UzePOKEY SAP and ASMA databases

`build_custom_database.py` recursively converts SAP type B/C files to UZPD
register streams and packs them into the LIDX/USDC dependency appended to the
ROM.

## Curated database

Put short-named SAP files in `db-tool/saps/`, then run `make` from `default/`.
The Makefile generates `ASMA_writable.bin` and `prebuilt_saps.inc`.

The prebuilt include is intended only for curated sets of at most 63 files. It
lets a loose root filename find an embedded MD5 without running the SAP loader.

## Full ASMA tree

```sh
python3 db-tool/build_custom_database.py /path/to/asma \
  -o db-tool/ASMA_full.bin \
  --dir-entries 16384 \
  --tail-size auto \
  --spi-banks 64 \
  --skip-oversize \
  -j 8
```

Do not request `--prebuilt-header` for the complete archive. Cached entries are
shown by scanning the USDC directory, so source filenames need not be unique or
short.

`--spi-banks` is the playback capacity in 64K banks. The UzePOKEY default is 64
banks, or 4 MiB, matching `spiram=4096` in `gameinfo.properties`.
`--skip-oversize` omits streams that cannot be copied into that RAM.

SAP `TIME` tags determine capture duration. Missing or zero times use
`--default-length` (three minutes by default). MD5-specific corrections may be
placed in `Songlengths.override.md5`.

Type D and S files are skipped. Generated streams use UZPD v3 with a 56-byte
header and 32 initial POKEY registers.
