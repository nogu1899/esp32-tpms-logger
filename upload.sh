#!/bin/bash
set -e

cd "$(dirname "$0")"

PORT=/dev/ttyACM0
ESPTOOL="$HOME/.venvs/esptool/bin/python"

if [ ! -e "$PORT" ]; then
    echo "ERROR: $PORT が見つかりません"
    echo "Windows側で usbipd の状態を確認してください"
    exit 1
fi

if [ ! -f ".pio/build/esp32-s3/firmware-combined.bin" ]; then
    echo "ERROR: firmware-combined.bin がありません"
    echo "先にDev Containerでビルドしてください"
    exit 1
fi

"$ESPTOOL" -m esptool \
    --chip esp32s3 \
    --port "$PORT" \
    --baud 460800 \
    --before default_reset \
    --after hard_reset \
    write_flash \
    0x0 .pio/build/esp32-s3/firmware-combined.bin