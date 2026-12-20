#!/bin/sh
# Usage: rollback-homespan.sh 0.11|0.12 /dev/cu.usbserial-XXXX
# Writes bootloader, Arduino partition table, otadata reset and app. Does NOT touch NVS (0x9000),
# so HomeSpan pairing/config may survive; add `erase_flash` first for a fully clean start.
set -e
D="$(cd "$(dirname "$0")/../.private/rollback" && pwd)/v$1"
/opt/homebrew/opt/esphome/libexec/bin/python -m esptool --chip esp32 --port "$2" --baud 460800 \
  write_flash 0x1000 "$D/bootloader.bin" 0x8000 "$D/partitions.bin" 0xe000 "$D/boot_app0.bin" 0x10000 "$D/firmware.bin"
