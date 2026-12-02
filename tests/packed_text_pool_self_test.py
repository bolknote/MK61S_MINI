"""Verify that the offline packer shares bits and preserves each entry point."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'dev/tools'))
from pack_resident_text import pack_messages


def check(messages, expected_bytes):
    data, offsets = pack_messages(messages)
    bits = ''.join(format(byte, '08b') for byte in data)
    assert len(data) == expected_bytes
    for message, offset in zip(messages, offsets, strict=True):
        assert bits[offset:offset + len(message)] == message
    assert pack_messages(messages[::-1]) == (data, offsets[::-1])


# The two long sequences share three bits, and both copies of the short one
# fit within them. Together they occupy exactly one byte.
check(['01101', '101001', '110', '110'], 1)
check(['00000000', '11111111'], 2)
check(['1'], 1)
