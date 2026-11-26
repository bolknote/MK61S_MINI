"""Write the day-one report from sealed scores and matched trajectory receipts."""
from settings24 import *

def report():
    lock=read(HERE/'selection-lock.json');closed=read(HERE/'closed-results.json');cycles=read(HERE/'cycle-results.json')
    lines=['# Kon-Tiki 3M после суток обучения на составных русских условиях','',
        'Нативный Q4, окно 1024 токена. Каждая первая программа выполнена на 64 наборах входов с проверкой X и всех регистров. Прямой разбор выключен.','',
        '| Снимок | Обычные /192 | Прикладные /256 | Роли /256 | Цепочки /320 | Всего /1024 | Новых / потеряно у родителя |',
        '|---|---:|---:|---:|---:|---:|---:|']
    for name,q in sorted(closed['scores'].items()):
        rep=name.split('-')[0];delta=closed['paired'].get(rep+'-parent-00 -> '+name)
        net='—' if delta is None else f"{delta['total']['gains']} / {delta['total']['losses']}"
        lines.append(f"| {name} | {q['ordinary']} | {q['applied']} | {q['role']} | {q['chain']} | {q['total']} | {net} |")
    lines+=['','## Отбор по валидации','']
    for a,v in lock['arms'].items():
        lines.append(f"Для ветки {a} с родителем сравнили снимок за {v['compare']} ч. Правило отбора выбрало "+(f"{v['selected']} ч." if v['selected'] else 'исходную модель.'))
    lines+=['','## Результат полного цикла','',
            '| Снимок | Ложные DONE | Испорчено /128 | Исправлено /128 | Сохранено прежних исправлений |',
            '|---|---:|---:|---:|---:|']
    for k,q in sorted(cycles['counts'].items()):
        repaired=cycles['repairs'].get(k,{}).get('retained','—')
        lines.append(f"| {k} | {q['false_finish']} | {q['corruption']} | {q['repair']} | {repaired} |")
    lines+=['','В полном цикле каждому снимку даны 128 правильных программ и 128 программ с одной ошибкой. Завершение проверялось на закрытых численных входах.','',
            '## Динамика валидации','',
            '| Зерно | Ветка | Часы | Обычные | Прикладные | Роли | Цепочки | Впервые верно | Потеряно |',
            '|---:|---|---:|---:|---:|---:|---:|---:|---:|']
    for rep in (1,2):
        for arm in ARMS:
            for h in HOURS:
                sub=HERE/'scores/validation'/f's{rep}-{arm}-{h:02}';q=read(sub/'summary.json')['score'];change=read(sub/'paired.json')['total']
                lines.append(f"| {rep} | {arm} | {h} | {q['ordinary']} | {q['applied']} | {q['role']} | {q['chain']} | {change['gains']} | {change['losses']} |")
    arms=read(HERE/'continuation-decision.json')['arms']
    lines+=['','По динамике двух зёрен продолжение назначено для '+(', '.join(arms) if arms else '0 веток')+'.',
            '','[Парные сравнения с доверительными интервалами](closed-results.json) · [Полный цикл](cycle-results.json) · [Протокол](protocol.json)']
    atomic(HERE/'REPORT.md',('\n'.join(lines)+'\n').encode())

