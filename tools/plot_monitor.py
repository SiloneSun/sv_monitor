#!/usr/bin/env python3
"""Plot MONITOR/1 routine summaries and warning events on a development PC."""
import argparse
from collections import defaultdict
import math
from pathlib import Path
import re
import sys

from analyze import SYSTEM_METRICS, load_files


def input_files(path):
    path = Path(path).expanduser()
    if path.is_file():
        return [path]
    if path.is_dir():
        files = sorted(p for p in path.glob("monitor_*.log")
                       if re.fullmatch(r"monitor_(routine|warning)(\.\d+)?\.log", p.name))
        if files:
            return files
    raise ValueError("Expected a log file or a directory containing monitor_routine/monitor_warning logs")


def session_metadata(paths):
    """Keep target names and thresholds scoped to the #MONITOR session."""
    result = defaultdict(lambda: {"targets": {}, "pools": {}, "thresholds": {}, "boot": "unknown"})
    for path in paths:
        session = None
        with path.open(encoding="utf-8", errors="replace") as stream:
            for line in stream:
                if line.startswith("#MONITOR,1,"):
                    fields = dict(part.split("=", 1) for part in line.strip().split(",")[2:] if "=" in part)
                    session = fields.get("session")
                    if session:
                        result[session]["boot"] = fields.get("boot", "unknown")
                elif session and line.startswith(("#target,", "#pool,")):
                    parts = line.strip().split(",", 2)
                    try:
                        key = "targets" if parts[0] == "#target" else "pools"
                        result[session][key][int(parts[1])] = parts[2]
                    except (ValueError, IndexError):
                        continue
                elif session and line.startswith("#thresholds="):
                    try:
                        values = [float(v) for v in line.split("=", 1)[1].split(";", 1)[0].split(":")]
                        if len(values) == 5 and all(math.isfinite(v) and 0 < v <= 100 for v in values):
                            result[session]["thresholds"] = dict(zip(("cpu", "core", "mem", "mma", "bw"), values))
                    except ValueError:
                        continue
    return result


def numeric(text):
    try:
        value = float(text)
        return value if math.isfinite(value) and value >= 0 else math.nan
    except (ValueError, TypeError):
        return math.nan


def summary_series(rows, metric, origin, divisor=1):
    """Break lines over missing windows; NA remains NaN, never zero."""
    x, mean, low, high = [], [], [], []
    previous = None
    for row in sorted(rows, key=lambda r: (r["mono_ms"], r["seq"])):
        stamp = row["mono_ms"]
        window = row.get("window_ms", 0)
        # P/M inherit their S window in render_session; orphan groups are not connected.
        if previous is not None and (row.get("break_before") or not window or stamp - previous > max(1500, window * 1.5)):
            x.append(math.nan); mean.append(math.nan); low.append(math.nan); high.append(math.nan)
        stat = row["metrics"][metric]
        x.append((stamp - origin) / 60000)
        mean.append(stat["mean"] / divisor if stat["mean"] is not None else math.nan)
        low.append(stat["min"] / divisor if stat["min"] is not None else math.nan)
        high.append(stat["max"] / divisor if stat["max"] is not None else math.nan)
        previous = stamp
    return x, mean, low, high


def plot_summary(axis, rows, metric, origin, label, divisor=1):
    x, mean, low, high = summary_series(rows, metric, origin, divisor)
    if not any(math.isfinite(v) for v in mean):
        return False
    line, = axis.plot(x, mean, marker=".", markersize=3, linewidth=1, label=label)
    axis.fill_between(x, low, high, color=line.get_color(), alpha=0.14)
    return True


EVENT_COLORS = {"HIGH": "#d62728", "HOLD": "#ff7f0e", "RECOVER": "#2ca02c",
                "TARGET_LOST": "#8c1d40", "TARGET_RESTART": "#9467bd", "TARGET_RESTORED": "#17becf",
                "LOG_IO": "#000000"}


