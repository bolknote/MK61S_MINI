"""Compare both full pin-level simulations to the same hardware and CPU fixtures."""
import hashlib
import json
import lzma
from pathlib import Path
import re
import struct
import zlib

from shape import VARIANT, ROOT
from write32 import HERE

CONTROL = 'kv-flow-block-qgate23'
FULL = ROOT / 'complete-dram-9-252'
REFERENCE = HERE.parent / 'kon-tiki-quant252-20261227'
SCHEDULE = [4, *range(32, 513, 32), 12]


def words(path):
    return [int(value, 16) for value in path.read_bytes().split()]


def decoded_words(path):
    seq = words(path)
    return struct.pack(f'<{len(seq)}I', *seq)


def case(folder, trace, name):
    ref = trace['runs'][0]['cases'][name]
    decode = ref['decode']
    prompt = trace['prompts'][name]
    assert len(prompt) == len(ref['prefill_hashes']) == 512 and len(decode) == 12
    inputs = list(zip(prompt, ref['prefill_hashes'], strict=True))
    inputs.extend((x, checksum) for _, x, _, checksum in decode)
    assert words(folder/'fixture.hex') == [(x << 32) | int(checksum, 16) for x, checksum in inputs]
    assert words(folder/'out.hex') == [x[2] for x in decode]
    image = decoded_words(folder/'model.words')
    assert hashlib.sha256(image).hexdigest() == trace['runs'][0]['image']
    assert zlib.crc32(image) == 0x613ee11e
    kv = decoded_words(folder/'kv.hex')
    stride = 524 * 128 * 4
    assert len(kv) == 10 * stride
    for length, key in [(512, 'kv_prefill'), (524, 'kv_decode')]:
        assert [f'{zlib.crc32(kv[n:n+length*512]):08x}' for n in range(0, len(kv), stride)] == ref[key]
    log = (folder/'check.log').read_text()
    assert log.count('PASS prefix, decode and KV') == 1 and '%Error' not in log
    steps = re.findall(r'^decode (\d+) token=(\d+) hash=([0-9a-f]{8})$', log, re.M)
    assert [(int(i), int(x), h) for i, x, h in steps] == [
        (idx, x, h) for idx, (_, _, x, h) in enumerate(decode)]
    def counters(prefix):
        return [dict((k, int(v)) for k, v in re.findall(r'(\w+)=(\d+)', line))
                for line in log.splitlines() if line.startswith(prefix)]
    timing = counters('positions=')
    bus = counters('bus reads=')
    assert [row['positions'] for row in timing] == SCHEDULE
    assert [row['writes'] for row in bus] == [n*128*10 for n in SCHEDULE[:-1]+[524]]
    assert max(row['max_gap'] for row in bus) <= 800
    return dict(prefill=timing[-2], decode=timing[-1], bus=bus[-2])


def compare():
    trace = json.loads(lzma.decompress((REFERENCE/'traces.json.xz').read_bytes()))
    result = {}
    for variant in (CONTROL, VARIANT):
        result[variant] = {name: case(FULL/variant/f'case{i}', trace, name)
                           for i, name in enumerate(('square_sin', 'square_sum'))}
    for name in result[CONTROL]:
        for phase in ('prefill','decode'):
            a, b = [result[v][name][phase] for v in (CONTROL, VARIANT)]
            for field in ('positions', 'softmax', 'trit_groups'):
                assert a[field] == b[field]
            assert b['memory_wait'] < a['memory_wait'] and b['cycles'] < a['cycles']
    return result


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    print(json.dumps(compare(), indent=2))
