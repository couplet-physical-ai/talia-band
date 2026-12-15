# TALIA Band

An experimental, one-button BLE wrist recorder: portable firmware for the Seeed XIAO nRF52840 Sense, a small parametric enclosure, and a protocol emulator. The device starts recording only after explicit host consent and a visible REC indicator.

![Status: experimental](https://img.shields.io/badge/status-experimental-orange) ![License: Apache--2.0](https://img.shields.io/badge/license-Apache--2.0-blue)

Created at [Exowatt](https://exowatt.com). This project is governed independently and remains vendor-neutral under the neutral physical-AI organization.

## Status and safety

Experimental prototype. Firmware has been compiled and tested in host simulation, but has **not** been flashed to or validated on physical hardware. Power, battery thresholds, radio behavior, and enclosure fit still need bench verification. Do not connect a battery or record people based on simulation results alone.

Capture requires a deliberate start action and consent from the host; the REC indicator is interlocked with microphone capture. There is no always-on capture or automatic resume. Before recording people, establish a consent policy and follow applicable law.

## What is included

- `firmware/band/core/`: portable C11 device state machine, protocol, audio and power logic.
- `firmware/band/host/`: simulated hardware layer and host tests.
- `firmware/band/xiao/`: Seeed XIAO nRF52840 Sense target and build scripts.
- `hardware/cad/`: parametric v4 enclosure source and fit checks.
- `protocol/`: contract fixtures, including a deterministic synthetic Opus test signal.
- `tools/band-emulator/`: loopback TCP emulator, synthetic audio source and pytest suite.
- `firmware/vendor/opus/`: a fixed-point libopus subset; its BSD-3-Clause license and provenance are retained alongside the source.

No recordings, speech transcripts, machine-learning weights, vendor SDKs, or fetched vendor CAD models are included. Toolchains and vendor parts must be obtained from their respective providers and are subject to their terms.

## Build and test

Prerequisites: GCC with AddressSanitizer (ASan) and UndefinedBehaviorSanitizer (UBSan) support, `python3`, and the `timeout` command for firmware host tests. The CAD quickstart also needs `uv`.

Run the firmware host tests:

```sh
firmware/band/host/run_tests.sh
```

Run the emulator tests and check the canonical fixtures:

```sh
uv run --no-project --python 3.12 --with pytest pytest tools/band-emulator/tests -q
python3 tools/band-emulator/gen_fixtures.py --check
```

Set up the public Arduino toolchain for the XIAO and compile (this does not flash the device):

```sh
firmware/band/xiao/setup_toolchain.sh
firmware/band/xiao/build.sh
```

Generate the parametric enclosure using Python 3.12, `uv`, build123d, and PyYAML:

```sh
uv run --python 3.12 --with build123d --with pyyaml hardware/cad/talia_band_v4.py
```

The output CAD files are generated locally and are not committed by these commands.

## License

Original project code and design sources are licensed under [Apache-2.0](LICENSE). The vendored libopus source retains its separate license in `firmware/vendor/opus/COPYING`. See [NOTICE](NOTICE) for attribution.

## Contributing

See [CONTRIBUTING](https://github.com/couplet-physical-ai/.github/blob/main/CONTRIBUTING.md). Contributions require DCO sign-off (`git commit -s`); no CLA is required.

## Security

Please report vulnerabilities privately using [GitHub private vulnerability reporting](https://github.com/couplet-physical-ai/talia-band/security/advisories/new), or contact software@exowatt.com. See the [security policy](https://github.com/couplet-physical-ai/.github/blob/main/SECURITY.md); do not open a public issue.
