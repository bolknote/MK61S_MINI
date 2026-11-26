import concurrent.futures as cf
import gzip,math,os,subprocess,threading,time,traceback,urllib.request,urllib.error
from collections import Counter
from design import *
from semantics import domain,relations,prepare,make_bank,text,registers,parse,TYPES
CACHE=Path(os.environ.get('KONTIKI_AUTHOR_CACHE','/private/tmp/kt23-author-cache'))
MODELS={'qwen':('http://127.0.0.1:19547','Qwen/Qwen3.8-Flash-Next-FP8'),'ds':('http://127.0.0.1:19546','deepseek-ai/DeepSeek-V4.1-Flash')}
CAP={k:threading.BoundedSemaphore(n) for k,n in [('qwen',6),('ds',3)]}
WRITE="""Ты автор новых русских задач для карманного программируемого калькулятора. Пользователь увидит только свой текст и установленный режим углов. Пиши естественно и кратко. Имена регистров сохраняй латиницей (R0..RE). Если результат нужен только на экране X, можно так и сказать. Если нужен другой регистр, явно потребуй запись в него. Не добавляй лишних условий, единиц пересчёта или скрытых констант. Не пиши решение, формулу, машинные коды и служебные метки. Одна однозначная арифметическая просьба на задание.
Для заданных формул передай точный порядок и область каждой операции. Для близкой пары сохрани общую завязку и одни и те же величины, изменяя только требуемое вычисление. Математические цепочки не выдавай за измерения. У sign нуль даёт нуль, frac и int считаются отсечением к нулю. Для задач со сценарием возьми правдоподобную конкретную бытовую или рабочую ситуацию, единицы должны согласовываться; при необходимости выбери близкий сюжет. Когда формулы и определений нет, придумай вопрос сам, исходя из темы и типов регистров. Именно в этом случае не навязывай пошаговую формулировку, выбор арифметики и смысл чисел за тобой. Можно ограничить области неравенствами непосредственно между входами, явно или физическим смыслом. Не делай текст из готового шаблона. Не требуй округления, условных ветвлений, смены режима углов или дополнительных записей."""
REVIEW="""Ты независимо решаешь задачи пользователя для научного калькулятора. Видны только русский текст и режим DEG, RAD или GRAD. Для каждой запиши точную формулу значения X в виде обычного арифметического выражения. Имена входов R0..RE, константы числа или pi, скобки, + - * / и одноаргументные функции abs, neg, square, sqrt, reciprocal, sign, frac, int, cos, sin, atan. sign(0)=0; int и frac с отсечением к нулю. store — названный пользователем регистр для записи или X. Если смысл неоднозначен, не хватает данных, единицы несовместимы либо запрос выходит за эти средства, поставь ok=false.
Укажи через запятую тип каждой упомянутой исходной величины: R1=real,R3=positive ... Доступны real (любые вещественные), positive, nonnegative, count (целые >=0), countpos (целые >0), percent (от 0 до 100). Обязательные физические соотношения между входами перечисли через запятую в relations (например R1>R2); если их нет, оставь пустую строку. Не придумывай ограничения. Если для точного физического смысла требуется ограничение, которое нельзя указать этими типами или простым сравнением регистров либо числа, можно поставить ok=false. Не округляй непрерывный результат и не выводи объяснений."""
def schema(fields):
    rec={'type':'object','properties':{k:{'type':v} for k,v in fields.items()},'required':list(fields),'additionalProperties':False}
    return {'type':'object','properties':{'items':{'type':'array','items':rec}},'required':['items'],'additionalProperties':False}
WR=schema({'id':'string','task':'string'})
RV=schema({'id':'string','ok':'boolean','formula':'string','store':'string','domains':'string','relations':'string'})
RV['properties']['items']['items']['properties']['store']['enum']=['X',*REGS]
REVIEW += ' В поле formula пиши только выражение справа от знака равенства. Если запись в память не запрошена, store равен X.'
def ask(who,system,items,spec,temp):
    url,model=MODELS[who];msg=[{'role':'system','content':system},{'role':'user','content':json.dumps(items,ensure_ascii=False)}]
    key=digest(enc([model,msg,spec,temp]))
    dest=CACHE/'responses'/key[:2]/(key+'.gz')
    if dest.exists():return json.loads(gzip.decompress(dest.read_bytes()))
    packet={'model':model,'messages':msg,'temperature':temp,'max_tokens':4100,'stream':False,
            'chat_template_kwargs':{'thinking':False,'enable_thinking':False},'response_format':{'type':'json_schema','json_schema':{'name':'answers','strict':True,'schema':spec}}}
    transport_errors=0
    malformed=0
    while True:
        try:
            req=urllib.request.Request(url+'/v1/chat/completions',data=json.dumps(packet,ensure_ascii=False).encode(),headers={'Content-Type':'application/json'})
            with CAP[who],urllib.request.urlopen(req,timeout=360) as response:raw=json.load(response)
            body=raw['choices'][0]['message']['content'];items=json.loads(body)['items'];out={str(a['id']):a for a in items}
            atomic(dest,gzip.compress(enc(out),mtime=0));return out
        except OSError as exc:
            reason=str(exc)
            if isinstance(exc,urllib.error.HTTPError):
                reason=exc.read().decode(errors='replace')[:420]
                if exc.code in (400,401,403,404,422):raise RuntimeError(str(exc)+' '+reason)
            transport_errors+=1
            if transport_errors in (1,4) or transport_errors%12==0:
                print('Retrying teacher',who,key[:9],transport_errors,reason[:240],flush=True)
            time.sleep(min(120,12*2**min(4,transport_errors-1)))
        except (ValueError,TypeError,KeyError):
            malformed+=1
            if malformed>=3:raise
            time.sleep(2)
