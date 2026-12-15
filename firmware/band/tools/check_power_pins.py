#!/usr/bin/env python3
"""Static check of the TALIA Band battery/charger/haptic pin rules on the XIAO nRF52840 Sense.

These pins are configured only in platform code (hal_xiao.cpp, talia_band.ino), which the host tests cannot
run, so this script checks the source. Hardware reasons: bench notes, unpublished

Fails (exit 1) if:
  - band_pins.h does not map the wired pins: button D1 = P0.03, motor D2 = P0.28, VBAT_EN = P0.14,
    HICHG = P0.13, VBAT ADC = P0.31, ~CHG = P0.17;
  - BAND_PIN_HICHG (P0.13) is ever made an output or written: it reaches BQ25101 ISET through 2.7k, so high
    stops the charge and low selects 100 mA (0.67C for the 150 mAh cell); it must be a high-Z input (50 mA);
  - BAND_PIN_VBAT_EN (P0.14) is ever driven or configured with any level other than 0, or made an input
    (high or floating exposes P0.31 to VBAT while charging);
  - any XIAO source selects high drive (DRIVE_H0H1 / H0S1 / S0H1): P0.28 is "standard drive, low frequency I/O
    only" in the nRF52840 PS, and the AO3400A gate needs no DC current;
  - setup() in talia_band.ino does not call xiao_power_pins_init() before anything else (the Seeed core's
    initVariant() drives P0.14 high before setup());
  - hal_xiao.cpp does not set a SAADC acquisition time of 20 or 40 us (analogSampleTime): the 1M/510k VBAT
    divider is a 338k source and the core's default 3 us is specified for <= 10k;
  - hal_xiao.cpp does not enable REG1 DC/DC both before the SoftDevice (NRF_POWER->DCDCEN) and through it
    (sd_power_dcdc_mode_set(NRF_POWER_DCDC_ENABLE)): the XIAO has the DC/DC inductor (L3 10 uH on DCC);
  - any XIAO source touches DCDCEN0 (REG0): VDDH and DCCH are tied to VDD on the XIAO, there is no REG0 inductor;
  - hal_sleep_off() in hal_xiao.cpp does not take the InternalFS lock and flush the flash cache before
    sd_power_system_off(): bonds live in LittleFS, written through a page cache (erase + rewrite of 4 kB pages).
Reads files only; comments are stripped first. --self-test proves the matcher catches violations.
"""
import pathlib
import re
import sys

FW = pathlib.Path(__file__).resolve().parents[2]          # firmware/
PINS = FW / "band" / "core" / "band_pins.h"
XIAO = FW / "band" / "xiao" / "talia_band"
WIRED = {"BAND_PIN_BUTTON": 3, "BAND_PIN_MOTOR": 28, "BAND_PIN_VBAT_EN": 14, "BAND_PIN_HICHG": 13,
         "BAND_PIN_VBAT_ADC": 31, "BAND_PIN_CHG_N": 17}
WRITERS = r"(hal_gpio_config_output|hal_gpio_set|pad_write|digitalWrite|pinMode|nrf_gpio_pin_(?:set|write|clear|cfg_output))"


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def check_pins(text: str) -> list:
    bad = []
    for name, num in WIRED.items():
        m = re.search(rf"#define\s+{name}\s+(\d+)", text)
        if not m or int(m.group(1)) != num:
            bad.append(f"band_pins.h: {name} must be {num} (wired pin), found {m.group(1) if m else 'nothing'}")
    return bad


