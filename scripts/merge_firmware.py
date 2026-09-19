Import("env")

import os
import sys
import subprocess


def merge_firmware(source, target, env):
    build_dir = env.subst("$BUILD_DIR")

    platform = env.PioPlatform()

    esptool_dir = platform.get_package_dir("tool-esptoolpy")
    framework_dir = platform.get_package_dir("framework-arduinoespressif32")

    esptool = os.path.join(esptool_dir, "esptool.py")

    bootloader = os.path.join(build_dir, "bootloader.bin")
    partitions = os.path.join(build_dir, "partitions.bin")
    firmware = os.path.join(build_dir, "firmware.bin")

    boot_app0 = os.path.join(
        framework_dir,
        "tools",
        "partitions",
        "boot_app0.bin"
    )

    output = os.path.join(
        build_dir,
        "firmware-combined.bin"
    )

    command = [
        sys.executable,
        esptool,

        "--chip",
        "esp32s3",

        "merge_bin",

        "-o",
        output,

        "--flash_mode",
        "dio",

        "--flash_freq",
        "80m",

        "--flash_size",
        "8MB",

        "0x0000",
        bootloader,

        "0x8000",
        partitions,

        "0xe000",
        boot_app0,

        "0x10000",
        firmware,
    ]

    print()
    print("========================================")
    print(" Creating firmware-combined.bin")
    print("========================================")

    subprocess.check_call(command)

    print()
    print("Combined firmware created:")
    print(output)
    print()


env.AddPostAction(
    "$BUILD_DIR/${PROGNAME}.bin",
    merge_firmware
)