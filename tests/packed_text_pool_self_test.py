"""Verify that the offline packer shares bits and preserves each entry point."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'dev/tools'))
from pack_resident_text import generate, pack_messages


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


def check_alphabet(literals, first_pair):
    # Exercise the actual decoder with a synthetic catalog. Include a high
    # byte that can disappear from the top-level alphabet inside a pair.
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        code = work / 'code'
        code.mkdir()
        (code / 'messages.cpp').write_text(literals)
        tables, _, _ = generate(work)
        for path, data in tables.items():
            path.write_text(data)
        for name in ('packed_text.hpp', 'packed_text.cpp', 'mk61_io.cpp',
                     'mk61_io.hpp', 'mk8_codec.hpp'):
            shutil.copyfile(root / 'code' / name, code / name)
        test = work / 'tests'
        test.mkdir()
        source = test / 'packed_text_self_test.cpp'
        source.write_text((root / 'tests' / source.name).read_text() +
                          f'\nstatic_assert(packed_text::FIRST_PAIR == {first_pair});\n')
        subprocess.run(['clang++', '-std=c++17', '-DMK61_TEST_PACKED_TEXT=1',
                        '-I', root / 'code', source, code / 'packed_text.cpp',
                        code / 'mk61_io.cpp', '-o', work / 'test'], check=True)
        subprocess.run([work / 'test'], check=True)


check_alphabet('PT("abcabcabcabcabcabcabcabc")', 128)
check_alphabet('PT("éééééééééééé") MP8("ЯЯЯЯЯЯЯЯ")', 256)
