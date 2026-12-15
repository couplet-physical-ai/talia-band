#!/usr/bin/env python3
"""Structural check of the capture gate: "capturing implies REC LED on" must be enforced in one place.

Fails (exit 1) if, anywhere under firmware/core, firmware/esp32s3 or firmware/twin:
  - hal_i2s_rx_start / hal_i2s_rx_stop is called outside core/sk_mic.c (or a HAL implementation),
  - sk_mic_start / sk_mic_stop is called outside core/sk_rec.c,
  - sk_led_set is called outside core/sk_rec.c (sk_led.c defines it),
  - SK_GPIO_REC_LED_DRV is used outside core/sk_led.c and core/sk_pins.h (the twin/tests may read the pad).
Also fails if any firmware/core file includes an ESP-IDF / FreeRTOS / sdkconfig header.
Reads files only. Comments are stripped before matching. --self-test proves the matcher catches violations.
"""
import pathlib
import re
import sys

FW = pathlib.Path(__file__).resolve().parent.parent
SCAN = [FW / "core", FW / "esp32s3" / "main", FW / "twin"]

RULES = [
    # (call regex, files allowed to call it)
    (r"\bhal_i2s_rx_(start|stop)\s*\(", {"core/sk_mic.c", "core/hal.h", "esp32s3/main/hal_esp32s3.c"}),
    (r"\bsk_mic_(start|stop)\s*\(", {"core/sk_rec.c", "core/sk_mic.c", "core/sk_mic.h"}),
    (r"\bsk_led_set\s*\(", {"core/sk_rec.c", "core/sk_led.c", "core/sk_led.h"}),
    (r"\bSK_GPIO_REC_LED_DRV\b", {"core/sk_led.c", "core/sk_pins.h", "twin/signal_key_twin.c"}),
]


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
    return bad


def main() -> int:
    if "--self-test" in sys.argv:
        probe = {"core/sk_device.c": "void f(void){ sk_mic_start(0,0); }",
                 "esp32s3/main/main.c": "void g(void){ hal_i2s_rx_stop(); sk_led_set(0, 1); }",
                 "core/sk_oled.c": "/* sk_led_set( in a comment is fine */ int x;"}
        got = {k: len(violations(k, v)) for k, v in probe.items()}
        print("self-test:", got)
        return 0 if got == {"core/sk_device.c": 1, "esp32s3/main/main.c": 2, "core/sk_oled.c": 0} else 1
    bad = []
    files = [p for d in SCAN if d.exists() for p in d.rglob("*") if p.suffix in (".c", ".h")]
    for path in files:
        rel = path.relative_to(FW).as_posix()
        bad += violations(rel, path.read_text(encoding="utf-8"))
    # the portable core must not include any vendor/SDK header
    for path in (FW / "core").rglob("*"):
        if path.suffix in (".c", ".h"):
            for m in re.finditer(r'#\s*include\s*[<"](esp_|driver/|freertos/|soc/|hal/|sdkconfig)', path.read_text(encoding="utf-8")):
                bad.append(f"{path.relative_to(FW).as_posix()}: vendor include {m.group(0)} in the portable core")
    if bad:
        print("capture gate check FAILED:")
        for b in bad:
            print("  " + b)
        return 1
    print(f"capture gate check ok ({len(files)} files)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
