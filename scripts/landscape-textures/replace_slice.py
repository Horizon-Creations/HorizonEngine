#!/usr/bin/env python3
"""Thema 329: copy ONE slice (all its mips) from one texture-array .hasset into another.

    python3 -I replace_slice.py SRC.hasset SRC_SLICE DST.hasset DST_SLICE OUT.hasset

Used to put the river-bed pebbles into the WetGround slice of every group's arrays without
rebuilding them: `landscape_tex_gen <dir> --pack <staging>` with only WetGround_*.png staged
writes arrays whose slice 4 is the pebbles (packed, mipped and encoded by the tool itself);
this script copies that slice over slice 4 * V of a group's existing array (the WetGround
slice, HE::autoLandscapeSliceOf). Every other byte of DST stays as it is, which the script
checks before it writes OUT, so the other layers stay bit-identical to what the server has.

Both files must have the same size, mip count, format, channel count and colour space (an
sRGB albedo slice in a linear array would come out too dark or too bright).
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from hasset_tex import read_hasset  # noqa: E402  (same folder, the reader the other tools use)


def pixl_offset(raw):
    """Byte offset of the PIXL chunk's data in the whole file (layout as in hasset_tex.read_hasset)."""
    _, _, nchunks = struct.unpack_from("<HHI", raw, 4)
    off = 32
    for _ in range(nchunks):
        cid, size = struct.unpack_from("<4sQ", raw, off)
        off += 12
        if cid == b"PIXL":
            return off
        off += size
    sys.exit("replace_slice: no PIXL chunk")


def slice_span(t, layer):
    """(offset, size) of one slice with its whole mip chain inside the PIXL data, RGBA8."""
    per_layer = 0
    w, h = t["width"], t["height"]
    for _ in range(t["mips"]):
        per_layer += w * h * 4
        w, h = max(w // 2, 1), max(h // 2, 1)
    return layer * per_layer, per_layer


def main():
    if len(sys.argv) != 6:
        sys.exit(__doc__)
    src_path, src_slice, dst_path, dst_slice, out_path = sys.argv[1], int(sys.argv[2]), sys.argv[3], int(sys.argv[4]), sys.argv[5]
    src, dst = read_hasset(src_path), read_hasset(dst_path)
    for key in ("width", "height", "mips", "format", "channels", "srgb"):
        if src[key] != dst[key]:
            sys.exit(f"replace_slice: {key} differs ({src[key]} vs {dst[key]})")
    if src["format"] != 0 or src["channels"] != 4:
        sys.exit("replace_slice: only RGBA8 arrays")
    if not (0 <= src_slice < src["layers"] and 0 <= dst_slice < dst["layers"]):
        sys.exit("replace_slice: slice out of range")

    s_off, n = slice_span(src, src_slice)
    d_off, _ = slice_span(dst, dst_slice)
    raw = bytearray(Path(dst_path).read_bytes())
    base = pixl_offset(raw)
    before = bytes(raw)
    raw[base + d_off: base + d_off + n] = src["pixels"][s_off: s_off + n]

    # Self-check: the slice is the source's, and nothing outside it moved.
    assert len(raw) == len(before)
    assert raw[base + d_off: base + d_off + n] == src["pixels"][s_off: s_off + n]
    assert raw[: base + d_off] == before[: base + d_off]
    assert raw[base + d_off + n:] == before[base + d_off + n:]

    Path(out_path).parent.mkdir(parents=True, exist_ok=True)
    Path(out_path).write_bytes(raw)
    print(f"{Path(out_path).name}: slice {dst_slice} <- {Path(src_path).name} slice {src_slice} ({n} B, {dst['mips']} mips)")


if __name__ == "__main__":
    main()
