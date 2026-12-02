#!/usr/bin/env python3
"""Decode the A/B/B/A APP records and optional matching resident WSP4 captures."""
import argparse
import json
from pathlib import Path
import struct

from fixtures import FRAMES, ORDER
from resident import checksum, verify_capture

PHASES = ("bank_us", "latch_us", "capture_us", "read_us", "decode_us", "prep_wait_us", "ready_wait_us", "queue_us")
FIELDS = ("guest_frames", "guest_elapsed_us", "bank_changes", "finished", "samples", "unmatched", "errors",
          "prefetched", "early_latches", "early_ready", "busy_replies", "total_us", *PHASES,
          "queue_call_us", "early_read_us", "early_decode_us")
RECORD = struct.Struct("<4sI" + "I" * len(FIELDS) + "I")


def decode_trace(data, completed=len(ORDER)):
    if not 1 <= completed <= len(ORDER) or len(data) != RECORD.size * len(ORDER):
        raise ValueError("wrong TRACE.BIN length or run count")
    if any(data[completed * RECORD.size:]):
        raise ValueError("unexpected record after the current run")
    runs = []
    for index, name in enumerate(ORDER[:completed], 1):
        raw = data[(index - 1) * RECORD.size:index * RECORD.size]
        magic, slot, *values, check = RECORD.unpack(raw)
        if magic != b"WBG1" or slot != index or checksum(raw[:-4]) != check:
            raise ValueError(f"run {index}: missing or corrupt APP record")
        t = dict(zip(FIELDS, values, strict=True))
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


def summarize(runs):
    result = {}
    for name in dict.fromkeys(ORDER):
        pair = [r for fixture, r in zip(ORDER, runs, strict=True) if fixture == name]
        count = sum(r["samples"] for r in pair)
        result[name] = {k: round(sum(r[k] for r in pair) / count, 2)
                        for k in ("total_us", *PHASES, "queue_call_us", "early_read_us", "early_decode_us")}
        result[name]["samples"] = count
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--captures", type=Path, help="directory with 1..4-base.json and 1..4-packet.bin")
    args = parser.parse_args()
    runs = decode_trace(args.trace.read_bytes())
    output = {"runs": runs, "mean_us": summarize(runs)}
    if args.captures:
        output["lcd_m3"] = [verify_capture((args.captures / f"{n}-packet.bin").read_bytes(),
                            json.loads((args.captures / f"{n}-base.json").read_text())) for n in range(1, 5)]
    print(json.dumps(output, indent=2))


if __name__ == "__main__":
    main()
