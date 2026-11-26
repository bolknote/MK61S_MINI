"""Retrieve signed-input evaluation outputs without downloading weights or train corpora."""
from remote_io import *

def collect():
    names=['verified-gold.json','quick-shortlist.json','selection-lock.json','paired-results.json','final-scores.json','eval-status.json']
    fetch(names)
    final=read(ROOT/'final-scores.json')
    lock=read(ROOT/'selection-lock.json')
    assert read(ROOT/'eval-status.json')['results_sha']==sha(ROOT/'final-scores.json')
    assert final['seal']==sha(ROOT/'seal.json') and final['lock']==sha(ROOT/'selection-lock.json')
    data=read(ROOT/'paired-results.json')
    assert data['impl']==final['impl']==lock['impl']
    for model,metrics in final['closed'].items():
        directory='scores/closed/'+model+'/'
        fetch([directory+'summary.json',directory+'predictions.jsonl.gz'])
        summary=read(ROOT/directory/'summary.json')
        preds=ROOT/directory/'predictions.jsonl.gz'
        assert summary['predictions_sha']==sha(preds) and summary['score']==metrics
        assert sum(r['correct'] for r in jsonlines(preds))==metrics['total']
    comparisons=data['comparison']
    lines=['# Kon-Tiki 3M после 24 часов обучения','',
           'Четыре запуска от B-57600 завершились. На новом закрытом тесте 1024 задачи. Каждая первая программа должна пройти 64 проверки на МК-61. Проверяются экран X и все 15 регистров. Пользовательская формулировка и режим угла — весь вход модели. Окно 1024 токена, нативные веса Q4, арифметика активаций INT8, прямой разбор отключён.','',
           '| Снимок | Всего /1024 | Цепочки /320 | Обе из пары /160 | Роли величин /256 | Прикладные /256 | Обычные /192 | Выиграно / потеряно у B |',
           '|---|---:|---:|---:|---:|---:|---:|---:|']
    table=final['closed']
    for name in dict.fromkeys(['parent-B',*final['primary'],*final['endpoints'],'choice','replay']):
        s=table[name]; delta=comparisons.get('parent-B -> '+name,{}).get('total',{})
        paired=f"{delta['gains']} / {delta['losses']}" if delta else '—'
        lines.append(f"| {name} | {s['total']} | {s['chain']} | {s['chain_both']} | {s['role']} | {s['applied']} | {s['ordinary']} | {paired} |")
    lines += ['',f"Отбор на первом зерне выбрал {lock['arm']} на шаге {lock['step']}. На закрытом тесте обе ветки обоих зёрен сравнили на этом общем шаге, затем на их собственных четырёх суточных снимках.",'',
              '### Разница суточных снимков с B-57600','',
              '| Снимок | Цепочки, п. п. и 95%-интервал | Обычные задачи, п. п. и 95%-интервал | Обычных решено впервые / потеряно |',
              '|---|---:|---:|---:|']
    for name in final['endpoints']:
        paired=comparisons['parent-B -> '+name]
        cells=[]
        for g in ('chain','ordinary'):
            p=paired[g];lo,hi=p['interval_pp']
            cells.append(f"{p['delta_pp']:+.1f} [{lo:+.1f}, {hi:+.1f}]")
        o=paired['ordinary']
        lines.append(f"| {name} | {cells[0]} | {cells[1]} | {o['gains']} / {o['losses']} |")
    lines += ['',
              'Для каждой пары моделей в paired-results.json есть переходы в обе стороны и 95%-интервалы разницы в процентных пунктах. Подвыборки пересэмплировались по парам цепочек или по сюжетам. Обычные русские задачи написаны моделями по темам без заданной формулы. Это измеряет перенос на новые формулировки в пределах этого набора.',
              '', 'Первоначальные тестовые файлы утрачены. Их шкала и архивные пороги относятся к другим заданиям. Воспроизведение нативного пути подтверждено на 48 ранее записанных ответах B и 48 ответах choice. Отдельная валидация первого зерна на 64 задачах публиковалась во время подготовки основного теста. Её тексты исключены из этого сравнения, а правило отбора зафиксировано заранее.',
              '', '[Парные сравнения](paired-results.json) · [Эталоны закрытого теста](panels/closed/tasks.jsonl.gz) · [Решение об отборе](selection-lock.json) · [Ранняя валидация](status-validation/REPORT.md)', '']
    atomic(ROOT/'REPORT.md','\n'.join(lines).encode())
    print(ROOT/'REPORT.md')
if __name__=='__main__':collect()

