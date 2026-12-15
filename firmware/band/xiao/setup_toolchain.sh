#!/bin/sh
# Install arduino-cli and the Seeed nRF52 core (Adafruit Bluefruit based) under ~/.local. No sudo.
# Verified on Ubuntu 24.04 aarch64: the Seeed index ships aarch64-linux-gnu builds of
# arm-none-eabi-gcc 9-2019q4, nrfjprog and CMSIS. Also works on x86_64 Linux (CI).
set -eu
mkdir -p "$HOME/.local/bin" "$HOME/.local/share/arduino-cli"
export PATH="$HOME/.local/bin:$PATH"
case "$(uname -m)" in
  aarch64|arm64) ARCH=ARM64 ;;
  x86_64) ARCH=64bit ;;
  *) echo "unsupported host $(uname -m)" >&2; exit 1 ;;
esac
if ! command -v arduino-cli >/dev/null 2>&1; then
  V=${ARDUINO_CLI_VERSION:-1.6.0}
  curl -fsSL "https://github.com/arduino/arduino-cli/releases/download/v$V/arduino-cli_${V}_Linux_${ARCH}.tar.gz" \
    | tar xz -C "$HOME/.local/bin" arduino-cli
fi
export ARDUINO_DIRECTORIES_DATA="$HOME/.local/share/arduino15"
export ARDUINO_DIRECTORIES_DOWNLOADS="$HOME/.local/share/arduino15/staging"
export ARDUINO_DIRECTORIES_USER="$HOME/.local/share/arduino-user"
CFG="$HOME/.local/share/arduino-cli/arduino-cli.yaml"
[ -f "$CFG" ] || arduino-cli config init --dest-dir "$HOME/.local/share/arduino-cli"
A="arduino-cli --config-file $CFG"
$A config add board_manager.additional_urls https://files.seeedstudio.com/arduino/package_seeeduino_boards_index.json 2>/dev/null || true
$A core update-index
$A core install Seeeduino:nrf52@${SEEED_NRF52_VERSION:-1.1.13}
# The core's .uf2 packaging step calls `python`; Ubuntu ships only python3.
command -v python >/dev/null 2>&1 || ln -sf "$(command -v python3)" "$HOME/.local/bin/python"
# The compile recipe also packages the DFU .zip with adafruit-nrfutil (the core bundles it for macOS and
# Windows only). It is a Python tool; nothing is uploaded.
if ! command -v adafruit-nrfutil >/dev/null 2>&1; then
  if command -v uv >/dev/null 2>&1; then uv tool install adafruit-nrfutil
  else python3 -m pip install --user adafruit-nrfutil; fi
fi
$A core list