PAIR={'chain','role'}
def block(s,g,j,policy):
    f=CACHE/'units'/s/g/(str(j)+'.gz')
    if f.exists():return json.loads(gzip.decompress(f.read_bytes()))
    num=4 if g in PAIR else 8;units=[]
    for i in range(j*num,(j+1)*num):
        try:units.append(design(s,g,i,policy))
        except ValueError:continue
    writer=('qwen','ds')[j%2];other='ds' if writer=='qwen' else 'qwen'
    prompts=[]
    for h,u in enumerate(units):
        for side,q in enumerate(u):
            label=f'{h}-{side}';q['label']=label
            v=dict(id=label,тип=g,пара=str(h) if g in PAIR else '',описание=q['brief'],режим=q['angle'],результат=q['store'],типы=q['types'])
            if g!='chain':v['сюжет']=q['topic']
            if q['tree'] is not None:v['формула_для_автора']=text(q['tree'])
            if q['ask']:v['вопрос']=q['ask']
            prompts.append(v)
    if not prompts:return {'units':[],'bad':{'no candidates':num}}
    wrote=ask(writer,WRITE,prompts,WR,.76)
    for u in units:
        for q in u:q['task']=wrote.get(q['label'],{}).get('task','').strip();q['reviews_raw']=[];q['author']=MODELS[writer][1]
    for side in range(2 if g in PAIR else 1):
        group=[u[side] for u in units];rng(s,g,j,side,'isolated-review').shuffle(group)
        request=[{'id':str(i),'условие':q['task'],'режим':q['angle']} for i,q in enumerate(group)]
        for who in ([other,writer] if g=='ordinary' else [other]):
            out=ask(who,REVIEW,request,RV,0.)
            for i,q in enumerate(group):q['reviews_raw'].append([MODELS[who][1],out.get(str(i),{})])
    result={'units':units,'bad':{}};atomic(f,gzip.compress(enc(result),mtime=0));return result
def verify_unit(u):
    q0=u[0];alltypes=q0['types'].copy();allrel=q0['relations'][:];ordinary=q0['cohort']=='ordinary'
    for q in u:
        task=q['task'];rr=set(q['types']);found=set(re.findall(r'(?<![a-zа-я0-9])R[0-9A-E](?![a-zа-я0-9])',task,re.I)) if task else set()
        found={r.upper() for r in found}
        if not 12<=len(task.encode())<=900 or not found or found-(rr|{q['store']}):raise ValueError('bad wording or registers')
        if q['store']!='X' and q['store'] not in found:raise ValueError('missing requested destination')
        for a,rx in [('DEG',r'градус'),('RAD',r'радиан'),('GRAD',r'\b(?:град[ыа]х?|гон[ыа]х?)\b')]:
            if q['angle']!=a and re.search(rx,task,re.I):raise ValueError('contradictory angle')
        solutions=[];reviewers=[]
        for who,answer in q.pop('reviews_raw'):
            if not answer.get('ok') or answer.get('store','').upper().strip()!=q['store']:raise ValueError('blind intent/store')
            formula=answer['formula'].strip()
            assignment=re.fullmatch(r'(X|R[0-9A-E])\s*=\s*(.+)',formula,re.I)
            if assignment:
                if assignment[1].upper()!=q['store']:raise ValueError('contradictory formula destination')
                formula=assignment[2]
            t=parse(formula)
            if not registers(t)<=rr or not registers(t)<=found:raise ValueError('unknown input')
            if ordinary:
                if registers(t)!=rr:raise ValueError('missing ordinary inputs')
                dt=domain(answer.get('domains',''),rr)
                for k,v in dt.items():
                    old=alltypes[k]
                    if old=='real' or (old in ('positive','nonnegative') and v in ('countpos','percent')):alltypes[k]=v
                    elif old=='countpos' and v=='percent':raise ValueError('incompatible physical type')
                for item in relations(answer.get('relations',''),rr):
                    if item not in allrel:allrel.append(item)
            solutions.append(t);reviewers.append(who)
        if ordinary:q['tree']=solutions[0]
        if not registers(q['tree'])<=found:raise ValueError('missing input')
        q['reviews']=solutions;q['reviewers']=reviewers;q['blind_formulas']=[text(t) for t in solutions]
        for k in ('label','brief','ask'):q.pop(k,None)
    for q in u:q['types']=alltypes;q['relations']=allrel
    if len(u)==2 and signature(u[0]['task'])==signature(u[1]['task']):raise ValueError('identical contrast wording')
    return prepare(u)
