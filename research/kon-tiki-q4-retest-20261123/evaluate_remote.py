"""Evaluate first programs with frozen firmware, checks and checkpoint selection."""
from collections import Counter, defaultdict
import hashlib, multiprocessing as mp, os, sqlite3, sys, time
from model_pack import make
from paths import *
from runtime import audit, bank_arrays, library, predict

PARENT_TAG = 'parent-B'
PANELS = {}
MODELS = {}
ENGINE = None
CURRENT = None
DB = None
FINGERPRINT = None
WORKERS = max(1, min(int(os.environ.get('KONTIKI_EVAL_WORKERS', '32')), len(os.sched_getaffinity(0))))

def tag(seed, arm, step):
    return f's{seed}-{arm}-{step:06d}'

def stamp(phase, **details):
    save(ROOT/'eval-status.json', dict(phase=phase, updated=time.time(), **details))

def verify_inputs():
    global FINGERPRINT
    spec = read(ROOT/'protocol.json')
    seal = read(ROOT/'seal.json')
    assert seal['protocol'] == sha(ROOT/'protocol.json')
    assert seal['holdouts'] == sha(ROOT/'held-paths.json')
    assert read(ROOT/'native-policy.json')['bridge_sha'] == sha(ROOT/'native_bridge.cpp')
    native = sha(ROOT/'native.so')
    for name in (PARENT_TAG, 'choice'):
        control = read(ROOT/(name+'-int8-parity.json'))
        assert control['passed'] == 48 and control['native'] == native
        assert control['model'] == sha(make(name))
    FINGERPRINT = digest(enc([sha(ROOT/'seal.json'), native, sha(ROOT/'native-policy.json'),
                              sha(ROOT/'runtime.py'), sha(Path(__file__)), sha(ROOT/'model_pack.py')]))
    used_ids, used_words = set(), set()
    for split, parts in seal['panels'].items():
        folder = ROOT/'panels'/split
        assert sha(folder/'tasks.jsonl.gz') == parts['tasks']
        assert sha(folder/'banks.jsonl.gz') == parts['banks']
        rows = {}
        for q, b in zip(jsonlines(folder/'tasks.jsonl.gz'), jsonlines(folder/'banks.jsonl.gz'), strict=True):
            idx = q['id']
            assert idx == b['id'] and idx not in used_ids
            sig = signature(q['task'])
            assert sig not in used_words
            assert q['bank_hash'] == digest(enc([b['inputs'], b['outputs']]))
            bank = bank_arrays(b['inputs'], b['outputs'])
            assert bank[0] == spec['inference']['checks'] == 64
            rows[idx] = (q, bank)
            used_ids.add(idx)
            used_words.add(sig)
        assert Counter(x[0]['cohort'] for x in rows.values()) == dict(zip(GROUPS, spec['quotas'][split]))
        PANELS[split] = rows
    assert len(used_ids) == len(used_words) == seal['total_words']
    return spec

def init_worker():
    global ENGINE, DB
    ENGINE = library()
    DB = sqlite3.connect(ROOT/'rom-cache.sqlite3', isolation_level=None, timeout=80)
    DB.execute('PRAGMA busy_timeout=80000')

def measure(q, bank, code):
    key = (FINGERPRINT, q['bank_hash'], q['angle'], code)
    cached = DB.execute('SELECT body FROM checks WHERE impl=? AND bank=? AND angle=? AND code=?', key).fetchone()
    if cached:
        return json.loads(cached[0])
    result = audit(ENGINE, q['angle'], code, bank)
    DB.execute('INSERT OR IGNORE INTO checks VALUES (?,?,?,?,?)', (*key, json.dumps(result)))
    return result

def gold(item):
    split, idx = item
    q, bank = PANELS[split][idx]
    result = measure(q, bank, q['reference_code'])
    if result['passed'] != 64:
        raise ValueError((split, idx, q['reference_code'], result))
    return split, idx

def infer_chunk(job):
    global ENGINE, CURRENT
    split, model, model_sha, chunk, ids = job
    chunks_dir = ROOT/'parts'/split/model
    file = chunks_dir/(f'{chunk:04d}.gz')
    header = dict(impl=FINGERPRINT, model=model_sha, ids=digest(enc(ids)))
    if file.exists():
        rows = list(jsonlines(file))
        if rows and rows[0] == header and [r['id'] for r in rows[1:]] == ids:
            return rows[1:]
    if CURRENT != model:
        ENGINE = library(ROOT/'models'/(model+'.mka'))
        CURRENT = model
    out = []
    for idx in ids:
        q, bank = PANELS[split][idx]
        # The firmware receives only the two user-visible inputs.
        sample = predict(ENGINE, {'task':q['task'], 'angle':q['angle']})
        if sample['prompt'] == 0 or (sample['prefill'] + sample['reused'] == 0 and not sample['output']):
            raise RuntimeError(('native inference did not start', idx, sample))
        score = measure(q, bank, sample['code'])
        out.append(dict(id=idx, correct=score['passed']==64, **sample, **score))
    packed(file, [header, *out])
    return out

def summarize(split, rows):
    groups = Counter()
    pairs = defaultdict(list)
    for r in rows:
        q = PANELS[split][r['id']][0]
        if r['correct']:
            groups[q['cohort']] += 1
        if q['cohort'] == 'chain':
            pairs[q['pair']].append(r['correct'])
    assert pairs and all(len(v) == 2 for v in pairs.values())
    return dict(total=sum(groups.values()), **{k:groups[k] for k in GROUPS},
                chain_both=sum(all(v) for v in pairs.values()), chain_pairs=len(pairs),
                size=len(rows), no_program=sum(not r['code'] for r in rows),
                max_tokens=max(r['prompt'] + r['output'] for r in rows))

