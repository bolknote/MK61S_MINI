"""Original 600-interrupt Pentagon Wide fixtures. Only the paging table differs."""
import struct
import zlib

FRAMES = 600
ORDER = ("REPEAT", "ALTERN", "ALTERN", "REPEAT")
BANK_AGE_LIMITS = (1, 2, 2, 1)


def paging_table(alternate):
    state = 0xACE1
    table = bytearray()
    for i in range(FRAMES):
        state = ((state << 1) & 0xffff) ^ (0x2d if state & 0x8000 else 0)
        bank = (state >> 8) & 8
        table.append(table[0] ^ ((i & 1) * 8) if alternate and i else bank)
    return table


def pattern(bank, offset):
    local = offset & 8191
    attribute = (6144 <= local < 6912 if bank & 1 else
                 0x1000 <= local < 0x1100 or 0x1300 <= local < 0x13c0)
    if attribute:
        ink = 7 if (bank >= 6) ^ bool((local >> 3) & 1) else 0
        return 0x40 | ((ink ^ 7) << 3) | ink
    return ((offset * 33 + (bank & 1) * 97) ^ (offset >> 3) ^ ((offset >> 5) * 23)) & 255


def ay_write(register, value):
    return bytes.fromhex("01 FD FF 3E") + bytes([register]) + bytes.fromhex("ED 79 06 BF 3E") + bytes([value, 0xED, 0x79])


def snapshot(alternate):
    return _make_snapshot(FRAMES, paging_table(alternate))


def dense_snapshot(frames):
    """Generate bank flips in the guest so the long run needs no paging table."""
    if frames not in (600, 30000):
        raise ValueError("unexpected dense Wide run length")
    return _make_snapshot(frames, None)


def _make_snapshot(frames, table):
    ram = [bytearray(16384) for _ in range(64)]
    for bank in range(4, 8):
        ram[bank][:] = bytes(pattern(bank, i) for i in range(16384))
    # IM2 vector at 93FF, handler EI/RETI at 91A0. Both stay in fixed bank 2.
    code = bytearray.fromhex("F3 31 F0 BF 3E 93 ED 47 ED 5E")
    ram[2][0x13ff:0x1401] = bytes.fromhex("A0 91")
    ram[2][0x11a0:0x11a3] = bytes.fromhex("FB ED 4D")
    for register, value in ((0, 0x74), (1, 2), (7, 0x3e), (8, 9)):
        code += ay_write(register, value)
    code += b"\x11" + struct.pack("<H", frames)
    code += bytes.fromhex("21 E1 AC FB" if table is None else "21 00 A0 FB")
    loop = 0x8000 + len(code)
    # Each interrupt advances the LFSR (HL) or takes its prerecorded table entry.
    code += bytes.fromhex("76 29 30 04 7D EE 2D 6F 7C" if table is None else "76 7E 23 00 00 00 00 00 00")
    code += bytes.fromhex("E6 08 F6 10 01 FD 7F ED 79")
    code += bytes.fromhex("01 FD FF AF ED 79 06 BF 7B E6 3F F6 40 ED 79")
    code += bytes.fromhex("1B 7A B3 C2") + struct.pack("<H", loop)
    # Silence AY, draw a unique final marker on both planes, select bank 7 and halt.
    code += b"\xF3" + ay_write(8, 0) + bytes.fromhex("01 FD 7F 3E 16 ED 79")
    for address in (0xD300, 0xF300):
        code += b"\x21" + struct.pack("<H", address) + b"\x11" + struct.pack("<H", address + 1)
        code += bytes.fromhex("36 12 01 BF 00 ED B0")
    code += bytes.fromhex("01 FD 7F 3E 1E ED 79 76")
    ram[2][:len(code)] = code
    if table is not None:
        ram[2][0x2000:0x2000 + len(table)] = table
    cpu = bytearray(37)
    struct.pack_into("<HH", cpu, 20, 0xbff0, 0x8000)
    blocks = [(b"Z80R", cpu), (b"SPCR", bytes.fromhex("00 10 40 00 00 00 00 00"))]
    blocks.extend((b"RAMP", bytes([1, 0, bank]) + zlib.compress(page)) for bank, page in enumerate(ram))
    return b"ZXST\x01\x05\x0e\x00" + b"".join(struct.pack("<4sI", tag, len(data)) + data for tag, data in blocks)
