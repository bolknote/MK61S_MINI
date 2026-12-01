"""Simulate the exact PIO instructions used to timestamp the first falling CS."""
from pathlib import Path
import re


def check():
    source = (Path(__file__).parent / "first_cs.h").read_text()
    raw = re.search(r"const uint16_t code\[\] = \{([^}]+)\}", source).group(1)
    words = [int(x, 16) for x in raw.split(",")]
    for initial_low in (0,1,6,37,100):
        for high_length in range(3,50):
            fall = initial_low + high_length
            pc, x = 7, 0xffffffff
            for tick in range(fall+20):
                ins = words[pc-7]
                pc += 1
                if ins == 0xa0c1:
                    estimated = ((~x)&0xffffffff) * 2
                    assert abs(estimated - fall) <= 3, (fall, estimated)
                    assert words[pc-7:pc-5] == [0x8000, 0x000f]
                    break
                assert ins >> 13 == 0
                kind, dest = (ins >> 5) & 7, ins & 31
                pin = initial_low <= tick < fall
                if kind == 2:
                    take = x != 0
                    x = (x - 1) & 0xffffffff
                elif kind == 6:
                    take = pin
                else:
                    assert kind == 0
                    take = True
                if take:
                    pc = dest
            else:
                raise ValueError(f"first CS edge was missed: {initial_low}, {high_length}")


if __name__ == "__main__":
    check()
    print("235 CS alignments passed")
