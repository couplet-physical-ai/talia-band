#!/bin/sh
# Build and run the TALIA Band core host tests (simulated HAL; no hardware, files or network besides the
# fixtures it reads).
#
#   firmware/band/host/run_tests.sh            all tests (ASan + UBSan)
#   firmware/band/host/run_tests.sh <name>     one test (e.g. fixtures)
#   CC=clang EXTRA_CFLAGS=... firmware/band/host/run_tests.sh
#
# Also runs the capture-gate structural check (firmware/band/tools/check_gate.py, plus its self-test) and the
# battery/charger/haptic pin check (firmware/band/tools/check_power_pins.py, plus its self-test).
# The vendored libopus (firmware/vendor/opus) is compiled once into firmware/build/host/opus (only changed files
# are rebuilt) with band_opus_config.h forced in, AddressSanitizer on, and without the core's -Werror/-Wconversion
# and UBSan: libopus relies on shifting negative values, which UBSan reports.
# Output binary: firmware/build/host/test_band (git-ignored).
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
BAND=$(dirname "$HERE")
FW=$(dirname "$BAND")
ROOT=$(dirname "$FW")
OUT="$FW/build/host"
CC=${CC:-gcc}
mkdir -p "$OUT/opus"
cd "$FW"
OPUS=vendor/opus
OPUS_CONFIG=band/core/band_opus_config.h
export CC OPUS_CONFIG OPUS OUT
find "$OPUS" -name '*.c' | sort | xargs -P "$(nproc 2>/dev/null || echo 4)" -n 1 sh -c '
    o="$OUT/opus/$(echo "$1" | tr / _ | sed "s/\.c\$/.o/")"
    if [ ! "$o" -nt "$1" ] || [ ! "$o" -nt "$OPUS_CONFIG" ]; then
        "$CC" -std=c11 -O1 -g -w -fsanitize=address -include "$OPUS_CONFIG" -I"$OPUS/include" -I"$OPUS/celt" \
            -I"$OPUS/silk" -I"$OPUS/silk/fixed" -I"$OPUS/src" -c "$1" -o "$o"
    fi' sh
rm -f "$OUT/libopus_host.a"
ar rcs "$OUT/libopus_host.a" "$OUT"/opus/*.o
"$CC" -std=c11 -O1 -g -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes -Wvla -Wconversion -Wno-sign-conversion \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    ${EXTRA_CFLAGS:-} -Iband/core -Iband/core/compat -Ivendor/signal-key-core -Iband/host -I"$OPUS/include" \
    vendor/signal-key-core/sk_led.c vendor/signal-key-core/sk_rec.c \
    band/core/compat/sk_amp_none.c band/core/band_mic.c band/core/band_json.c band/core/band_proto.c \
    band/core/band_key.c band/core/band_haptic.c band/core/band_battery.c band/core/band_audio.c \
    band/core/band_power.c band/core/band_codec.c band/core/band_device.c band/core/band_link.c band/host/hal_host.c \
    band/host/test_main.c "$OUT/libopus_host.a" -lm -o "$OUT/test_band"
python3 "$BAND/tools/check_gate.py" --self-test
python3 "$BAND/tools/check_gate.py"
python3 "$BAND/tools/check_power_pins.py" --self-test
python3 "$BAND/tools/check_power_pins.py"
exec timeout 120 "$OUT/test_band" "$ROOT/protocol/fixtures" "$@"
