#!/usr/bin/env bash

set -euo pipefail


# ==================================================
# Config
# ==================================================

BUILD_DIR=".pio/build/esp32-s3"

FIRMWARE_BIN="${BUILD_DIR}/firmware.bin"
COMBINED_BIN="${BUILD_DIR}/firmware-combined.bin"

ESPTOOL_PY="${HOME}/.venvs/esptool/bin/python"

# ESP32-S3 USB JTAG / Serial
USB_VIDPID="303a:1001"

# USB再接続後の待ち時間
USB_WAIT_COUNT=20
USB_WAIT_SEC=0.5


# ==================================================
# Find usbipd.exe
# ==================================================

find_usbipd()
{
    # --------------------------------------------------
    # Windows PATHがWSLへ取り込まれている場合
    # --------------------------------------------------

    if command -v usbipd.exe >/dev/null 2>&1; then

        command -v usbipd.exe

        return 0
    fi


    # --------------------------------------------------
    # usbipd-win標準インストール先
    # --------------------------------------------------

    local candidate

    candidate="/mnt/c/Program Files/usbipd-win/usbipd.exe"


    if [[ -f "${candidate}" ]]; then

        echo "${candidate}"

        return 0
    fi


    return 1
}


# ==================================================
# Find serial port
# ==================================================

find_serial_port()
{
    local port=""


    # ESP32-S3 native USB
    port=$(
        compgen -G "/dev/ttyACM*" \
        | head -n 1 \
        || true
    )


    if [[ -n "${port}" ]]; then

        echo "${port}"

        return 0
    fi


    # USB-UARTタイプも念のため対応
    port=$(
        compgen -G "/dev/ttyUSB*" \
        | head -n 1 \
        || true
    )


    if [[ -n "${port}" ]]; then

        echo "${port}"

        return 0
    fi


    return 1
}


# ==================================================
# Find ESP32 BUSID
# ==================================================

find_usb_busid()
{
    local usbipd="$1"

    local busid=""


    busid=$(
        "${usbipd}" list 2>/dev/null \
        | tr -d '\r' \
        | awk \
            -v vidpid="${USB_VIDPID}" \
            '$0 ~ vidpid { print $1; exit }'
    )


    echo "${busid}"
}


# ==================================================
# Reconnect USB to WSL
# ==================================================

reconnect_usb()
{
    echo
    echo "ESP32 USBデバイスがWSLに見つかりません。"
    echo "usbipdで自動再接続を試みます..."
    echo


    # --------------------------------------------------
    # usbipd.exe検索
    # --------------------------------------------------

    local usbipd

    usbipd="$(
        find_usbipd
    )" || true


    if [[ -z "${usbipd}" ]]; then

        echo "ERROR: usbipd.exe が見つかりません"
        echo
        echo "確認してください:"
        echo
        echo '  ls "/mnt/c/Program Files/usbipd-win/usbipd.exe"'
        echo

        return 1
    fi


    echo "usbipd:"
    echo "  ${usbipd}"
    echo


    # --------------------------------------------------
    # BUSID検索
    # --------------------------------------------------

    local busid

    busid="$(
        find_usb_busid "${usbipd}"
    )"


    if [[ -z "${busid}" ]]; then

        echo "ERROR: Windows側でESP32が見つかりません"
        echo
        echo "探しているVID:PID:"
        echo
        echo "  ${USB_VIDPID}"
        echo
        echo "Windows側で:"
        echo
        echo "  usbipd list"
        echo
        echo "を確認してください。"

        return 1
    fi


    echo "ESP32 BUSID:"
    echo "  ${busid}"
    echo


    # --------------------------------------------------
    # 古いattach状態を解除
    # --------------------------------------------------

    echo "既存のattach状態を解除します..."

    "${usbipd}" \
        detach \
        --busid "${busid}" \
        >/dev/null 2>&1 \
        || true


    sleep 0.5


    # --------------------------------------------------
    # WSLへattach
    # --------------------------------------------------

    echo "WSLへESP32をattachします..."


    if ! "${usbipd}" \
        attach \
        --wsl \
        --busid "${busid}"
    then

        echo
        echo "ERROR: usbipd attach に失敗しました"
        echo
        echo "Windows側で usbipd list を確認してください。"
        echo
        echo "DEVICE が Not shared の場合は、"
        echo "管理者PowerShellで一度だけ:"
        echo
        echo "  usbipd bind --busid ${busid}"
        echo
        echo "を実行してください。"

        return 1
    fi


    # --------------------------------------------------
    # tty出現待ち
    # --------------------------------------------------

    echo
    echo "/dev/ttyACM* の出現を待っています..."


    local port=""


    for ((i=1; i<=USB_WAIT_COUNT; i++)); do

        port="$(
            find_serial_port \
            || true
        )"


        if [[ -n "${port}" ]]; then

            echo
            echo "USB接続成功:"
            echo "  ${port}"

            return 0
        fi


        sleep "${USB_WAIT_SEC}"
    done


    echo
    echo "ERROR:"
    echo "usbipd attach は成功しましたが"
    echo "/dev/ttyACM* が現れませんでした"
    echo
    echo "確認:"
    echo
    echo "  dmesg | tail -30"
    echo

    return 1
}


