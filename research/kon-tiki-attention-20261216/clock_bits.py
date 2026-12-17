"""Decode the two GW2A-18C rPLLs directly from the packed frame bitmap."""
from collections import defaultdict
from importlib.resources import files
import json
import sys

from apycula import attrids, chipdb
from apycula.bslib import read_bitstream


def decode(db, bitmap, x0, step):
    # Each PLL spans four tiles. In particular SDIV straddles two of them.
    # A match on the bits in a single tile gives ambiguous divider values.
    values = db.rev_logicinfo('PLL')
    encodings = {attrids.pll_attrids[k]:defaultdict(set)
                 for k in ('IDIV','FDIV','ODIV','SDIV','INSEL')}
    for offset in range(4):
        x = x0+step*offset
        t = db.grid[45][x]
        for key,bits in db.shortval[getattr(t,'ttyp',t)].get('PLL',{}).items():
            if key[0]<=0 or any(key[1:]):
                continue
            field,value = values[key[0]]
            if field in encodings:
                encodings[field][value].update((x,r,c) for r,c in bits)
    result = {}
    for name in ('IDIV','FDIV','ODIV','SDIV','INSEL'):
        lookup = encodings[attrids.pll_attrids[name]]
        mask = set.union(*lookup.values())
        observed = {(x,r,c) for x,r,c in mask if bitmap[45,x][r][c]}
        result[name], = [v for v,bits in lookup.items() if bits==observed]
    return result


if __name__ == '__main__':
    db = chipdb.load_chipdb(files('apycula')/'GW2A-18C.msgpack.xz')
    bm = chipdb.tile_bitmap(db,read_bitstream(sys.argv[1])[0],empty=True)
    main,fast = decode(db,bm,55,-1),decode(db,bm,0,1)
    assert main==dict(IDIV=3,FDIV=12,ODIV=8,SDIV=2,INSEL=attrids.pll_attrvals['CLKIN1'])
    mhz = int(sys.argv[2]) if len(sys.argv)>2 else 240
    idiv,fbdiv = {240:(9,20),252:(3,28)}[mhz]
    assert fast==dict(IDIV=idiv,FDIV=fbdiv,ODIV=4,SDIV=4,INSEL=attrids.pll_attrvals['CLKIN1'])
    print(json.dumps(dict(core=main,dsp=fast),sort_keys=True))
