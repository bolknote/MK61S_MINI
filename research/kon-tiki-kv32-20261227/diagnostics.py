"""Recheck the pre-routing failures and two four-token hardware probes offline."""
import json
import lzma
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
PREV = HERE.parent/'kon-tiki-quant252-20261227'
sys.path.insert(0, str(PREV))
from fault import logits, softmax, fp, bits, rnd


def rotation(rotations, coefficients, expect_bad=False):
    """Model the low 18 bits of A multiplied by bit 21 of the following B."""
    wrong = []
    assert len(rotations) == 8 and all(len(row) == 128 for row in rotations)
    for pos in range(4):
        before, after = rotations[pos], rotations[pos+4]
        for j in range(128):
            if j & 16:
                continue
            left, right = before[j], before[j+16]
            cos, sin = coefficients[pos][2*(j%16):2*(j%16)+2]
            x, y = fp(left), fp(right)
            c, s = fp(cos), fp(sin)
            assert bits(rnd(y*c) + rnd(x*s)) == after[j+16]
            if bits(rnd(x*c) - rnd(y*s)) == after[j]:
                continue
            a, b = int(left, 16), int(cos, 16)
            assert (b >> 21) & 1 == 0 and (int(sin, 16) >> 21) & 1 == 1
            power = ((a >> 23) & 255) + ((b >> 23) & 255) - 300
            delta = (-1 if (a ^ b) >> 31 else 1) * (a & 0x3ffff) * 2.**(power+21)
            assert bits(rnd(x*c + delta) - rnd(y*s)) == after[j]
            wrong.append((pos, j))
    assert wrong == ([(1, 111), (2, 1), (2, 32)] if expect_bad else [])


def probabilities(sample, kv):
    assert len(sample['q']) == len(sample['p']) == 4
    expected = []
    for lane, q in enumerate(sample['q']):
        heads = []
        assert len(q) == 128
        for h in range(4):
            start = (h//2)*32
            keys = [row[start:start+32] for row in kv[:lane+5]]
            scores = logits(dict(q=q[32*h:32*h+32], keys=keys))
            heads.append(softmax(scores)[2])
        expected.append(heads)
    return expected


def row117(sample, block):
    """Recompute the four group products of gate row 117 at position 10."""
    digits = []
    scales = []
    packed = bytes.fromhex(block['packed'])
    assert len(packed) == 32
    for start in [0, 16]:
        codes = [(0, 1, -1)[(byte // 3**j) % 3]
                 for byte in packed[start:start+13] for j in range(5)]
        digits.extend(codes[:64])
        offsets = int.from_bytes(packed[start+13:start+16], 'little')
        scales.extend(fp('%08x' % ((block['base'] + (offsets >> s & 4095)) << 13))
                      for s in (0, 12))

    def predict(values, inject=False):
        sums = []
        total = 0.
        for group, scale in enumerate(scales):
            start = 32*group
            part = [fp(x) for x in values[start:start+32]]
            step = max(map(abs, part)) / 2
            prod = sum((1 if x >= step/2 else -1 if x <= -step/2 else 0)*w
                       for x, w in zip(part, digits[start:start+32], strict=True))
            sums.append(prod)
            operand = rnd(scale*prod)
            if inject and group == 3:
                # A changes from 2 to 5 in the next lane. Toggle A[21]
                # in the high-by-high partial product alone.
                assert prod == 2 and bits(scale) == '3d8ae000'
                operand = rnd(operand + .25*2*fp('%08x' % (int(bits(scale),16) & ~0x3ffff)))
            total = rnd(total + rnd(step*operand))
        return sums, bits(total)

    four, singles = (row['values'] for row in sample)
    assert len(four) == len(singles) == 4
    assert [v[0] for v in four] == [v[0] for v in singles]
    for v, result in singles:
        assert predict(v)[1] == result[0]
    assert predict(singles[1][0]) == ([-1, 0, -2, 2], 'bce09310')
    assert predict(singles[2][0])[0][-1] == 5
    assert predict(singles[1][0], True)[1] == four[1][1][0] == '3c3bd100'
    assert all(four[n] == singles[n] for n in (0, 2, 3))


def read_xz(path):
    return json.loads(lzma.decompress(path.read_bytes()))


def audit(live=None):
    data = read_xz(HERE/'diagnostics.json.xz')
    fixed = data['fixed']
    assert data['bitstream'] == json.loads((HERE/'results.json').read_bytes())['image']['fpga']
    assert sum(a != b for a, b in zip(data['raw_normalized'], data['normalized'], strict=True)) == 52
    projection = read_xz(HERE/'traces.json.xz')['runs'][0]['stages']['model']['data']
    assert data['normalized'] == projection['normalized']
    assert data['raw_rotations'][:4] == fixed['rotations'][:4]
    rotation(data['raw_rotations'], data['coefficients'], True)
    rotation(fixed['rotations'], data['coefficients'])
    assert data['raw_softmax']['q'] == fixed['probabilities']['q']
    expected = probabilities(fixed['probabilities'], data['kv'])
    assert fixed['probabilities']['p'] == expected
    assert sum(len(h) for v in expected for h in v) == 104
    assert data['raw_softmax']['p'] != expected
    row117(data['raw_gate'], data['row'])
    assert data['raw_gate'][1] == fixed['gate'][0] == fixed['gate'][1]
    assert data['branch_gate'] == fixed['gate']
    reference = read_xz(PREV/'fault.json.xz')
    for key in ('batches', 'heads', 'sweep', 'denominator', 'previous'):
        assert data[key] == reference[key]['fixed'], key
    if live:
        assert json.loads(live.read_bytes()) == fixed
    print('PASS 512 rotation values, 104 probabilities, four FFN rows and second-batch regression')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    audit(Path(sys.argv[1]) if len(sys.argv) > 1 else None)
