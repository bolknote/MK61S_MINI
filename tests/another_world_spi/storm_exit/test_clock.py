"""Check the exact RP2040 PIO instructions used to timestamp the last CS edge."""
from pathlib import Path
import re


def check():
    source = (Path(__file__).parent / "cs_stamp.h").read_text()
    program = source.split("code[] = {", 1)[1].split("};", 1)[0]
    code = [int(n, 16) for n in re.findall(r"^\s*(0x[0-9a-f]{4})", program, re.M)]
    assert len(code) == 7
    pc, x, y = 0, 0xffffffff, 0
    cycle = 0
    for low, high in ((7, 9), (50, 37), (1800, 2001), (10, 12500)):
        rise = cycle + low
        for pin in [False] * low + [True] * high:
            word = code[pc]
            if word == 0xa041:  # MOV Y, X
                y = x
                pc += 1
            else:
                opcode = word >> 5
                dest = word & 31
                assert opcode in (2, 6)
                take = bool(x) if opcode == 2 else pin
                if opcode == 2:
                    x = (x - 1) & 0xffffffff
                pc = dest if take else pc + 1
            cycle += 1
            if pin and cycle - rise >= 4:
                assert abs((y - x) * 2 - (cycle - rise)) <= 4


if __name__ == "__main__":
    check()