def check_source(rel: str, text: str) -> list:
    bad = []
    code = strip_comments(text)
    for m in re.finditer(WRITERS + r"\s*\(\s*BAND_PIN_HICHG\b", code):
        bad.append(f"{rel}: {m.group(1)}(BAND_PIN_HICHG, ...) - P0.13 must stay a high-Z input (50 mA)")
    for m in re.finditer(r"PIN_CNF\[\s*BAND_PIN_HICHG\s*\]\s*=([^;]*);", code):
        if "DIR_Input" not in m.group(1) or "PULL_Disabled" not in m.group(1):
            bad.append(f"{rel}: P0.13 PIN_CNF must be DIR_Input with PULL_Disabled")
    for m in re.finditer(r"(cfg_input|hal_gpio_config_input)\s*\(\s*BAND_PIN_HICHG\b", code):
        bad.append(f"{rel}: {m.group(1)}(BAND_PIN_HICHG) adds a pull resistor on ISET; use the no-pull PIN_CNF")
    for m in re.finditer(WRITERS + r"\s*\(\s*BAND_PIN_VBAT_EN\s*,\s*([^)]*)\)", code):
        if m.group(2).strip() not in ("0", "LOW"):
            bad.append(f"{rel}: {m.group(1)}(BAND_PIN_VBAT_EN, {m.group(2).strip()}) - P0.14 may only be driven 0")
    for m in re.finditer(r"(cfg_input|hal_gpio_config_input)\s*\(\s*BAND_PIN_VBAT_EN\b", code):
        bad.append(f"{rel}: {m.group(1)}(BAND_PIN_VBAT_EN) floats P0.14 - keep it an output driven low")
    for m in re.finditer(r"DRIVE_(H0H1|H0S1|S0H1|H0D1|D0H1)\b", code):
        bad.append(f"{rel}: high drive {m.group(0)} - P0.28 is standard drive, low frequency I/O only")
    if rel.endswith("hal_xiao.cpp"):
        m = re.search(r"\banalogSampleTime\s*\(\s*(\d+)\s*\)", code)
        if not m or int(m.group(1)) not in (20, 40):
            bad.append(f"{rel}: analogSampleTime(40) missing - 338k VBAT divider needs >= 20 us acquisition")
    for m in re.finditer(r"\bDCDCEN0\b|\bsd_power_dcdc0_mode_set\b", code):
        bad.append(f"{rel}: {m.group(0)} - REG0 has no inductor on the XIAO (DCCH/VDDH tied to VDD)")
    if rel.endswith("hal_xiao.cpp"):
        if not re.search(r"NRF_POWER\s*->\s*DCDCEN\s*=\s*[^;]*Enabled", code):
            bad.append(f"{rel}: NRF_POWER->DCDCEN = ...Enabled missing - enable REG1 DC/DC before the SoftDevice")
        if not re.search(r"sd_power_dcdc_mode_set\s*\(\s*NRF_POWER_DCDC_ENABLE\s*\)", code):
            bad.append(f"{rel}: sd_power_dcdc_mode_set(NRF_POWER_DCDC_ENABLE) missing - keep REG1 DC/DC on via the SoftDevice")
    if rel.endswith("hal_xiao.cpp"):
        m = re.search(r"int\s+hal_sleep_off\s*\([^)]*\)\s*\{(.*?)\n\}", code, flags=re.S)
        body = m.group(1) if m else ""
        off = body.find("sd_power_system_off")
        lock, flush = body.find("_lockFS()"), body.find("flash_nrf5x_flush()")
        if off < 0 or lock < 0 or flush < 0 or not (lock < flush < off):
            bad.append(f"{rel}: hal_sleep_off() must InternalFS._lockFS() then flash_nrf5x_flush() before sd_power_system_off()")
    if rel.endswith(".ino"):
        m = re.search(r"void\s+setup\s*\(\s*\)\s*\{(.*?)\n\}", code, flags=re.S)
        body = m.group(1) if m else ""
        calls = re.findall(r"\b([A-Za-z_]\w*)\s*(?:\.\s*\w+\s*)?\(", body)
        if not calls or calls[0] != "xiao_power_pins_init":
            bad.append(f"{rel}: setup() must call xiao_power_pins_init() first (found {calls[:1] or 'nothing'})")
    return bad


def run() -> int:
    bad = check_pins(PINS.read_text())
    files = sorted(p for p in XIAO.iterdir() if p.suffix in (".c", ".cpp", ".h", ".ino"))
    for p in files:
        bad += check_source(str(p.relative_to(FW)), p.read_text())
    for b in bad:
        print("power-pin check:", b)
    if bad:
        return 1
    print(f"power-pin check ok ({len(files)} files)")
    return 0


def self_test() -> int:
    cases = [
        ("hal.cpp", "void f(){ hal_gpio_config_output(BAND_PIN_HICHG, 1); }"),
        ("hal.cpp", "void f(){ pad_write(BAND_PIN_HICHG, 0); }"),
        ("hal.cpp", "void f(){ cfg_input(BAND_PIN_HICHG, PULL_Pullup, 0); }"),
        ("hal.cpp", "void f(){ NRF_P0->PIN_CNF[BAND_PIN_HICHG] = DIR_Output | PULL_Disabled; }"),
        ("hal.cpp", "void f(){ hal_gpio_set(BAND_PIN_VBAT_EN, 1); }"),
        ("hal.cpp", "void f(){ hal_gpio_config_input(BAND_PIN_VBAT_EN); }"),
        ("hal.cpp", "void f(){ x = GPIO_PIN_CNF_DRIVE_H0H1 << 8; }"),
        ("s.ino", "void setup()\n{\n    Serial.begin(115200);\n    xiao_power_pins_init();\n}\n"),
        ("t/hal_xiao.cpp", "void f(){ analogReadResolution(12); }"),
        ("t/hal_xiao.cpp", "void f(){ analogSampleTime(3); }"),
        ("t/hal_xiao.cpp", "void f(){ analogSampleTime(40); sd_power_dcdc_mode_set(NRF_POWER_DCDC_ENABLE); }"),
        ("t/hal_xiao.cpp", "void f(){ analogSampleTime(40); NRF_POWER->DCDCEN = POWER_DCDCEN_DCDCEN_Enabled; }"),
        ("hal.cpp", "void f(){ NRF_POWER->DCDCEN0 = 1; }"),
        ("t/hal_xiao.cpp", "void f(){ analogSampleTime(40); }\nextern \"C\" int hal_sleep_off(int n)\n{\n    sd_power_system_off();\n}\n"),
        ("t/hal_xiao.cpp", "extern \"C\" int hal_sleep_off(int n)\n{\n    sd_power_system_off();\n    InternalFS._lockFS();\n    flash_nrf5x_flush();\n}\n"),
    ]
    ok = True
    for rel, src in cases:
        if not check_source(rel, src):
            print("self-test: missed", src)
            ok = False
    good = ("s.ino", "void setup()\n{\n    char a[4];\n    xiao_power_pins_init();\n    Serial.begin(1);\n}\n")
    if check_source(*good):
        print("self-test: false positive", check_source(*good))
        ok = False
    if check_pins("#define BAND_PIN_BUTTON 4\n"):
        pass
    else:
        ok = False
    print("power-pin check self-test", "ok" if ok else "FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(self_test() if "--self-test" in sys.argv else run())
