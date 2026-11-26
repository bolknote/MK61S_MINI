"""Export candidate weights in the original, hashed firmware container."""
import os,struct,zlib
from step_common import *
from model_pack import TOKENIZER
def model_for(tag):
    dest=WORK/'models'/(tag+'.mka')
    rep,arm,step=tag.split('-')
    if arm in ('pairs','transfer'):
        src=PRIOR/'models'/(tag+'.mka')
        manifest=read(PRIOR/'scores/closed'/tag/'summary.json')
        assert sha(src)==manifest['weights']
        if not dest.exists():dest.parent.mkdir(parents=True,exist_ok=True);dest.symlink_to(src)
        assert sha(dest)==manifest['weights'];return dest
    assert arm in ('direct','distill') and step in ('1','2','4') and rep in ('s1','s2')
    folder=WORK/'runs'/f'{rep}-{arm}'/('pass-'+step);packet=folder/'model.mkqb';m=read(folder/'manifest.json')
    assert sha(packet)==m['packet'] and sha(folder/'trainable.safetensors')==m['master']
    rc=dest.with_suffix('.json')
    if rc.is_file() and dest.is_file():
        old=read(rc);assert old['packet']==m['packet'] and old['model']==sha(dest);return dest
    raw=packet.read_bytes();n=struct.unpack_from('<I',raw,8)[0]
    assert raw[:8]==b'MKQBv1\0\0';desc=__import__('json').loads(raw[12:12+n]);payload=memoryview(raw)[12+n:]
    d=bytearray((PRIOR/'template.mka').read_bytes());h=struct.unpack_from('<32I',d)
    assert desc['mode']=='q4' and h[4:14]==(10,128,384,4,2,32,8224,1024,1,2) and digest(d[h[16]:])==TOKENIZER
    names=['model.embed_tokens.weight','model.norm.weight']
    for j in range(10):
        names.extend('model.layers.'+str(j)+'.'+s for s in
            ('input_layernorm.weight','self_attn.q_proj.weight','self_attn.k_proj.weight','self_attn.v_proj.weight',
             'self_attn.q_norm.weight','self_attn.k_norm.weight','self_attn.o_proj.weight','post_attention_layernorm.weight',
             'mlp.gate_proj.weight','mlp.up_proj.weight','mlp.down_proj.weight'))
    tensors={q['name']:q for q in desc['tensors']};assert tensors.keys()==set(names)
    for i,key in enumerate(names):
        t=tensors[key];at=h[15]+32*i;v=list(struct.unpack_from('<8I',d,at))
        b=payload[t['offset']:t['offset']+t['bytes']]
        assert len(b)==t['bytes']==v[6]+v[7]
        if len(t['shape'])==2:assert v[:2]==t['shape'] and v[2]==t.get('bits',4)
        else:assert v[1]==t['shape'][0] and v[2]==32
        d[v[4]:v[4]+v[6]]=b[:v[6]]
        if v[7]:d[v[5]:v[5]+v[7]]=b[v[6]:]
        v[3]=0;struct.pack_into('<8I',d,at,*v)
    struct.pack_into('<I',d,116,zlib.crc32(d[128:]));struct.pack_into('<I',d,124,zlib.crc32(d[:124]))
    atomic(dest,d);freeze(rc,dict(model=sha(dest),packet=m['packet'],template=sha(PRIOR/'template.mka'),master=m['master'],context=1024))
    return dest