def evaluate(pool, split, name):
    if name not in MODELS:
        MODELS[name] = sha(make(name))
    model_sha = MODELS[name]
    root = ROOT/'scores'/split/name
    cols = PANELS[split]
    result = root/'summary.json'
    preds = root/'predictions.jsonl.gz'
    if result.exists() and preds.exists():
        obj = read(result)
        if obj['impl'] == FINGERPRINT and obj['weights'] == model_sha and sha(preds) == obj['predictions_sha']:
            return obj['score']
    ids = sorted(cols, key=lambda i:(cols[i][0]['angle'], cols[i][0]['task'], i))
    blocks = [ids[i:i+4] for i in range(0,len(ids),4)]
    jobs = [(split,name,model_sha,i,block) for i,block in enumerate(blocks)]
    stamp('inference', split=split, model=name, done=0, size=len(cols))
    flat = []
    last = time.monotonic()
    for part in pool.imap_unordered(infer_chunk, jobs):
        flat.extend(part)
        if time.monotonic() - last >= 20:
            stamp('inference', split=split, model=name, done=len(flat), size=len(cols))
            last = time.monotonic()
    flat.sort(key=lambda r:r['id'])
    assert [r['id'] for r in flat] == sorted(cols)
    packed(preds, flat)
    summary = summarize(split, flat)
    save(result, dict(impl=FINGERPRINT, weights=model_sha, predictions_sha=sha(preds), score=summary))
    print(split, name, summary, flush=True)
    return summary

def ranking(item, baseline):
    step, score = item
    eligible = score['ordinary'] >= baseline['ordinary'] and score['total'] >= baseline['total']
    return (eligible, score['chain'], score['ordinary'], score['total'], -step)

def visit_gold(pool):
    file = ROOT/'verified-gold.json'
    if file.exists() and read(file).get('impl') == FINGERPRINT:
        return
    checks = [(s,i) for s,rs in PANELS.items() for i in rs]
    total = len(checks)
    stamp('rom-reference', done=0, size=total)
    seen = Counter()
    for pos, (s, _) in enumerate(pool.imap_unordered(gold, checks, chunksize=2), 1):
        seen[s] += 1
        if pos % 128 == 0:
            stamp('rom-reference', done=pos, size=total)
    save(file, dict(impl=FINGERPRINT, tasks=dict(seen), checks=total*64))

def study():
    protocol = verify_inputs()
    with sqlite3.connect(ROOT/'rom-cache.sqlite3',timeout=60) as db:
        db.execute('PRAGMA journal_mode=WAL')
        db.execute('CREATE TABLE IF NOT EXISTS checks (impl TEXT, bank TEXT, angle TEXT, code TEXT, body TEXT, PRIMARY KEY (impl,bank,angle,code)) WITHOUT ROWID')
    with mp.get_context('fork').Pool(WORKERS, initializer=init_worker) as pool:
        visit_gold(pool)
        lockfile = ROOT/'selection-lock.json'
        if not lockfile.exists():
            arms, steps = protocol['arms'], protocol['fixed_steps']
            baseline = evaluate(pool,'quick',PARENT_TAG)
            short, quick = {}, {}
            for arm in arms:
                scores = [(step,evaluate(pool,'quick',tag(1,arm,step))) for step in steps]
                quick[arm] = {str(step):score for step,score in scores}
                short[arm] = [s for s,_ in sorted(scores,key=lambda item:ranking(item,baseline),reverse=True)[:2]]
            freeze(ROOT/'quick-shortlist.json',dict(impl=FINGERPRINT, parent=baseline, scores=quick, shortlist=short))
            selection_b = evaluate(pool,'selection',PARENT_TAG)
            selection = [(arm,step,evaluate(pool,'selection',tag(1,arm,step))) for arm in arms for step in short[arm]]
            best = max(selection,key=lambda row:(*ranking(row[1:],selection_b),row[0]=='pairs'))
            freeze(lockfile,dict(impl=FINGERPRINT, sha_seal=sha(ROOT/'seal.json'), timestamp=time.time(),
                                 parent=selection_b, shortlist=short, scores=selection, arm=best[0], step=best[1]))
        lock = read(lockfile)
        assert lock['impl']==FINGERPRINT and lock['sha_seal']==sha(ROOT/'seal.json')
        print('Selection locked',lock['arm'],lock['step'],flush=True)
        primary = [tag(seed,arm,lock['step']) for arm in protocol['arms'] for seed in (1,2)]
        endpoints = [name+'-'+f'{step:06d}' for name,step in protocol['day_end'].items()]
        targets = list(dict.fromkeys([PARENT_TAG,*primary,*endpoints,*protocol['final']['historical_models']]))
        table = {name:evaluate(pool,'closed',name) for name in targets}
    from paired import comparisons
    comparisons(PANELS['closed'], table, primary, endpoints, FINGERPRINT)
    freeze(ROOT/'final-scores.json',dict(impl=FINGERPRINT, closed=table, selected_arm=lock['arm'],
                                         common_step=lock['step'], primary=primary, endpoints=endpoints,
                                         lock=sha(lockfile), seal=sha(ROOT/'seal.json')))
    stamp('complete', results_sha=sha(ROOT/'final-scores.json'))

if __name__ == '__main__':
    try:
        study()
    except BaseException as exc:
        stamp('error', message=repr(exc)[:1200])
        raise

