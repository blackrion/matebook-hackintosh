"""Reproduce the EDO142 override on stdout. See docs/wave3-audit.md."""
import plistlib
import struct
import sys

# Policy from the measured 25G342 override. These are backing pixels.
BACKINGS = ((2560, 1706), (2880, 1920), (3072, 2048), (3360, 2240), (3456, 2304))
# Preserve private variant words and ordering without inferring their semantics.
VARIANTS = ((), (1, 0x00200000), (1,), (9, 0x00A00000))


def generate():
    return plistlib.dumps({
        "DisplayVendorID": 0x148F,
        "DisplayProductID": 0x142,
        "DisplayProductName": "Built-In Retina OLED Display",
        "IntelXeHiDPI": True,
        "target-default-ppmm": 10.0699301,  # scaling policy, not physical density
        "scale-resolutions": [
            struct.pack(">" + "I" * (2 + len(words)), width, height, *words)
            for words in VARIANTS for width, height in BACKINGS
        ],
    })


if __name__ == "__main__":
    sys.stdout.buffer.write(generate())
