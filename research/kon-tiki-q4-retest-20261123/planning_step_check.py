"""Compare natural wording with an oracle step-by-step view, on selection only."""
import multiprocessing as mp

from paths import ROOT, digest, enc, jsonlines, packed, read, save, sha
from runtime import audit, bank_arrays, library, predict

PARENT = 's1-pairs-192000'
ORDINAL = ('первого', 'второго', 'третьего', 'четвёртого', 'пятого', 'шестого',
           'седьмого', 'восьмого', 'девятого', 'десятого', 'одиннадцатого', 'двенадцатого')
BINARY = {'+':'прибавь', '-':'вычти', '*':'умножь на', '/':'раздели на'}
UNARY = {'neg':'поменяй знак', 'abs':'возьми модуль', 'square':'возведи в квадрат',
         'sqrt':'извлеки квадратный корень', 'reciprocal':'замени обратным числом',
         'int':'отбрось дробную часть в сторону нуля', 'frac':'оставь дробную часть со знаком числа',
         'sign':'возьми знак числа, принимая знак нуля равным нулю',
         'sin':'вычисли синус', 'cos':'вычисли косинус', 'atan':'вычисли арктангенс'}

def step_wording(task):
    instructions = []
    def label(part):
        if isinstance(part, str):
            return part
        if part == len(instructions):
            return 'полученное число'
        return 'результат ' + ORDINAL[part-1] + ' шага'
    def walk(tree):
        if isinstance(tree, str):
            return tree
        if isinstance(tree, dict):
            return tree.get('constant','число пи')
        op = tree[0]
        operands = [walk(child) for child in tree[1:]]
        left = label(operands[0])
        if op in BINARY:
            right = label(operands[1])
            step = 'возьми ' + left + ' и ' + BINARY[op] + ' ' + right
        else:
            step = 'возьми ' + left + ' и ' + UNARY[op]
        prefix = '' if not instructions else 'затем '
        sentence = prefix + step
        instructions.append(sentence[0].upper()+sentence[1:]+'.')
        return len(instructions)
    result = walk(task['tree'])
    if not instructions:
        instructions.append('Возьми '+label(result)+'.')
    dest = task['store']
    instructions.append('Оставь итог на экране X.' if dest=='X' else 'Запиши итог в '+dest+'.')
    return ' '.join(instructions)

ROWS = {}
ENGINE = None
def init_worker():
    global ENGINE
    ENGINE = library(ROOT/'models'/(PARENT+'.mka'))

def score(idx):
    task, baseline, bank = ROWS[idx]
    text = step_wording(task)
    pred = predict(ENGINE, dict(task=text, angle=task['angle']))
    result = audit(ENGINE,task['angle'],pred['code'],bank)
    return dict(id=idx, natural=baseline['correct'], steps=result['passed']==64,
                step_checks=result['passed'], input_steps=text, output_SPEC=pred['spec'],
                output_HEX=pred['code'], same_hex_as_reference=bool(pred['code']) and pred['code']==task['reference_code'],
                max_context=pred['prompt']+pred['output'])

def main():
    data = ROOT/'panels/selection'
    seal = read(ROOT/'seal.json')['panels']['selection']
    assert sha(data/'tasks.jsonl.gz')==seal['tasks'] and sha(data/'banks.jsonl.gz')==seal['banks']
    assert read(ROOT/'selection-lock.json')['arm']=='pairs' and read(ROOT/'selection-lock.json')['step']==192000
    records = ROOT/'scores/selection'/PARENT
    source = read(records/'summary.json')
    assert source['predictions_sha']==sha(records/'predictions.jsonl.gz')
    assert source['weights']==sha(ROOT/'models'/(PARENT+'.mka'))
    predictions = {r['id']:r for r in jsonlines(records/'predictions.jsonl.gz')}
    for task, bank in zip(jsonlines(data/'tasks.jsonl.gz'),jsonlines(data/'banks.jsonl.gz'),strict=True):
        if task['cohort']!='ordinary':
            continue
        idx = task['id']
        assert idx==bank['id'] and digest(enc([bank['inputs'],bank['outputs']]))==task['bank_hash']
        assert len(step_wording(task).encode())<1025
        ROWS[idx]=task,predictions[idx],bank_arrays(bank['inputs'],bank['outputs'])
    assert len(ROWS)==96
    ids=sorted(ROWS,key=lambda idx:(ROWS[idx][0]['angle'],idx))
    with mp.get_context('fork').Pool(8,initializer=init_worker) as pool:
        rows=sorted(pool.imap_unordered(score,ids,chunksize=2),key=lambda v:v['id'])
    assert len(rows)==96 and len({r['id'] for r in rows})==96
    assert all(r['max_context']<=1024 for r in rows)
    datafile=ROOT/'planning-step-rows.jsonl.gz'
    packed(datafile,rows)
    stats=dict(tasks=len(rows),natural=sum(r['natural'] for r in rows),steps=sum(r['steps'] for r in rows),
               rescued=sum(r['steps'] and not r['natural'] for r in rows),
               lost=sum(r['natural'] and not r['steps'] for r in rows),
               both=sum(r['steps'] and r['natural'] for r in rows),
               neither=sum(not r['steps'] and not r['natural'] for r in rows),
               reference_hex=sum(r['same_hex_as_reference'] for r in rows),
               max_context=max(r['max_context'] for r in rows))
    assert stats['natural']==source['score']['ordinary']
    save(ROOT/'planning-step-check.json',dict(model=PARENT,weights=source['weights'],view='oracle steps from gold expression; no additional training',
         panel=seal,baseline=source['predictions_sha'],native=sha(ROOT/'native.so'),code=sha(__file__),
         rows_sha=sha(datafile),stats=stats))
    print(stats,flush=True)

if __name__=='__main__':main()

