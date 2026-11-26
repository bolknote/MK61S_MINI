"""Fixed design of the matched recovery experiment."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
OLD = HERE.with_name('kon-tiki-semantic-24h-20261124')
sys.path.append(str(OLD))
from settings24 import (ANGLES, BASE, GROUPS, PANELS, PRIOR, REGS, SEEDS, STEP, SUITE,
                        atomic, digest, enc, freeze, jsonlines, packed, paths, read, rng,
                        save, sha, signature)

ARMS = ('plain', 'recover')
HOURS = (12, 18, 24)
POOL_SIZE = 384
FIRST_SHARD = 32
SOURCE = SUITE / 'translator-grounding-38632/course-80000.jsonl'

def model_path(rep, name):
    if name == 'parent':
        return PRIOR / 'models' / f's{rep}-pairs-192000.mka'
    return OLD / 'models' / f's{rep}-A-{name}.mka'

def six(rep):
    return OLD / 'runs' / f's{rep}-A' / 'h06'

def marks(rep):
    return read(OLD / 'runs' / f's{rep}-A' / 'hour-checkpoints.json')

def protocol():
    return dict(start='semantic A at 6 hours, separately for each seed', seeds=SEEDS,
        arms=ARMS, optimizer='matched fresh AdamW for both arms; inherited first and second moments unavailable',
        previous_control='uninterrupted A24 with its historical AdamW',
        exposure='same absolute step numbers, per-step schedule, original KD, clipping and seed; equal updates and examples',
        endpoints={f's{i}':{str(h):marks(i)[str(h)] for h in (6,*HOURS)} for i in (1,2)},
        replace='only first old chain slot (index 12 of 16) with a verified lost chain; second old chain remains',
        mining=dict(source='only original 80000 training archive', max_rows=POOL_SIZE, shard=FIRST_SHARD,
                    interval=4096, gold_and_parent=64, six_hour_max=63, unique_normalized=True),
        checks=64, registers='X and R0..RE', context=1024, quantization='native Q4', direct_parse=False,
        panels=PANELS, primary='First program only. Recover parent-correct/A06-wrong chains and retain A06-correct applied tasks, including newly gained ones.',
        selection='Choose ONE common target/control update on validation. Eligible if in both seeds: more recovered chains and positive net chains versus matched control, net applied versus A06 >= -3pp, and retained A06-correct applied versus control >= -3pp of the applied panel. Rank by worst between-seed net chain gain, then recovery, then applied retention, then earlier update. Fallback A06; show best comparison even if it fails.',
        closed='one sealed comparison after locking selection; also compare fixed 24h endpoints and historical A24. Report paired cluster intervals, individual gains/losses and denominators on both seeds.')
