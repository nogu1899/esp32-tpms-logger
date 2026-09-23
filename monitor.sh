#!/usr/bin/env bash
set -Eeuo pipefail

# ============================================================
# ESP32-S3 Serial Monitor helper for WSL
#
# - Finds ESP32-S3 by VID:PID 303a:1001
# - Re-attaches it to WSL with usbipd after power cycle
# - Detects current /dev/ttyACM* or /dev/ttyUSB*
# - Starts pyserial miniterm at 115200 bps
#
# Run from WSL host (not inside the Dev Container).
# ============================================================

VIDPID="${VIDPID:-303a:1001}"
BAUD="${BAUD:-115200}"
WAIT_SECONDS="${WAIT_SECONDS:-15}"

USBIPD="/mnt/c/Program Files/usbipd-win/usbipd.exe"
PYTHON_ESPT="${HOME}/.venvs/esptool/bin/python"

log() {
    printf '[monitor] %s\n' "$*"
}

die() {
    printf '[monitor] ERROR: %s\n' "$*" >&2
    exit 1
}

find_tty() {
    local dev=""

    # ESP32-S3 USB CDC normally appears as ttyACM.
    # Fall back to ttyUSB for completeness.
    dev="$(
        {
            ls -1t /dev/ttyACM* 2>/dev/null || true
            ls -1t /dev/ttyUSB* 2>/dev/null || true
        } | sed -n '1p'
    )"

    if [[ -n "${dev}" && -e "${dev}" ]]; then
        printf '%s\n' "${dev}"
        return 0
    fi

    return 1
}

get_usbipd_list() {
    # usbipd may print a warning (for example about edevmon).
    # Do not let such a warning/non-zero status abort this script.
    "${USBIPD}" list 2>&1 || true
}

find_busid_from_list() {
    local listing="$1"

    # Important:
    # Do not "exit" awk early here. With `set -o pipefail`, an early
    # consumer exit can make a Windows process on the left side of a
    # pipe report a broken pipe and terminate this script.
    printf '%s\n' "${listing}" |
        awk -v vidpid="${VIDPID}" '
            BEGIN { found = 0 }
            {
                line = tolower($0)
                target = tolower(vidpid)

                if (!found && index(line, target)) {
                    print $1
                    found = 1
                }
            }
        '
}

wait_for_tty() {
    local i dev

    for ((i = 1; i <= WAIT_SECONDS * 2; i++)); do
        if dev="$(find_tty)"; then
            printf '%s\n' "${dev}"
            return 0
        fi

        sleep 0.5
    done

    return 1
}

# ------------------------------------------------------------
# Preconditions
# ------------------------------------------------------------

[[ -x "${USBIPD}" ]] ||
    die "usbipd-win が見つかりません: ${USBIPD}"

[[ -x "${PYTHON_ESPT}" ]] ||
    die "esptool用Pythonが見つかりません: ${PYTHON_ESPT}"

# ------------------------------------------------------------
# Detect / attach USB
# ------------------------------------------------------------

TTY=""

if TTY="$(find_tty)"; then
    log "USB serial already available: ${TTY}"
else
    log "USB serial device is not attached to WSL."

    USBIPD_LIST="$(get_usbipd_list)"
    BUSID="$(find_busid_from_list "${USBIPD_LIST}")"

    if [[ -z "${BUSID}" ]]; then
        echo
        printf '%s\n' "${USBIPD_LIST}"
        echo
        die "VID:PID ${VIDPID} のESP32が見つかりません。ESP32の電源/USB接続を確認してください。"
    fi

    log "Found ESP32: BUSID=${BUSID}, VID:PID=${VIDPID}"
    log "Attaching USB device to WSL..."

    # Show usbipd output instead of hiding it.
    # This makes failures such as bind/driver issues visible.
    if ! "${USBIPD}" attach --wsl --busid "${BUSID}"; then
        echo
        log "usbipd attach returned an error. Current usbipd state:"
        printf '%s\n' "$(get_usbipd_list)"
        die "WSLへのUSB attachに失敗しました。"
    fi

    log "Waiting for Linux serial device..."

    if ! TTY="$(wait_for_tty)"; then
        echo
        log "Current usbipd state:"
        printf '%s\n' "$(get_usbipd_list)"
        echo
        die "/dev/ttyACM* または /dev/ttyUSB* が ${WAIT_SECONDS} 秒以内に現れませんでした。"
    fi

    log "USB serial attached: ${TTY}"
fi

# ------------------------------------------------------------
# Permission check
# ------------------------------------------------------------

if [[ ! -r "${TTY}" || ! -w "${TTY}" ]]; then
    log "Current user: $(id -un)"
    log "Groups: $(id -Gn)"
    die "${TTY} を読み書きできません。dialout グループを確認してください。"
fi

# ------------------------------------------------------------
# Start serial monitor
# ------------------------------------------------------------

echo
log "Starting serial monitor"
log "Port : ${TTY}"
log "Baud : ${BAUD}"
log "Exit : Ctrl+]"
echo

exec "${PYTHON_ESPT}" -m serial.tools.miniterm \
    "${TTY}" \
    "${BAUD}"
