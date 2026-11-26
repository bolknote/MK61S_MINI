"""Matched Russian replay experiment, fixed before writing or grading new examples."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
CHAIN = HERE.with_name('kon-tiki-chain-recovery-20261125')
sys.path.append(str(CHAIN))
from recovery_settings import (ANGLES, BASE, GROUPS, HOURS, OLD, PANELS, PRIOR, REGS, SEEDS,
    SOURCE, STEP, SUITE, atomic, digest, enc, freeze, jsonlines, marks, model_path, packed,
    paths, read, rng, save, sha, signature, six)

ARMS = ('russian', 'both')
CONTROLS = ('plain', 'recover')
STRATA = ('plain_only', 'both_wrong')
LANGUAGE = ('applied', 'ordinary', 'role')
PER_CLASS = 6
SHARDS = 32
INTERVAL = 6144

def protocol():
    return dict(seeds=SEEDS, arms=ARMS, controls=CONTROLS, endpoints={
        str(r):{str(h):marks(r)[str(h)] for h in (6,*HOURS)} for r in (1,2)},
        start='same A06 float masters and fresh AdamW as historical matched plain/recover',
        exposure='absolute LR, KL teacher, 16-example base stream and fixed absolute steps identical to archived continuation',
        russian_slot=8, chain_slot_in_both=12, historical_chain_replay='exact November 25 sample at the same seed and absolute step',
        course=dict(author='DeepSeek',blind_solver='Qwen',checks=64,groups=LANGUAGE,strata=STRATA,
            per_stratum_per_shard=PER_CLASS,shards=SHARDS,activation_interval=INTERVAL,
            sampling='alternate verified plain18 correct / recover18 incorrect with both incorrect, separately per seed',
            composition='two examples per group in each stratum per shard, including at least one applied plain-only task A06 missed',
            novelty='new prose from training recipes only; normalize, forbid all old panel and training wordings'),
        panels=PANELS,native_q4=True,context=1024,first_only=True,direct_parse=False,
        checks=64,state_checked='X and all 15 registers',
        selection='Choose one common arm and hour among russian/both at 12/18/24 on validation only. At both seeds strictly gain total AND chain over plain at equal updates, and lose at most two percentage points in EACH of applied, ordinary and role. Rank eligible first, then worst total gain, worst chain gain, worst Russian group pp, earlier step, russian before both. If none qualify keep matched plain at diagnostic hour; no automatic promotion.',
        reporting='On one sealed 1024-task panel measure all four cells at the selected validation hour and fixed 24, pair by task, report gains/losses vs plain and A06, applied newly solved vs A06, parent lost chain recovery, family-cluster intervals and factorial interaction separately by seed.')

def archive_model(rep,arm,h=18):
    if arm=='six':return model_path(rep,'06')
    src=CHAIN/'models'/f's{rep}-{arm}-{h:02}.mka'
    assert arm in CONTROLS and sha(src)==read(src.with_suffix('.json'))['model']
    return src
