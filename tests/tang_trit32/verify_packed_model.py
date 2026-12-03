"""Verify that packing a trained W3/A3 MKA changes only the FFN representation."""
import argparse
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "ports/tangnano20k"))
import export


def verify(source):
    dsp, _ = export.pack(source)
    packed, _ = export.pack(source, packed_trit_ffn=True)
    old_header = struct.unpack_from("<8I", dsp)
    new_header = struct.unpack_from("<8I", packed)
    assert old_header[0] == export.W3A3_IMAGE_MAGIC
    assert new_header[0] == export.PACKED_W3A3_IMAGE_MAGIC
    assert old_header[1:4] == new_header[1:4] and old_header[5:] == new_header[5:]
    old_schedule, new_schedule = 4 * old_header[4], 4 * new_header[4]
    old_ops = list(struct.iter_unpack("<4I", dsp[old_schedule:]))
    new_ops = list(struct.iter_unpack("<4I", packed[new_schedule:]))
    assert len(old_ops) == len(new_ops) == old_header[5]

    matrices = []
    for (op, _, addr, shape), new in zip(old_ops, new_ops):
        if op == export.W3A3_MATRIX:
            groups = (shape >> 16) * (shape & 0xffff) // 32
            matrices.append((4 * addr, 4 * new[2], groups))
    assert len(matrices) == 3 * export.read_model(source)[0][4]
    old_end = new_end = 32
    for old_at, new_at, groups in sorted(matrices):
        assert old_at >= old_end and new_at >= new_end
        assert dsp[old_end:old_at] == packed[new_end:new_at]
        for g in range(groups):
            old = old_at + 20 * g
            new = new_at + 12 * g
            group = int.from_bytes(packed[new:new+8], "little")
            for i in range(32):
                nibble = (dsp[old+i//2] >> (4*(i%2))) & 15
                code = (group >> (2*i)) & 3
                assert code != 2 and (code if code < 2 else -1) == nibble - 8
            assert dsp[old+16:old+20] == packed[new+8:new+12]
        old_end = old_at + 20 * groups
        new_end = new_at + 12 * groups
    assert dsp[old_end:old_schedule] == packed[new_end:new_schedule]

    for (op, operands, address, shape), new in zip(old_ops, new_ops):
        delta = 0
        if address < old_header[4]:
            delta = sum(2 * count for start, _, count in matrices if start < 4 * address)
        assert new == (op, operands, address - delta, shape)
    groups = sum(m[2] for m in matrices)
    assert len(dsp) - len(packed) == 8 * groups
    return len(matrices), groups


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mka", type=Path)
    matrices, groups = verify(parser.parse_args().mka.read_bytes())
    print(f"PASS {matrices} FFN matrices, {groups} packed groups, all scales and schedule addresses")
