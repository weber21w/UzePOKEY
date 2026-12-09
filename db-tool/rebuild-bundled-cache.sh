#!/bin/sh
set -eu
SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
DB_SIZE=${UZEPOKEY_DB_SIZE:-auto}
DB_RESERVE=${UZEPOKEY_DB_RESERVE:-4M}
exec python3 "$SCRIPT_DIR/build_custom_database.py" \
  "$SCRIPT_DIR/saps" \
  --output "$SCRIPT_DIR/ASMA_writable.bin" \
  --tail-size "$DB_SIZE" \
  --dir-entries 1024 \
  --spi-banks 64 \
  --reserve "$DB_RESERVE" \
  --prebuilt-header "$SCRIPT_DIR/prebuilt_saps.inc" \
  "$@"
