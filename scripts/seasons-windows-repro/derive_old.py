"""Old-layout (4*V+1 slices) array from a season-block array (blocks*V+1): keep the four summer blocks and WetGround.
    py derive_old.py IN.hasset OUT.hasset BLOCKS     (BLOCKS = 7 for Mountains/Grassland)
"""
import struct, sys
from pathlib import Path

raw = Path(sys.argv[1]).read_bytes()
blocks = int(sys.argv[3])
assert raw[:4] == b"HAST"
version, atype, nchunks = struct.unpack_from("<HHI", raw, 4)
head = bytearray(raw[:32])
off, chunks = 32, []
for _ in range(nchunks):
    cid, size = struct.unpack_from("<4sQ", raw, off)
    chunks.append((cid, bytearray(raw[off + 12: off + 12 + size])))
    off += 12 + size
assert off == len(raw), "trailing bytes after the last chunk"
tx = dict(chunks)[b"TXMI"]
if len(tx) >= 24:
    w, h, ch = struct.unpack_from("<QQQ", tx, 0); o = 24
else:
    w, h, ch = struct.unpack_from("<III", tx, 0); o = 12
mips = struct.unpack_from("<I", tx, o)[0]
layers = struct.unpack_from("<I", tx, o + 6)[0]
assert (layers - 1) % blocks == 0, layers
V = (layers - 1) // blocks
per = sum(max(w >> m, 1) * max(h >> m, 1) * 4 for m in range(mips))
for cid, data in chunks:
    if cid == b"PIXL":
        assert len(data) == per * layers, (len(data), per, layers)
        data[:] = bytes(data[: 4 * V * per]) + bytes(data[(layers - 1) * per:])
struct.pack_into("<I", tx, o + 6, 4 * V + 1)
out = bytearray(head)
for cid, data in chunks:
    out += struct.pack("<4sQ", cid, len(data)) + data
# the 12 bytes after the id+size of a chunk header are "<4sQ" = 12 B, as read above
Path(sys.argv[2]).write_bytes(out)
print(f"{Path(sys.argv[1]).name}: {w}x{h} mips {mips} V {V}: {layers} -> {4 * V + 1} slices, {len(out)} B")
