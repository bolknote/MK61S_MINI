"""Reserve fresh families and write validation and test panels without model outputs."""
from balance_settings import *
import author as panel_author
import reserve as design
import authors
import design24

TOPICS = {
    'validation': 'пошив рукавиц для пасеки|изготовление пробковых штампов|обмер деревянных ширм|приёмка флористических губок|учёт барабанных палочек|студия звуковых книг|обслуживание овоскопов|окраска лоскутных панно|сборка дорожных указателей|раскрой занавесок для вагонов|учёт скальных зацепов|подготовка книжных закладок|фабрика бамбуковых подставок|кружок инкрустации соломкой|выдача рыболовных катушек|хранилище прозрачных плёнок'.split('|'),
    'closed': 'починка тростей для гобоя|тираж силиконовых ковриков|прокат снаряжения для керлинга|приёмка пекарских противней|монтаж акустических экранов|расфасовка стеклянной крошки|сборка кукол для вертепа|учёт натяжных тросиков|швейный класс при музее|изготовление держателей для кистей|склад матов для йоги|подготовка марок для обмена|заготовка бланков для офорта|упаковка лабораторных сит|выдача стоек для хора|уход за рассадой ирисов|переплёт полевых дневников|раскрой баннерной сетки|укладка тротуарной мозаики|производство льняных салфеток|монтаж ливневых решёток|сортировка фарфоровых ручек|обмен сценических костылей|реставрация шкафов для пластинок|оклейка карт для лото|хранение наборов литер|участок сборки ксилофонов|приёмка тюбиков туши|изготовление клубных вымпелов|обслуживание бассейна для моделей|поставка войлочных прокладок|подготовка кассет под диафильмы'.split('|')}

def previous_panels():
    return [p for base in (PRIOR,STEP,OLD,CHAIN) for p in sorted(base.glob('panels/*/tasks.jsonl.gz'))]+[PRIOR/'status-validation/tasks.jsonl.gz']

def configure():
    design.HERE=panel_author.HERE=HERE
    design.protocol=protocol
    design.rng=lambda *key:rng('nov26-design',*key)
    design.previous_panels=panel_author.previous_panels=previous_panels
    design.TOPICS=TOPICS
    panel_author.rng=lambda *key:rng('nov26-independent-prose',*key)
    authors.CACHE=HERE/'author-cache'
    authors.MODELS['ds']=('http://127.0.0.1:19586',authors.MODELS['ds'][1])
    authors.MODELS['qwen']=('http://127.0.0.1:8000',authors.MODELS['qwen'][1])

# Older source uses the same stable generator. Salt record IDs, physical inputs and banks as well.
historical_task=panel_author.task
def task(split,group,i,policy):
    unit=historical_task(split,group,2100000+i,policy)
    for q in unit:
        q['id']=q['id'].replace('KT25-','KT26-')
        q['pair']=q['pair'].replace('KT25-','KT26-')
        if group=='chain':q['family']=q['pair']
    return unit

if __name__=='__main__':
    configure()
    if sys.argv[1]=='reserve':design.reserve()
    else:
        panel_author.task=task
        panel_author.run()
