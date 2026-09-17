FROM mcr.microsoft.com/devcontainers/base:ubuntu-24.04

RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y \
        build-essential \
        git \
        python3 \
        python3-pip \
        python3-venv \
        pkg-config \
        libsdl2-dev \
        usbutils \
        udev \
        ca-certificates \
    && rm -rf /var/lib/apt/lists/*

# PlatformIO専用Python環境
RUN python3 -m venv /opt/platformio \
    && /opt/platformio/bin/pip install --upgrade pip \
    && /opt/platformio/bin/pip install platformio

ENV PATH="/opt/platformio/bin:${PATH}"
