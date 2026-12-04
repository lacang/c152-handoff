#!/bin/bash
# Reproduce c152-ui-v3-fix.bin byte-for-byte (sha256 a3ab5e0b...b713c, 2,115,920 bytes).
#
# Why this is more than "pio run":
#  1. main.cpp / bridge_client.cpp embed __DATE__ __TIME__ (C152_BOOT fw=, hello["fw"]) and
#     chip-debug-report.cpp (framework) embeds it too. GCC honours SOURCE_DATE_EPOCH, so we
#     rebuild each object with the epoch of the original build (all UTC):
#        chip-debug-report.cpp.o  Dec  4 2026 14:49:57  -> 1796395797
#        bridge_client.cpp.o      Dec  4 2026 14:49:47  -> 1796395787
#        main.cpp.o               Dec  4 2026 15:04:16  -> 1796396656
#  2. The ELF SHA-256 stored in the app descriptor (image offset 0xB0) depends on the absolute
#     source path (debug info). The original build ran in /workspace/c152-handoff/C152/greenfield.
#     Building from another path gives the same code but a different 32-byte ELF hash + the
#     33-byte trailer (checksum + validation hash): 65 bytes differ in total.
#     Set GREENFIELD_DIR to that exact path (or bind-mount it there) for a bit-exact image.
#  3. platformio.pinned.ini pins the -I paths to framework-arduinoespressif32-esp32s3-libs@3.3.12
#     (a machine that also has espressif32@9.0.0 installed resolves the un-versioned package to 4.0.0).
set -euo pipefail
GREENFIELD_DIR="${GREENFIELD_DIR:-/workspace/c152-handoff/C152/greenfield}"
PIO="${PIO:-pio}"
cd "$GREENFIELD_DIR"
INI=docs/fw-ui-v3-fix/platformio.pinned.ini
B=.pio/build/m5stack-stopwatch
run() { SOURCE_DATE_EPOCH=$1 $PIO run -v -c "$INI" -e m5stack-stopwatch; }
run 1796395797
rm -f $B/src/bridge_client.cpp.o; run 1796395787
rm -f $B/src/main.cpp.o;          run 1796396656
sha256sum $B/firmware.bin
echo "expected a3ab5e0b636f5cc575c9b39bd859e312fdd5546ccd83b6f936546d72cf1b713c"
