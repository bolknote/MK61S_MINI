"""Small auxiliary diagnostic for selection and order of decimal constants."""
import argparse
import json
from pathlib import Path
import random

import field
import logits
import runtime

def problems():
    # Literal pools include both variable-length decimals and distractors.
    # A and B have identical sets of constants within each two-task pair.
    for index,(reg,a,b) in enumerate([(6,'53.76291','21.34'),(3,'7.625','13.5')]):
        for group in ('one','selection','affine','nested'):
            for side,(u,v) in enumerate(((a,b),(b,a))):
                load=bytes([0x60+reg])
                def number(x):
                    return bytes([14,13]+[10 if i=='.' else int(i) for i in x])
                if group=='one':
                    phrase=f'Умножь R{reg} на {u}.'
                    gold=load+number(u)+b'\x12'
                    target=lambda r:r*float(u)
                elif group=='selection':
                    phrase=f'Даны коэффициенты {a} и {b}. Умножь R{reg} на '+('второй.' if side else 'первый.')
                    gold=load+number(u)+b'\x12'
                    target=lambda r:r*float(u)
                elif group=='affine':
                    phrase=f'Умножь R{reg} на {u}, затем прибавь {v}.'
                    gold=load+number(u)+b'\x12'+number(v)+b'\x10'
                    target=lambda r:r*float(u)+float(v)
                else:
                    phrase=f'Вычти {u} из R{reg}, затем умножь результат на {v}.'
                    gold=load+number(u)+b'\x11'+number(v)+b'\x12'
                    target=lambda r:(r-float(u))*float(v)
                task=dict(task=f'Запрограммируй МК-61. {phrase} Результат оставь в X.',angle='RAD')
                rng=random.Random(16122026+index)
                xs=[[rng.randint(-90,90) for _ in range(16)] for j in range(64)]
                ys=[x[:15]+[target(x[reg])] for x in xs]
                yield (f'{group}-{index}-{side}',task,(gold+b'\x50').hex(' ').upper(),runtime.bank_arrays(xs,ys))

def run(root):
    data=root/'models'
    parent=logits.engine(root)
    assert parent.configure(0,None,0,None)==5242880
    cases=list(problems())
    table={}
    for name,q,code,bank in cases:
        check=runtime.audit(parent,q['angle'],code,bank)
        assert check['passed']==64,(name,code,check)
        table[name]=dict(task=q['task'],reference=code,results={})
    out=root/'literals.json'
    for model in [None,*sorted(data.glob('*-d?-512'))]:
        label=model.name if model else 'setun-f32'
        lib=field.load(root,model) if model else parent
        for name,q,_,bank in cases:
            r=runtime.predict(lib,q,cold=True)
            correct=runtime.audit(lib,q['angle'],r['code'],bank)['passed']
            table[name]['results'][label]=dict(hex=r['code'],passed=correct,spec=r['spec'])
        print(label,sum(row['results'][label]['passed']==64 for row in table.values()),flush=True)
    out.write_text(json.dumps(table,ensure_ascii=False,indent=2)+'\n')

if __name__=="__main__":
    ap=argparse.ArgumentParser()
    ap.add_argument("build",type=Path)
    run(ap.parse_args().build.resolve())