# ==================================================
# Ensure serial port
# ==================================================

ensure_serial_port()
{
    local port=""


    port="$(
        find_serial_port \
        || true
    )"


    # --------------------------------------------------
    # すでに存在
    # --------------------------------------------------

    if [[ -n "${port}" ]]; then

        echo "${port}"

        return 0
    fi


    # --------------------------------------------------
    # 無ければ自動再接続
    # --------------------------------------------------

    reconnect_usb >&2


    port="$(
        find_serial_port \
        || true
    )"


    if [[ -z "${port}" ]]; then

        return 1
    fi


    echo "${port}"
}


# ==================================================
# Check firmware
# ==================================================

check_firmware()
{
    # --------------------------------------------------
    # Combined firmware
    # --------------------------------------------------

    if [[ ! -f "${COMBINED_BIN}" ]]; then

        echo "ERROR:"
        echo "${COMBINED_BIN}"
        echo "がありません"
        echo
        echo "先にDev Containerで:"
        echo
        echo "  pio run -e esp32-s3"
        echo

        exit 1
    fi


    # --------------------------------------------------
    # Stale check
    # --------------------------------------------------

    if [[ -f "${FIRMWARE_BIN}" ]] &&
       [[ "${FIRMWARE_BIN}" -nt "${COMBINED_BIN}" ]]
    then

        echo "ERROR:"
        echo "firmware-combined.bin が firmware.bin より古いです"
        echo
        echo "Dev Containerで再ビルドしてください:"
        echo
        echo "  pio run -e esp32-s3"
        echo

        exit 1
    fi


    # --------------------------------------------------
    # esptool
    # --------------------------------------------------

    if [[ ! -f "${ESPTOOL_PY}" ]]; then

        echo "ERROR:"
        echo "esptool用Pythonが見つかりません"
        echo
        echo "期待パス:"
        echo "  ${ESPTOOL_PY}"
        echo

        exit 1
    fi
}


# ==================================================
# Upload
# ==================================================

upload_firmware()
{
    local port="$1"


    echo
    echo "========================================"
    echo " ESP32-S3 firmware upload"
    echo "========================================"
    echo

    echo "Port:"
    echo "  ${port}"

    echo

    echo "Firmware:"
    echo "  ${COMBINED_BIN}"

    echo


    "${ESPTOOL_PY}" \
        -m esptool \
        --chip esp32s3 \
        --port "${port}" \
        --baud 460800 \
        --before default_reset \
        --after hard_reset \
        write_flash \
        0x0 "${COMBINED_BIN}"
}


# ==================================================
# Main
# ==================================================

check_firmware


echo "ESP32 USB接続を確認しています..."


SERIAL_PORT="$(
    ensure_serial_port
)"


if [[ -z "${SERIAL_PORT}" ]]; then

    echo
    echo "ERROR:"
    echo "ESP32のシリアルポートを取得できません"

    exit 1
fi


echo
echo "使用ポート:"
echo "  ${SERIAL_PORT}"


# ==================================================
# First upload
# ==================================================

if upload_firmware "${SERIAL_PORT}"; then

    echo
    echo "========================================"
    echo " Upload complete"
    echo "========================================"

    exit 0
fi


# ==================================================
# Retry once
#
# ESP32-S3のUSB resetによって
# WSLのUSB attachが切れた場合に対応。
# ==================================================

echo
echo "最初の書き込みに失敗しました。"
echo "USBを再接続して1回だけ再試行します..."
echo


reconnect_usb


SERIAL_PORT="$(
    find_serial_port \
    || true
)"


if [[ -z "${SERIAL_PORT}" ]]; then

    echo
    echo "ERROR:"
    echo "USB再接続後もシリアルポートがありません"

    exit 1
fi


echo
echo "再試行ポート:"
echo "  ${SERIAL_PORT}"


upload_firmware "${SERIAL_PORT}"


echo
echo "========================================"
echo " Upload complete"
echo "========================================"