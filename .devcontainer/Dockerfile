FROM mcr.microsoft.com/devcontainers/base:ubuntu-24.04

RUN apt-get update \
    && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential \
        git \
        gh \
        python3 \
        python3-pip \
        python3-venv \
        pkg-config \
        libsdl2-dev \
        usbutils \
        udev \
        ca-certificates \
        curl \
    && rm -rf /var/lib/apt/lists/*