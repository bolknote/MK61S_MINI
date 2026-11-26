"""Repack tensors into the firmware format using the verified original tokenizer and RoPE tables."""
import struct,zlib
from paths import *
def vocabulary():
    d=(ROOT/'template.mka').read_bytes();h=struct.unpack_from('<32I',d)
    assert digest(d[h[16]:])==TOKENIZER
    out=[]
    for i in range(h[10]):
        off,n,_,_=struct.unpack_from('<IHBB',d,h[16]+8*i);out.append(d[off:off+n])
    return out
def path_for(tag):
    if tag in ('parent-B','choice','replay'):return {'parent-B':PARENT,'choice':CHOICE,'replay':REPLAY}[tag]
    seed,arm,step=tag.split('-');assert seed in ('s1','s2') and arm in ('pairs','transfer') and step.isdigit()
    return TRAIN/'runs'/f'{seed}-{arm}'/step
def make(tag):
    dest=ROOT/'models'/(tag+'.mka');folder=path_for(tag);raw=(folder/'model.mkqb').read_bytes()
    receipt=read(ROOT/'server-completion.json')
    if tag in ('parent-B','choice'):assert digest(raw)==(receipt['parent']['packet'] if tag=='parent-B' else read(TRAIN/'protocol.json')['teacher_packet'])
    if tag.startswith('s'):
        key,step=tag.rsplit('-',1);assert digest(raw)==receipt['runs'][key]['snapshots'][str(int(step))]['packet']
    if tag=='replay':
        m=read(folder/'manifest.json');assert digest(raw) in m.values()
    assert raw[:8]==b'MKQBv1\0\0';n=struct.unpack_from('<I',raw,8)[0];q=json.loads(raw[12:12+n]);payload=memoryview(raw)[12+n:]
    d=bytearray((ROOT/'template.mka').read_bytes());h=struct.unpack_from('<32I',d)
    assert q['mode']=='q4' and h[4:14]==(10,128,384,4,2,32,8224,1024,1,2) and digest(d[h[16]:])==TOKENIZER
    cfg=q['config'];assert [cfg[k] for k in ('num_hidden_layers','hidden_size','intermediate_size','num_attention_heads','num_key_value_heads','head_dim','vocab_size')]==list(h[4:11])
    names=['model.embed_tokens.weight','model.norm.weight']
    for j in range(h[4]):
        for suffix in ('input_layernorm.weight','self_attn.q_proj.weight','self_attn.k_proj.weight','self_attn.v_proj.weight','self_attn.q_norm.weight','self_attn.k_norm.weight','self_attn.o_proj.weight','post_attention_layernorm.weight','mlp.gate_proj.weight','mlp.up_proj.weight','mlp.down_proj.weight'):
            names.append(f'model.layers.{j}.{suffix}')
    ts={t['name']:t for t in q['tensors']};assert ts.keys()==set(names)
    for i,name in enumerate(names):
        t=ts[name];pos=h[15]+32*i;r=list(struct.unpack_from('<8I',d,pos));b=payload[t['offset']:t['offset']+t['bytes']]
        assert len(b)==t['bytes']==r[6]+r[7]
        assert (r[:2]==t['shape'] and r[2]==t.get('bits',4)) if len(t['shape'])==2 else (r[1]==t['shape'][0] and r[2]==32)
        d[r[4]:r[4]+r[6]]=b[:r[6]]
        if r[7]:d[r[5]:r[5]+r[7]]=b[r[6]:]
        r[3]=0;struct.pack_into('<8I',d,pos,*r)
    struct.pack_into('<I',d,116,zlib.crc32(d[128:]));struct.pack_into('<I',d,124,zlib.crc32(d[:124]))
    mh=digest(d)
    if tag in ('parent-B','choice'):assert mh==receipt['parent']['native' if tag=='parent-B' else 'choice'],(tag,mh)
    if not dest.exists():atomic(dest,d)
    else:assert sha(dest)==mh
    return dest
