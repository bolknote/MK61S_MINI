"""Build the comparative report exclusively from sealed predictions and paired counts."""
from step_common import *
def build():
    final=read(WORK/'final-scores.json');lock=read(WORK/'selection-lock.json')
    cmp=read(WORK/'paired-results.json')['comparisons'];p=final['common_pass'];scores=final['closed']
    assert final['paired']==sha(WORK/'paired-results.json') and final['lock']==sha(WORK/'selection-lock.json')
    lines=['# Kon-Tiki 3M после обучения на двух формулировках','',
        f"На валидации первого зерна выбран проход {p}, ветка {lock['arm']}. В каждой строке закрытого теста одни и те же 1 024 русские задачи. Эмулятор проверил первую программу на 64 наборах значений X и регистров.",
        '','| Зерно | Модель | Цепочки /320 | Роли /256 | Прикладные /256 | Обычные /192 | Всего /1024 |',
        '|---:|---|---:|---:|---:|---:|---:|']
    for rep in (1,2):
        for arm,step in [('pairs',192000),('transfer',192000),('direct',p),('distill',p)]:
            s=scores[f's{rep}-{arm}-{step}']
            lines.append(f"| {rep} | {arm} {step} | {s['chain']} | {s['role']} | {s['applied']} | {s['ordinary']} | {s['total']} |")
    lines+=['','## Сравнение на одних и тех же заданиях','',
       'В двух последних столбцах указаны прирост в процентных пунктах и 95%-интервал по семействам. Выигрыш означает новое правильное решение, потеря означает исчезновение прежнего решения.',
       '','| Зерно | Сравнение | Группа | Выигрыши | Потери | Прирост, п.п. | 95%-интервал, п.п. |',
       '|---:|---|---|---:|---:|---:|---|']
    labels={'ordinary':'обычные','applied':'прикладные','chain':'цепочки','role':'роли'}
    for rep in (1,2):
        for first,second in [(f's{rep}-pairs-192000',f's{rep}-direct-{p}'),(f's{rep}-pairs-192000',f's{rep}-distill-{p}'),
                             (f's{rep}-direct-{p}',f's{rep}-distill-{p}')]:
            v=cmp[first+' -> '+second]
            for g in ('ordinary','applied','chain','role'):
                a=v[g];left,right=a['interval_pp']
                lines.append(f"| {rep} | {first.split('-')[1]} → {second.split('-')[1]} | {labels[g]} | {a['gains']} | {a['losses']} | {a['delta_pp']:+.2f} | [{left:+.2f}, {right:+.2f}] |")
    lines+=['','## Выбор вычисления по тексту','',
            '| Зерно | Ветка | Три величины | Четыре величины | Есть лишняя величина | Оба вопроса пары |',
            '|---:|---|---:|---:|---:|---:|']
    for rep in (1,2):
        for t in (f's{rep}-pairs-192000',f's{rep}-transfer-192000',f's{rep}-direct-{p}',f's{rep}-distill-{p}'):
            q=scores[t];parts=q['subgroups']
            cells=['/'.join(map(str,parts.get(k,[0,0]))) for k in ('given_3','given_4','spare_input')]
            lines.append('| '+' | '.join([str(rep),t.split('-')[1],*cells,f"{q['both']}/{q['pairs']}"])+' |')
    qualifies={}
    for a in ('direct','distill'):
        sel=next(r for r in lock['selection'] if r['arm']==a and r['step']==p)
        qualifies[a]=sel['eligible'] and all(v['count_thresholds'] and v['interval_above_zero'] for v in final['decision_by_seed'][a])
    arm=lock['arm'] if lock['eligible'] and qualifies[lock['arm']] else None
    if arm=='distill' and qualifies['direct']:
        near=all(cmp[f's{r}-direct-{p} -> s{r}-distill-{p}'][g]['interval_pp'][0]<=0<=
                 cmp[f's{r}-direct-{p} -> s{r}-distill-{p}'][g]['interval_pp'][1] for r in (1,2) for g in ('ordinary','applied'))
        if near:arm='direct'
    gate='Порог на обоих зёрнах и интервальную проверку прошла выбранная ветка '+str(arm)+'. Для переноса на устройство требуется проверка ложных DONE, порчи правильных программ и сохранённых исправлений в полном цикле.' if arm else 'По заранее заданному критерию рабочим родителем остаётся pairs-192000.'
    lines+=['','## Решение','',gate,'','Окно составляло 1 024 токена. Прямой разбор условий был отключён. В модели дистилляции дополнительный сигнал поступал от замороженного родителя при совпадении нативного префикса и смысла литералов. Для выбора шага использовалась валидация первого зерна.']
    atomic(WORK/'REPORT.md',('\n'.join(lines)+'\n').encode())
    freeze(WORK/'recommendation.json',dict(eligible_by_arm=qualifies,advance_to_full_cycle=arm,weights_promoted=False,
        closed_results=sha(WORK/'final-scores.json'),report=sha(WORK/'REPORT.md')))
if __name__=='__main__':build()