def checked(result):
    out=[];bad=Counter(result['bad'])
    for u in result['units']:
        try:out.append(verify_unit(u))
        except (ValueError,TypeError,KeyError,IndexError,SyntaxError,ArithmeticError,AttributeError) as e:bad[str(e)[:90] or type(e).__name__]+=1
    return {'units':out,'bad':bad}
def main():
    if (ROOT/'seal.json').is_file():return
    policy=read(ROOT/'held-paths.json')
    f=CACHE/'training-fingerprints.jsonl.gz';assert sha(f)==read(ROOT/'history.json')['word_hashes']
    protected=set(jsonlines(f));used=set();keys=[(s,g) for s in QUOTAS for g in GROUPS];needs={(s,g):QUOTAS[s][GROUPS.index(g)] for s,g in keys}
    status_rows=ROOT/'status-validation/tasks.jsonl.gz'
    if status_rows.is_file():
        protected.update(signature(q['task']) for q in jsonlines(status_rows))
    counts=Counter();accepted={k:[] for k in keys};reject=Counter();consumed=Counter();issued=Counter();fut={};todo={};completed={k:{} for k in keys}
    quota=lambda v: 8
    def admit():
        for k in keys:
            while consumed[k] in completed[k]:
                out=completed[k].pop(consumed[k]);consumed[k]+=1;reject.update(out['bad'])
                for u in out['units']:
                    if counts[k]>=needs[k]:break
                    h={signature(q['task']) for q in u}
                    if len(h)!=len(u) or (h&protected or h&used):reject['duplicate wording']+=1;continue
                    accepted[k].append(u);used.update(h);counts[k]+=len(u)
            if counts[k]==needs[k]:
                path=ROOT/'panels'/k[0]/(k[1]+'.jsonl.gz')
                if not path.exists():packed(path,accepted[k])
    for k in keys:
        output=ROOT/'panels'/k[0]/(k[1]+'.jsonl.gz')
        if output.is_file():
            accepted[k]=list(jsonlines(output));counts[k]=sum(map(len,accepted[k]));assert counts[k]==needs[k]
            for u in accepted[k]:used.update(signature(q['task']) for q in u)
    with cf.ThreadPoolExecutor(max_workers=22) as writers,cf.ProcessPoolExecutor(max_workers=4) as validators:
        while any(counts[k]<needs[k] for k in keys):
            for future in list(fut):
                if future.done():
                    k,j=fut.pop(future)
                    try:
                        res=future.result()
                    except (ValueError,TypeError,RuntimeError,KeyError,OSError) as error:
                        print('Writer batch failed', k, j, repr(error)[:650],flush=True)
                        completed[k][j]={'units':[],'bad':{'unavailable author/reviewer batch':1}}
                        continue
                    todo[validators.submit(checked,res)]=(k,j)
            for future in list(todo):
                if future.done():
                    k,j=todo.pop(future)
                    try:completed[k][j]=future.result()
                    except Exception:
                        traceback.print_exc()
                        raise
            admit()
            while len(fut)<22 and len(todo)<48:
                eligible=[k for k in keys if counts[k]<needs[k] and counts[k]+max(0,issued[k]-consumed[k])*5<needs[k]+5]
                if not eligible:break
                k=min(eligible,key=lambda v:(counts[v]+5*(issued[v]-consumed[v]))/(needs[v]**.8))
                j=issued[k];issued[k]+=1;fut[writers.submit(block,*k,j,policy)]=(k,j)
            save(ROOT/'author-status.json',dict(counts={s:{g:counts[s,g] for g in GROUPS} for s in QUOTAS},top_rejections=reject.most_common(12),updated=time.time()))
            time.sleep(.6)
    panel_hashes={}
    for s in QUOTAS:
        units=[u for g in GROUPS for u in accepted[s,g]];rng(SEED,'presentation-order',s).shuffle(units)
        records=[];banks=[]
        for u in units:
            for i,q in enumerate(u):
                x,y=make_bank(q,u[1-i] if len(u)==2 else None)
                banks.append({'id':q['id'],'inputs':x,'outputs':y});records.append(q)
        tasks=ROOT/'panels'/s/'tasks.jsonl.gz';cases=tasks.with_name('banks.jsonl.gz');packed(tasks,records);packed(cases,banks)
        panel_hashes[s]={'tasks':sha(tasks),'banks':sha(cases),'size':len(records),'groups':dict(Counter(q['cohort'] for q in records))}
    freeze(ROOT/'seal.json',dict(protocol=sha(ROOT/'protocol.json'),holdouts=sha(ROOT/'held-paths.json'),
        panels=panel_hashes,total_words=len(used),before_any_main_panel_candidate_eval=True,
        separate_first_seed_validation=sha(status_rows) if status_rows.is_file() else None))
    print('Sealed independent panels',panel_hashes,flush=True)
if __name__=='__main__':main()
