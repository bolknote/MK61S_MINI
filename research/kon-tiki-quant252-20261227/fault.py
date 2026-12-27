"""Offline replay of the failing eighth token and the one-branch experiment."""
import argparse
import json
import lzma
import math
from pathlib import Path
import struct
import zlib

HERE = Path(__file__).resolve().parent


def fp(word):
    return struct.unpack('>f', bytes.fromhex(word))[0]


def bits(x):
    return struct.pack('>f', x).hex()


def rnd(x):
    return fp(bits(x))


def logits(head):
    score = []
    for key in head['keys']:
        acc = 0.
        for q, k in zip(head['q'], key, strict=True):
            acc = rnd(acc + rnd(fp(q) * fp(k)))
        score.append(rnd(acc * rnd(32**-0.5)))
    return score


def softmax(score):
    exps = [rnd(math.exp(rnd(x-max(score)))) for x in score]
    den = 0.
    for e in exps:
        den = rnd(den + e)
    return exps, den, [bits(e/den) for e in exps]


def dot(values, probs):
    acc = [0.]*32
    for row, p in zip(values, probs, strict=True):
        assert len(row) == len(acc)
        for i, v in enumerate(row):
            acc[i] = rnd(acc[i] + rnd(fp(v)*fp(p)))
    return [bits(x) for x in acc]


def replay(head, mode, samples):
    # The first eight coordinates of V form an identity matrix in splice0.
    # This reveals P[3] on the same invocation as all five affected outputs.
    score = logits(head)
    exps, den, p = softmax(score)
    assert (bits(exps[3]), bits(den), p[3]) == ('3dccdb46', '3ff60ce3', '3d5523f3')
    assert p == head['p']
    bad = p.copy()
    bad[3] = bits(fp('3dccdb47')/den)
    assert bad[3] == '3d5523f4'
    expected = dot(head['values'], p)
    wrong = dot(head['values'], bad)
    assert [i for i in range(32) if expected[i] != wrong[i]] == [9, 18, 21, 24, 30]
    assert len(samples['splice0']) == len(samples['actual']) == 12
    errors = 0
    for row in samples['splice0']:
        if row[:8] == bad:
            assert row[8:] == wrong[8:]
            errors += 1
        else:
            assert row[:8] == p and row[8:] == expected[8:]
    assert errors == (9 if mode == 'raw' else 0)
    assert all(v in (expected, wrong) for v in samples['actual'])
    if mode == 'fixed':
        assert samples['actual'] == [expected]*12 and head['out'] == expected
    return expected, wrong


def sensitivity(head, denoms, bins):
    # Every fixture uses the same query. Only key 7 (denominator) or
    # key 2 (previous reduction) changes. Key 3 is measured through V.
    score = logits(head)
    q0 = fp(head['q'][0])
    assert bits(q0) == '3fe07541' and max(score) == 9.89269733428955
    assert set(denoms) == {'real', *('copy%d'%i for i in range(7)), *('step%d'%i for i in range(1,17))}
    assert set(bins) == {'bin%d'%i for i in range(80,128)}
    errors = []
    for group, repetitions in [(denoms, 10), (bins, 4)]:
        bad = 0
        for name, actual in group.items():
            current = score.copy()
            if name.startswith('copy'):
                current[7] = score[int(name[4:])]
            elif name.startswith('step'):
                keys = [row.copy() for row in head['keys']]
                keys[7][31] = '%08x'%(int(keys[7][31],16) + int(name[4:])*65536)
                current = logits(dict(head, keys=keys))
            elif name.startswith('bin'):
                n = int(name[3:])
                value = rnd((max(score)-n*math.log(2)/64)*math.sqrt(32)/q0)
                current[2] = rnd(rnd(value*q0)*rnd(32**-0.5))
            exps, den, p = softmax(current)
            assert bits(exps[3]) == '3dccdb46'
            other = bits(fp('3dccdb47')/den)
            assert p[3] != other and len(actual) == repetitions
            assert set(actual) <= {p[3],other}
            bad += actual.count(other)
        errors.append(bad)
    return errors


def audit(data, report, traces):
    assert data['images']['fixed'] == report['image']['fpga']
    assert data['images']['raw'] == 'a2da75ea4a52a457ee1133bc8f745f70b9b63ef66e3fa3fa0b30271f5d786058'
    assert data['images']['branch'] == '84ac0a3794ced9453dbe90d7d0ad8b96471e8c1afee2f9da19ad19707c3fd5cd'
    assert len(data['reference']) == 3
    ref = data['reference'][0]
    assert len(ref['checks']) == 38
    assert all(row['checks'] == ref['checks'] for row in data['reference'])
    for k, vectors in ref['vectors'].items():
        for i, words in enumerate(vectors):
            buf = struct.pack('<128I', *(int(v,16) for v in words))
            assert '%08x'%zlib.crc32(buf) == ref['checks'][k][i]
    actual = data['branch_run']
    assert actual['fpga'] == data['images']['branch']
    assert actual['crc_after'] == '613ee11e'
    assert actual['serial'] == '2025030317'
    assert actual['cases'].keys() == traces['runs'][0]['cases'].keys()
    for name, case in actual['cases'].items():
        assert case == dict(traces['runs'][0]['cases'][name], counters=case['counters'])
    heads = data['heads']
    for k in ('q','keys','values','p'):
        assert heads['raw'][k] == heads['fixed'][k]
    for mode in ('raw','branch','fixed'):
        batches = data['batches'][mode]
        assert len(batches) == 3
        counts = sensitivity(heads['fixed'], data['denominator'][mode], data['previous'][mode])
        assert counts == ([210,106] if mode == 'raw' else [0,0])
        if mode != 'branch':
            expected, wrong = replay(heads[mode], mode, data['sweep'][mode])
            assert expected == ref['vectors']['3.10'][3][:32]
        for batch in batches:
            assert batch['checks'].keys() == ref['checks'].keys()
            if mode == 'raw':
                assert batch['diff'][0] == ['3.10',7]
                assert batch['checks']['3.7'] == ref['checks']['3.7']
                assert batch['capture'] == ['3.10',7,wrong+ref['vectors']['3.10'][3][32:]]
            else:
                assert not batch['diff'] and batch['checks'] == ref['checks']
    print('PASS second batch: 38 x 4 CRCs x 3 runs, P[3] and all five coordinates, 432 fixtures per image')


def verify(report, live=None):
    data = json.loads(lzma.decompress((HERE/'fault.json.xz').read_bytes()))
    traces = json.loads(lzma.decompress((HERE/'traces.json.xz').read_bytes()))
    audit(data, report, traces)
    if live is not None:
        for field, name in [('batches','batch'), ('heads','head'), ('sweep','mix'),
                            ('denominator','den'), ('previous','bin')]:
            captured = json.loads((live/(name+'.json')).read_bytes())
            if captured != data[field]['fixed']:
                raise ValueError(f'Live {field} differ from the qualified image')
        print('PASS new batch CRCs, attention coordinates and all 432 live samples')


if __name__ == '__main__':
    if not __debug__:
        raise RuntimeError('Assertions are required')
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--live', type=Path, help='directory with the five new captures')
    verify(json.loads((HERE/'results.json').read_bytes()), parser.parse_args().live)
