"""Build the shared 16x16 bitmap from GNU Unifont 17.0.03 (see fonts/Unifont-OFL.txt).

python design_ref/gen_cjk_fallback.py path/to/unifont-17.0.03.hex.gz
"""
import gzip
import hashlib
from pathlib import Path
import sys

SHA256 = "a331625847ecbb88e1d0e54dcb4871f53ff85c1046b6706b758f3bf6cc4ac7cf"
OUT = Path(__file__).resolve().parents[1] / "firmware/main/ui/fonts/cjk_bitmap.bin"
RANGES = [(0x3000, 0x9FFF), (0xF900, 0xFAFF), (0xFF01, 0xFF60)]


def build(source):
    data = source.read_bytes()
    if hashlib.sha256(data).hexdigest() != SHA256:
        raise ValueError("Expected original unifont-17.0.03.hex.gz")
    glyphs = {}
    for line in gzip.decompress(data).decode("ascii").splitlines():
        code, bits = line.split(":")
        glyphs[int(code, 16)] = bytes.fromhex(bits)
    result = bytearray()
    for first, last in RANGES:
        for cp in range(first, last + 1):
            bitmap = glyphs[cp]
            if len(bitmap) == 16:
                bitmap = b"".join((row << 4).to_bytes(2, "big") for row in bitmap)
            if len(bitmap) != 32 or (0x3400 <= cp <= 0x9FFF and not any(bitmap)):
                raise ValueError(f"Invalid glyph U+{cp:04X}")
            result.extend(bitmap)
    OUT.write_bytes(result)
    print(f"{len(result) // 32} glyphs, {len(result)} bytes -> {OUT}")


if __name__ == "__main__":
    build(Path(sys.argv[1]))
