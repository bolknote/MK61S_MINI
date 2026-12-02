#!/usr/bin/env python3
"""Decode the A/B/B/A APP records and optional matching resident WSP4 captures."""
import argparse
import json
from pathlib import Path
import struct

from fixtures import BANK_AGE_LIMITS, FRAMES, ORDER
from resident import checksum, verify_capture

PHASES = ("bank_us", "latch_us", "capture_us", "read_us", "decode_us", "prep_wait_us", "ready_wait_us", "queue_us")
V1_FIELDS = ("guest_frames", "guest_elapsed_us", "bank_changes", "finished", "samples", "unmatched", "errors",
          "prefetched", "early_latches", "early_ready", "busy_replies", "total_us", *PHASES,
          "queue_call_us", "early_read_us", "early_decode_us")
FIELDS = (*V1_FIELDS, "bank_age_limit", "two_frame_samples", "source_age_us", "source_max_us")
V1_RECORD = struct.Struct("<4sI" + "I" * len(V1_FIELDS) + "I")
RECORD = struct.Struct("<4sI" + "I" * len(FIELDS) + "I")


def decode_trace(data, completed=len(ORDER), compare_bank_age=False):
    layout, fields, tag = RECORD, FIELDS, b"WBG2"
    if not compare_bank_age and len(data) == V1_RECORD.size * len(ORDER):
        layout, fields, tag = V1_RECORD, V1_FIELDS, b"WBG1"
    if not 1 <= completed <= len(ORDER) or len(data) != layout.size * len(ORDER):
        raise ValueError("wrong TRACE.BIN length or run count")
    if any(data[completed * layout.size:]):
        raise ValueError("unexpected record after the current run")
    runs = []
    for index in range(1, completed + 1):
        name = "REPEAT" if compare_bank_age else ORDER[index - 1]
        raw = data[(index - 1) * layout.size:index * layout.size]
        magic, slot, *values, check = layout.unpack(raw)
        if magic != tag or slot != index or checksum(raw[:-4]) != check:
            raise ValueError(f"run {index}: missing or corrupt APP record")
        t = dict(zip(fields, values, strict=True))
        if layout is RECORD:
            limit = BANK_AGE_LIMITS[index - 1] if compare_bank_age else 1
            if (t["bank_age_limit"] != limit or t["two_frame_samples"] > t["prefetched"] or
                    (limit == 1 and t["two_frame_samples"]) or t["source_max_us"] > t["source_age_us"]):
                raise ValueError(f"run {index}: wrong bank history or impossible age count")
        guest, changes = t["guest_frames"], t["bank_changes"]
        if not (FRAMES - 5 <= guest <= FRAMES + 1 and t["finished"] == 1 and 0 < t["samples"] <= guest):
            raise ValueError(f"run {index}: incomplete guest or no visible Wide frames")
        if abs(t["guest_elapsed_us"] - guest * 20480) > guest * 20480 * 0.02:
            raise ValueError(f"run {index}: guest cadence outside 2%")
        if (name == "ALTERN" and abs(guest - 1 - changes) > 1 or
                name == "REPEAT" and abs(changes - guest / 2) > 5):
            raise ValueError(f"run {index}: wrong screen-bank cadence")
        if (t["errors"] or t["unmatched"] or sum(t[k] for k in PHASES) != t["total_us"] or
                t["queue_call_us"] > t["queue_us"] or not t["total_us"]):
            raise ValueError(f"run {index}: inconsistent first-strip timings")
        runs.append(t)
    return runs


def summarize(runs, compare_bank_age=False):
    result = {}
    labels = tuple(f"REPEAT age {n}" for n in BANK_AGE_LIMITS) if compare_bank_age else ORDER
    for name in dict.fromkeys(labels):
        pair = [r for fixture, r in zip(labels, runs, strict=True) if fixture == name]
        count = sum(r["samples"] for r in pair)
        result[name] = {k: round(sum(r[k] for r in pair) / count, 2)
                        for k in ("total_us", *PHASES, "queue_call_us", "early_read_us", "early_decode_us")}
        result[name]["samples"] = count
        if compare_bank_age:
            result[name]["two_frame_samples"] = sum(r["two_frame_samples"] for r in pair)
            result[name]["source_age_us"] = round(sum(r["source_age_us"] for r in pair) / count, 2)
            result[name]["source_max_us"] = max(r["source_max_us"] for r in pair)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--captures", type=Path, help="directory with 1..4-base.json and 1..4-packet.bin")
    parser.add_argument("--compare-bank-age", action="store_true", help="four REPEAT runs, bank ages 1/2/2/1")
    args = parser.parse_args()
    runs = decode_trace(args.trace.read_bytes(), compare_bank_age=args.compare_bank_age)
    output = {"runs": runs, "mean_us": summarize(runs, args.compare_bank_age)}
    if args.captures:
        output["lcd_m3"] = [verify_capture((args.captures / f"{n}-packet.bin").read_bytes(),
                            json.loads((args.captures / f"{n}-base.json").read_text())) for n in range(1, 5)]
    print(json.dumps(output, indent=2))


if __name__ == "__main__":
    main()
