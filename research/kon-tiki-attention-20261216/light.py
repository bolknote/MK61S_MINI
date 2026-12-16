"""Fit the faster matrix path without changing the existing RMS datapath."""
import argparse
from pathlib import Path
from banks import memory
from build_host import one
from retire import prepare


def build(root):
    source=root/'chain'
    tmp=root/'light-banks'
    memory(source,tmp)
    target=root/'light'
    prepare(tmp,target)
    text=(root/'flags/model.v').read_text()
    start=text.index('    // Q, K, V read the same normalized 128 values.')
    stop=text.index('    wire begin_matrix_scale =')
    p=target/'model.v'
    s=one(p.read_text(),'    wire begin_matrix_scale =',text[start:stop]+'    wire begin_matrix_scale =')
    for label in ('3,9:','W3A3_MATRIX: if (trit_matrix)'):
        s=one(s,label+' state <= state_bit(QUANT_MAX_READ);',
                label+' state <= state_bit(reuse_input ? MATRIX_WORD : QUANT_MAX_READ);')
    p.write_text(s)


if __name__=='__main__':
    parser=argparse.ArgumentParser()
    parser.add_argument('build',type=Path)
    build(parser.parse_args().build.resolve())
