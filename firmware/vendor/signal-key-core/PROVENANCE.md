# Provenance: TALIA Key capture-gate firmware

These files were copied unmodified from the first-party TALIA Key firmware, which is not published. The paths named in `hal.h` (lines 5–7) and `check_gate.py` (lines 4 and 9)—`firmware/esp32s3`, `firmware/twin`, and `firmware/core`—refer to that unpublished TALIA Key firmware tree, not to paths in this export.

The capture gate orders recording start so that the REC indicator is confirmed before microphone capture, and confirms microphone shutdown before clearing the indicator. The surrounding Band adapter and host tests exercise these invariants.
