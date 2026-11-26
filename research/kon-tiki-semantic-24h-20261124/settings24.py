"""Paths and the preregistered exposure, selection and evaluation rules."""
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
STEP = HERE.with_name('kon-tiki-step-distill-20261123')
PRIOR = HERE.with_name('kon-tiki-q4-retest-20261123')
sys.path.extend([str(STEP), str(PRIOR)])
from paths import (ANGLES, BASE, GROUPS, REGS, SUITE, atomic, digest, enc, freeze,
                   jsonlines, packed, paths, read, rng, save, sha, signature)

HOURS = (1, 3, 6, 12, 18, 24)
SEEDS = (2611242401, 2611242402)
ARMS = ('A', 'B')
PANELS = {'validation': (160,128,128,96), 'closed': (320,256,256,192)}
SHARDS = 16
BINDINGS = 8
def protocol():
    return dict(parents='pairs-192000 for the corresponding seed', hours=HOURS,
                active_training_seconds=86400, seeds=SEEDS, arms=ARMS, context=1024,
                checks=64, direct_parse=False, first_program=True, panels=PANELS,
                train_shapes=96, shards=SHARDS, bindings_per_shape_and_shard=BINDINGS,
                arms_differ_only_in='target position weight on meaningful operator/operand choices (3 vs 1), normalized per example',
                hourly_sampling='both arms checkpoint at identical updates, when both reach each active-time milestone; step 0 competes in selection',
                diagnostics='64 fixed training questions; never a stop condition',
                selection='per arm one common hour across seeds, using only validation. Require positive gains on ordinary and applied for each seed; chain loss at most 3 percentage points. Maximize the worst target gain in percentage points. Step zero wins when none eligible.',
                closed_threshold={'ordinary':10,'applied':13,'chain':-9},
                learning_rate={'peak':1e-6,'floor':3e-7,'warmup_updates':100,'cosine_updates':70000},
                batch=16, microbatch=4, retention='ordinary archive, ROM-verified previous successes including chains, old teacher-written Russian tasks',
                training_mix='8 expanded, 2 previously reviewed natural, 2 ordinary archive, 2 verified chain and 2 verified other successes; 2 of 8 expanded shift to freshly teacher-reviewed Russian after update 8192',
                continuation='save optimizer at 24h and preserve validation trends at 12/18/24; keep closed items outside training')