def render_session(rows, metadata, output):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    origin = min(row["mono_ms"] for row in rows)
    boundaries = [r["mono_ms"] for r in rows if r["kind"] == "E" and
                  r["event"] in ("READY", "TARGET_LOST", "TARGET_RESTART", "TARGET_RESTORED", "STOP")]
    summaries = []
    previous = None
    for row in sorted((r for r in rows if r["kind"] == "S"), key=lambda r: (r["mono_ms"], r["seq"])):
        r = dict(row)
        r["break_before"] = previous is not None and any(previous < t <= r["mono_ms"] for t in boundaries)
        summaries.append(r)
        previous = r["mono_ms"]
    contexts = [r for r in rows if r["kind"] == "E" and r["event"] == "CONTEXT" and len(r["detail"]) == 9]
    events = [r for r in rows if r["kind"] == "E" and r["event"] in EVENT_COLORS]
    session = rows[0]["session"]
    mode = "routine + warning" if summaries and (contexts or events) else "routine" if summaries else "warning / events only"
    fig, axes = plt.subplots(4, 2, figsize=(17, 15), sharex=True)
    axes = axes.ravel()
    panels = [("CPU utilization", "%"), ("Linux memory used", "%"), ("Process RSS", "MiB"),
              ("DDR bandwidth / MMA used", "%"), ("Monitor CPU", "%"), ("Monitor RSS", "MiB"),
              ("Linux available / MMA available", "MiB"), ("Warnings and lifecycle events", "event")]
    threshold_panels = {"cpu": 0, "core": 0, "mem": 1, "bw": 3, "mma": 3}
    group_windows = {r["seq"]: r["window_ms"] for r in summaries}
    group_breaks = {r["seq"]: r["break_before"] for r in summaries}
    process_groups, pool_groups = defaultdict(list), defaultdict(list)
    for row in rows:
        if row["kind"] not in ("P", "M"):
            continue
        r = dict(row, window_ms=group_windows.get(row["group"], 0), break_before=group_breaks.get(row["group"], True))
        key = (r["target"], r["pid"], r["start_ticks"]) if r["kind"] == "P" else r["target"]
        (process_groups if r["kind"] == "P" else pool_groups)[key].append(r)
    for metric, panel, label, divisor in [
            ("cpu_pct", 0, "System CPU", 1), ("core_max_pct", 0, "Busiest core", 1),
            ("mem_used_pct", 1, "Linux memory used", 1), ("bandwidth_pct", 3, "DDR bandwidth", 1),
            ("self_cpu_pct", 4, "Monitor CPU", 1), ("self_rss_kib", 5, "Monitor RSS", 1024),
            ("mem_available_kib", 6, "Linux available", 1024)]:
        plot_summary(axes[panel], summaries, metric, origin, label, divisor)
    for (target, pid, start), group in process_groups.items():
        name = metadata["targets"].get(target, "target" + str(target))
        label = "{} pid={} start={}".format(name, pid, start)
        plot_summary(axes[0], group, "cpu_pct", origin, label)
        plot_summary(axes[2], group, "rss_kib", origin, label, 1024)
    for target, group in pool_groups.items():
        name = metadata["pools"].get(target, "MMA" + str(target))
        plot_summary(axes[3], group, "used_pct", origin, name)
        plot_summary(axes[6], group, "available_bytes", origin, name + " available", 1024 * 1024)

    # Warning CONTEXT has instantaneous values, not mean/min/max. Use scatter only.
    for metric, panel, label, divisor in [
            ("cpu_pct", 0, "CPU snapshot", 1), ("core_max_pct", 0, "Core snapshot", 1),
            ("mem_used_pct", 1, "Memory snapshot", 1), ("bandwidth_pct", 3, "Bandwidth snapshot", 1),
            ("self_cpu_pct", 4, "Monitor CPU snapshot", 1), ("self_rss_kib", 5, "Monitor RSS snapshot", 1024),
            ("mem_available_kib", 6, "Available snapshot", 1024)]:
        index = SYSTEM_METRICS.index(metric)
        points = [((r["mono_ms"] - origin) / 60000, numeric(r["detail"][index]) / divisor) for r in contexts]
        points = [(x, y) for x, y in points if math.isfinite(y)]
        if points:
            axes[panel].scatter(*zip(*points), marker="x", s=30, label=label, zorder=5)
    target_snapshots = defaultdict(list)
    for r in rows:
        if r["kind"] == "E" and r["event"] == "TARGET_CONTEXT" and len(r["detail"]) == 4:
            target, pid, start, rss = r["detail"]
            value = numeric(rss)
            if math.isfinite(value):
                target_snapshots[(target, pid, start)].append(((r["mono_ms"] - origin) / 60000, value / 1024))
    for (target, pid, start), points in target_snapshots.items():
        name = metadata["targets"].get(int(target), "target" + target) if target.isdecimal() else target
        axes[2].scatter(*zip(*points), marker="x", label="{} pid={} snapshot".format(name, pid))
    for metric, value in metadata["thresholds"].items():
        axes[threshold_panels[metric]].axhline(value, linestyle="--", linewidth=0.8, alpha=0.65,
                                               label=metric + " threshold " + str(value))
    # HIGH/HOLD values also work without CONTEXT (e.g. partial warning export).
    lanes = sorted({r["event"] + (":" + r["detail"][0] if r["event"] in ("HIGH", "HOLD", "RECOVER") and r["detail"] else "")
                    for r in events})
    for lane_index, lane in enumerate(lanes):
        selected = [r for r in events if r["event"] + (":" + r["detail"][0] if r["event"] in ("HIGH", "HOLD", "RECOVER") and r["detail"] else "") == lane]
        color = EVENT_COLORS[selected[0]["event"]]
        xs = [(r["mono_ms"] - origin) / 60000 for r in selected]
        axes[7].scatter(xs, [lane_index] * len(xs), color=color, s=30)
        for r, x in zip(selected, xs):
            detail = r["detail"]
            if r["event"] in ("HIGH", "HOLD", "RECOVER") and len(detail) >= 5:
                metric, value, threshold, duration, peak = detail[:5]
                panel = 3 if metric.startswith("mma") else threshold_panels.get(metric)
                if panel is not None and math.isfinite(numeric(value)):
                    axes[panel].scatter([x], [numeric(value)], color=color, marker="D", s=22,
                                        label=lane if r is selected[0] else None, zorder=6)
            if r["event"] in ("TARGET_LOST", "TARGET_RESTART", "TARGET_RESTORED", "LOG_IO"):
                for axis in axes[:7]:
                    axis.axvline(x, color=color, linestyle=":", linewidth=0.7, alpha=0.5)
    axes[7].set_yticks(range(len(lanes)))
    axes[7].set_yticklabels(lanes)
    if not lanes:
        axes[7].text(0.5, 0.5, "No warning events in supplied files", transform=axes[7].transAxes, ha="center")
    for axis, (title, unit) in zip(axes, panels):
        axis.set_title(title, fontsize=11); axis.set_ylabel(unit); axis.grid(alpha=0.2)
        handles, labels = axis.get_legend_handles_labels()
        if handles:
            unique = dict(zip(labels, handles)); axis.legend(unique.values(), unique.keys(), fontsize=7, loc="best")
        if not axis.collections and axis is not axes[7]:
            axis.text(0.5, 0.5, "No valid data", transform=axis.transAxes, ha="center", color="gray")
        if axis is axes[4]:
            # Monitor overhead is often below 1%; a 0..100 axis hides fluctuations.
            axis.set_ylim(0, max(1.0, axis.get_ylim()[1] * 1.1))
        elif unit == "%":
            axis.set_ylim(0, 105)
    for axis in axes[-2:]:
        axis.set_xlabel("Minutes since first retained record in this session")
    fig.suptitle("prog_monitor | {} | {}".format(session, mode), fontsize=13)
    fig.text(0.5, 0.015, "Line: window mean; shaded band: min-max; x: warning snapshot; diamonds: threshold events.\n"
             "CPU uses whole-machine normalization. Missing data is not zero. Warning-only snapshots do not show continuous history.",
             ha="center", fontsize=9)
    fig.tight_layout(rect=(0, 0.045, 1, 0.97))
    fig.savefig(output, dpi=150)
    plt.close(fig)
    return mode


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log_path", help="routine log, warning log, or directory containing rotated logs")
    parser.add_argument("-o", "--output-dir", help="output directory (default: monitor_charts beside input)")
    args = parser.parse_args()
    try:
        paths = input_files(args.log_path)
        rows, errors, duplicates, _ = load_files(paths)
        if not rows:
            raise ValueError("No valid MONITOR/1 data records found")
        metadata = session_metadata(paths)
        root = Path(args.log_path).expanduser()
        output = Path(args.output_dir).expanduser() if args.output_dir else (root if root.is_dir() else root.parent) / "monitor_charts"
        output.mkdir(parents=True, exist_ok=True)
        sessions = defaultdict(list)
        for row in rows:
            sessions[row["session"]].append(row)
        for index, (session, group) in enumerate(sorted(sessions.items()), 1):
            safe = re.sub(r"[^a-zA-Z0-9_-]", "_", session)[:100]
            has_summary = any(r["kind"] == "S" for r in group)
            has_warning = any(r["kind"] == "E" and r["event"] in EVENT_COLORS for r in group)
            suffix = "combined" if has_summary and has_warning else "routine" if has_summary else "events"
            path = output / ("monitor_{:03d}_{}_{}.png".format(index, safe, suffix))
            mode = render_session(group, metadata[session], path)
            print("{} [{}; {} records]".format(path, mode, len(group)))
        print("Input: {} files; duplicates: {}; malformed lines: {}".format(len(paths), duplicates, len(errors)))
        for error in errors[:10]:
            print("{}:{}: {}".format(error["file"], error["line"], error["error"]), file=sys.stderr)
        return 2 if errors else 0
    except ImportError:
        print("Install matplotlib on your PC: python3 -m pip install matplotlib", file=sys.stderr)
        return 1
    except (ValueError, OSError) as error:
        print("plot_monitor: {}".format(error), file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
