#!/usr/bin/env python3
"""Offline decoder for MONITOR/1 logs; no board-side dependency."""
import argparse
import csv
import glob
import json
import math
from pathlib import Path

SYSTEM_METRICS = (
    "cpu_pct", "core_max_pct", "mem_used_pct", "bandwidth_pct",
    "mem_available_kib", "iowait_pct", "steal_pct", "self_cpu_pct", "self_rss_kib",
)


def nonnegative(text):
    if not text.isascii() or not text.isdecimal():
        raise ValueError("expected nonnegative integer")
    return int(text)


def statistic(text):
    fields = text.split(":")
    if len(fields) != 4:
        raise ValueError("expected count:mean:min:max")
    count = nonnegative(fields[0])
    if not count:
        if fields[1:] != ["NA"] * 3:
            raise ValueError("zero valid count requires NA")
        return {"valid": 0, "mean": None, "min": None, "max": None}
    values = [float(value) for value in fields[1:]]
    if not all(math.isfinite(value) and value >= 0 for value in values):
        raise ValueError("invalid statistic")
    mean, low, high = values
    if not low <= mean <= high:
        raise ValueError("invalid statistic range")
    return {"valid": count, "mean": mean, "min": low, "max": high}


def load_files(paths):
    records = {}
    malformed = []
    duplicates = 0
    metadata = []
    for name in paths:
        supported = False
        with Path(name).open(encoding="utf-8", errors="replace") as stream:
            for line_number, line in enumerate(stream, 1):
                if len(line) > 8192:
                    malformed.append({"file": str(name), "line": line_number, "error": "oversized line"})
                    continue
                line = line.rstrip("\r\n")
                if not line:
                    continue
                if line.startswith("#MONITOR,"):
                    supported = line.startswith("#MONITOR,1,")
                if line.startswith("#"):
                    metadata.append(line)
                    continue
                try:
                    if not supported:
                        raise ValueError("missing/unsupported MONITOR header")
                    fields = next(csv.reader([line], strict=True))
                    if len(fields) < 5 or fields[0] not in ("S", "P", "M", "E"):
                        raise ValueError("invalid record")
                    kind, session = fields[:2]
                    if not session:
                        raise ValueError("empty session")
                    seq, stamp = nonnegative(fields[2]), nonnegative(fields[3])
                    if kind == "S":
                        if len(fields) != 15:
                            raise ValueError("invalid S columns")
                        window, samples = nonnegative(fields[4]), nonnegative(fields[5])
                        metrics = dict(zip(SYSTEM_METRICS, map(statistic, fields[6:])))
                        if any(value["valid"] > samples for value in metrics.values()):
                            raise ValueError("valid count exceeds window samples")
                        payload = {"window_ms": window, "samples": samples, "metrics": metrics}
                    elif kind in ("P", "M"):
                        expected = 10 if kind == "P" else 9
                        if len(fields) != expected:
                            raise ValueError("invalid P/M columns")
                        target = nonnegative(fields[4])
                        if kind == "P":
                            payload = {"target": target, "pid": nonnegative(fields[5]), "start_ticks": nonnegative(fields[6]),
                                       "metrics": {"cpu_pct": statistic(fields[7]), "rss_kib": statistic(fields[8])}}
                        else:
                            payload = {"target": target, "metrics": dict(zip(
                                ("used_pct", "available_bytes", "total_bytes"), map(statistic, fields[5:8])))}
                        payload["group"] = nonnegative(fields[-1])
                    else:
                        payload = {"event": fields[4], "detail": fields[5:]}
                    record = {"kind": kind, "session": session, "seq": seq, "mono_ms": stamp, **payload}
                    key = (session, seq)
                    if key in records:
                        if records[key] != record:
                            raise ValueError("conflicting duplicate sequence")
                        duplicates += 1
                    else:
                        records[key] = record
                except (ValueError, csv.Error) as error:
                    malformed.append({"file": str(name), "line": line_number, "error": str(error)})
    ordered = sorted(records.values(), key=lambda row: (row["session"], row["seq"]))
    return ordered, malformed, duplicates, list(dict.fromkeys(metadata))


def summarize(records):
    sessions = {}
    system_groups = {(row["session"], row["seq"]) for row in records if row["kind"] == "S"}
    orphans = 0
    for row in records:
        session = sessions.setdefault(row["session"], {"records": 0, "system_samples": 0, "metrics": {}, "events": [], "sequence_gaps": []})
        session["records"] += 1
        previous = session.pop("_last", None)
        if previous is not None and row["seq"] > previous + 1:
            session["sequence_gaps"].append([previous + 1, row["seq"] - 1])
        session["_last"] = row["seq"]
        if row["kind"] == "S":
            session["system_samples"] += row["samples"]
            for name, value in row["metrics"].items():
                total = session["metrics"].setdefault(name, {"valid": 0, "weighted_sum": 0.0, "min": None, "max": None})
                if value["valid"]:
                    total["valid"] += value["valid"]
                    total["weighted_sum"] += value["mean"] * value["valid"]
                    total["min"] = value["min"] if total["min"] is None else min(total["min"], value["min"])
                    total["max"] = value["max"] if total["max"] is None else max(total["max"], value["max"])
        elif row["kind"] == "E":
            session["events"].append({key: row[key] for key in ("seq", "mono_ms", "event", "detail")})
        elif (row["session"], row["group"]) not in system_groups:
            orphans += 1
    for session in sessions.values():
        session.pop("_last", None)
        for value in session["metrics"].values():
            weighted = value.pop("weighted_sum")
            value["mean"] = weighted / value["valid"] if value["valid"] else None
    return {"sessions": sessions, "orphan_group_records": orphans,
            "note": "Threshold events are observations, not root-cause diagnoses; sequence gaps can result from rotation, missing files, or queue loss."}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", nargs="+", help="log files or quoted glob patterns")
    parser.add_argument("--records", action="store_true", help="also include decoded S/P/M/E records")
    arguments = parser.parse_args()
    paths = sorted({match for pattern in arguments.logs for match in glob.glob(pattern)})
    if not paths:
        parser.error("no log files matched")
    records, errors, duplicates, metadata = load_files(paths)
    result = {**summarize(records), "malformed": errors, "duplicates": duplicates, "metadata": metadata}
    if arguments.records:
        result["records"] = records
    print(json.dumps(result, ensure_ascii=False, indent=2, allow_nan=False))
    return 2 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())
