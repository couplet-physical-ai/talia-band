#!/usr/bin/env python3
"""Structural check of the TALIA Band capture gate: "capturing implies REC LED on" lives in one place.

Derived from the TALIA Key firmware (first-party, see firmware/vendor/signal-key-core/PROVENANCE.md), re-targeted at the Band tree.

Fails (exit 1) if, anywhere under firmware/band/{core,xiao,host} or firmware/vendor/signal-key-core:
  - hal_pdm_start / hal_pdm_stop is called outside band/core/band_mic.c (or a HAL implementation),
  - sk_mic_start / sk_mic_stop is called outside the vendored sk_rec.c (band_mic.c defines them),
  - sk_rec_start / sk_rec_stop / sk_rec_enforce is called outside band/core/band_device.c (the state machine),
  - sk_led_set is called outside the vendored sk_rec.c (sk_led.c defines it),
  - BAND_PIN_REC_LED / SK_GPIO_REC_LED_DRV is named outside the pin headers, the vendored sk_led.c, the HAL
    implementations and the host tests (which read the pad to check the invariant),
  - BAND_PIN_MOTOR is driven outside band_haptic.c (the motor must never be switched ad hoc).
Also fails if a portable-core file (band/core, vendor) includes an Arduino / nRF / Zephyr / Bluefruit header.
Reads files only. Comments are stripped before matching. --self-test proves the matcher catches violations.
"""
import pathlib
import re
import sys

FW = pathlib.Path(__file__).resolve().parents[2]          # firmware/
SCAN = [FW / "band" / "core", FW / "band" / "xiao", FW / "band" / "host", FW / "vendor" / "signal-key-core"]
HALS = {"band/xiao/talia_band/hal_xiao.cpp", "band/host/hal_host.c"}

RULES = [
    (r"\bhal_pdm_(start|stop)\s*\(", {"band/core/band_mic.c", "band/core/band_hal.h"} | HALS),
    (r"\bsk_mic_(start|stop)\s*\(", {"vendor/signal-key-core/sk_rec.c", "band/core/band_mic.c",
                                     "band/core/compat/sk_mic.h"}),
    (r"\bsk_rec_(start|stop|enforce)\s*\(", {"band/core/band_device.c", "vendor/signal-key-core/sk_rec.c",
                                             "vendor/signal-key-core/sk_rec.h"}),
    (r"\bsk_led_set\s*\(", {"vendor/signal-key-core/sk_rec.c", "vendor/signal-key-core/sk_led.c",
                            "vendor/signal-key-core/sk_led.h"}),
    (r"\b(BAND_PIN_REC_LED|SK_GPIO_REC_LED_DRV)\b", {"band/core/band_pins.h", "band/core/compat/sk_pins.h",
                                                      "vendor/signal-key-core/sk_led.c", "band/host/test_main.c"} | HALS),
    (r"\bBAND_PIN_MOTOR\b", {"band/core/band_pins.h", "band/core/band_haptic.c", "band/host/test_main.c"} | HALS),
]
VENDOR_INCLUDE = re.compile(r'#\s*include\s*[<"](Arduino|nrf|bluefruit|zephyr|PDM|Adafruit|esp_|driver/|freertos/|sdkconfig)',
                            re.I)
PORTABLE = ("band/core/", "vendor/signal-key-core/")


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def violations(rel: str, text: str) -> list:
    bad = []
    code = strip_comments(text)
    for pattern, allowed in RULES:
        if rel in allowed:
            continue
        for m in re.finditer(pattern, code):
            line = code.count("\n", 0, m.start()) + 1
            bad.append(f"{rel}:{line}: {m.group(0).strip()} is reserved for {sorted(allowed)}")
    if rel.startswith(PORTABLE):
        for m in VENDOR_INCLUDE.finditer(code):
            bad.append(f"{rel}: vendor include {m.group(0)} in the portable core")
    return bad


def main() -> int:
    if "--self-test" in sys.argv:
        probe = {
            "band/core/band_device.c": "void f(void){ sk_mic_start(0,0); hal_pdm_stop(); sk_rec_start(0,0); }",
            "band/xiao/talia_band/talia_band.ino": "void g(){ sk_led_set(0, 1); digitalWrite(BAND_PIN_REC_LED, 0); }",
            "band/core/band_key.c": "/* sk_led_set( in a comment is fine */ int x; void h(void){ hal_gpio_set(BAND_PIN_MOTOR,1); }",
            "band/core/band_json.c": "#include <Arduino.h>\n",
            "band/core/band_mic.c": "int s(void){ return hal_pdm_start(16000); }",
        }
        got = {k: len(violations(k, v)) for k, v in probe.items()}
        want = {"band/core/band_device.c": 2, "band/xiao/talia_band/talia_band.ino": 2, "band/core/band_key.c": 1,
                "band/core/band_json.c": 1, "band/core/band_mic.c": 0}
        print("self-test:", "ok" if got == want else f"FAILED {got}")
        return 0 if got == want else 1
    bad = []
    files = [p for d in SCAN if d.exists() for p in d.rglob("*") if p.suffix in (".c", ".h", ".cpp", ".ino")]
    for path in files:
        rel = path.relative_to(FW).as_posix()
        bad += violations(rel, path.read_text(encoding="utf-8"))
    if bad:
        print("capture gate check FAILED:")
        for b in bad:
            print("  " + b)
        return 1
    print(f"capture gate check ok ({len(files)} files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
