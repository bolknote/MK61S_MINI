"""Shared paths and the fixed protocol for the two-view experiment."""
from pathlib import Path
import sys

WORK = Path(__file__).resolve().parent
PRIOR = WORK.with_name('kon-tiki-q4-retest-20261123')
sys.path.append(str(PRIOR))
from paths import (ANGLES, BASE, GROUPS, REGS, TRAIN, SUITE, atomic, digest, enc,
                   freeze, jsonlines, packed, paths, read, rng, save, sha, signature)

REMOTE_WORK = Path('/home/sad') / WORK.name
RUN_SEEDS = (2611233101, 2611233102)
PANELS = {'validation': (160,128,128,96), 'closed': (320,256,256,192)}
def parent(rep):
    durable=WORK/'parents'/f's{rep}-pairs-192000'
    if (durable/'receipt.json').is_file():return durable
    return TRAIN/'runs'/f's{rep}-pairs'/'192000'
def receipt(rep):
    return read(PRIOR/'server-completion.json')['runs'][f's{rep}-pairs']['snapshots']['192000']
def protocol():
    return dict(version=1, parent='pairs-192000, independently for each replica', seeds=RUN_SEEDS,
                situations=1024, views=2, questions=2, batch=dict(natural=8,steps=2,chains=6,retention=4),
                panels=PANELS, angle_modes=ANGLES, q4_context=1024, direct_parse=False,
                output='first neural SPEC compiled by firmware', tests_per_task=64, passes=[1,2,4],
                lr_peak=1e-6, lr_end=3e-7, warmup=100, weight_decay=.001, clip=1., kl=.1,
                temperature=1.25, max_active_seconds=21600, gold='ROM X and all 15 registers',
                native_teacher='frozen pairs-192000, explicit gold steps; valid prefix, equal literal pools, ROM on same input bank',
                selection='s1 validation chain loss <=3pp; maximize min(ordinary delta pp, applied delta pp), both questions of contrasts, earlier pass, direct',
                closed_threshold={'ordinary':10,'applied':13,'chain':-9},
                promotion='threshold on both replicas, paired family bootstrap, full-cycle safety review before device',
                history_words=read(PRIOR/'history.json')['word_hashes'], prior_panel_seal=sha(PRIOR/'seal.json'))
