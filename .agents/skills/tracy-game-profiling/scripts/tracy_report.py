#!/usr/bin/env python3
"""Answer performance questions from an exported Tracy capture.

Works on the directory `tracy_extract.py` produces (or on any directory holding
`events.csv.gz` from `tracy-csvexport -u -p`). Stdlib only.

Subcommands, roughly in the order you want them:

    summary                 per-zone totals, sorted by cost
    frames                  frame-time distribution and the worst frames
    spikes [n]              for the worst n frames, the zones that filled them
    timeline [bucket_s]     main-thread breakdown over time, to find regimes
    region T0 T1            zone breakdown inside a time window
    window T0 [WIDTH]       every main-thread zone overlapping a window
    threads [bucket_s]      per-thread busy coverage, to spot saturation
    plots NAME[,NAME...]    plot series over time (min/mean/max per bucket)

Common options: --dir, --thread N (main thread, default: detected),
--frame-zone NAME.

Reading tips live in ../references/analyzing-captures.md.
"""

from __future__ import annotations

import argparse
import collections
import csv
import gzip
import pickle
import statistics
import sys
from pathlib import Path

CACHE_VERSION = 3


# --------------------------------------------------------------------------- #
# Loading
# --------------------------------------------------------------------------- #
class Capture:
    """Zone events and plot samples from one exported capture."""

    def __init__(self, directory: Path):
        self.directory = directory
        self.names: list[str] = []
        self.starts = []
        self.durs = []
        self.threads = []
        self.plots: dict[str, list[tuple[int, float]]] = {}
        cache = directory / f"events.v{CACHE_VERSION}.pkl.gz"
        if cache.exists():
            self._load(cache)
        else:
            self._read_csv(directory / "events.csv.gz")
            self._save(cache)
        self.name_of = dict(enumerate(self.names))
        self.by_name: dict[str, list[int]] = collections.defaultdict(list)
        for index, nid in enumerate(self.name_ids):
            self.by_name[self.names[nid]].append(index)

    # `tracy-csvexport -u` columns:
    #   name, src_file, src_line, ns_since_start, exec_time_ns, thread, value
    # ZoneText is appended as EXTRA fields after column 6, unquoted, so rows
    # are NOT fixed width; only the first six fields are positional.
    def _read_csv(self, path: Path) -> None:
        name_ids: list[int] = []
        ids: dict[str, int] = {}
        starts: list[int] = []
        durs: list[int] = []
        threads: list[int] = []
        plots: dict[str, list[tuple[int, float]]] = collections.defaultdict(list)
        with gzip.open(path, "rt", newline="") as handle:
            reader = csv.reader(handle)
            header = next(reader, None)
            if header is None:
                raise SystemExit(f"empty export: {path}")
            for row in reader:
                if len(row) < 6:
                    continue
                name, _src, _line, ts, dur, thread = row[:6]
                if not thread:
                    # Plot sample: value is the last field.
                    if row[-1]:
                        try:
                            plots[name].append((int(ts), float(row[-1])))
                        except ValueError:
                            pass
                    continue
                nid = ids.get(name)
                if nid is None:
                    nid = len(ids)
                    ids[name] = nid
                name_ids.append(nid)
                starts.append(int(ts))
                durs.append(int(dur))
                threads.append(int(thread))
        self.names = [None] * len(ids)  # type: ignore[list-item]
        for name, nid in ids.items():
            self.names[nid] = name
        self.name_ids = name_ids
        self.starts = starts
        self.durs = durs
        self.threads = threads
        self.plots = dict(plots)

    def _save(self, path: Path) -> None:
        with gzip.open(path, "wb", compresslevel=1) as handle:
            pickle.dump(
                {
                    "names": self.names,
                    "name_ids": self.name_ids,
                    "starts": self.starts,
                    "durs": self.durs,
                    "threads": self.threads,
                    "plots": self.plots,
                },
                handle,
                protocol=4,
            )

    def _load(self, path: Path) -> None:
        with gzip.open(path, "rb") as handle:
            data = pickle.load(handle)
        self.names = data["names"]
        self.name_ids = data["name_ids"]
        self.starts = data["starts"]
        self.durs = data["durs"]
        self.threads = data["threads"]
        self.plots = data["plots"]

    # ------------------------------------------------------------------ #

    def detect_main_thread(self) -> int:
        """Thread that draws the frame markers, else the busiest one."""
        counts = collections.Counter(self.threads)
        frame_threads = collections.Counter()
        for index, nid in enumerate(self.name_ids):
            if self.names[nid].startswith("Frame/"):
                frame_threads[self.threads[index]] += 1
        if frame_threads:
            return max(frame_threads.items(), key=lambda kv: (kv[1], counts[kv[0]]))[0]
        return counts.most_common(1)[0][0]

    # Frame-level zones run once per frame. Which one is the boundary matters
    # for spike analysis, so prefer the phase that opens the loop by name and
    # fall back to the dominant phase.
    FRAME_OPENERS = (
        "Frame/Game update",
        "Frame/Update",
        "Frame/Begin",
        "Frame/Start",
        "Frame/Frame",
        "Frame",
    )

    def detect_frame_zone(self, main_thread: int) -> str:
        """The frame-level zone to measure frames against.

        Pass --frame-zone when the naming does not match FRAME_OPENERS; the
        chosen name is always printed so a wrong guess is visible.
        """
        counts = collections.Counter()
        totals = collections.Counter()
        for index, nid in enumerate(self.name_ids):
            if self.threads[index] == main_thread:
                name = self.names[nid]
                counts[name] += 1
                totals[name] += self.durs[index]
        if not counts:
            raise SystemExit("no events on the main thread")
        for opener in self.FRAME_OPENERS:
            if opener in counts:
                return opener
        named = [(n, c) for n, c in counts.items() if n.startswith("Frame/")]
        if named:
            return max(named, key=lambda nc: (totals[nc[0]], nc[1]))[0]
        return counts.most_common(1)[0][0]

    def span(self) -> tuple[int, int]:
        return min(self.starts), max(s + d for s, d in zip(self.starts, self.durs))

    def frames(self, main_thread: int, frame_zone: str) -> list[int]:
        """Start timestamps of the chosen once-per-frame zone."""
        starts = [
            self.starts[i]
            for i in self.by_name.get(frame_zone, [])
            if self.threads[i] == main_thread
        ]
        starts.sort()
        return starts

    def totals(self, only_thread: int | None = None) -> collections.Counter:
        total = collections.Counter()
        for index, nid in enumerate(self.name_ids):
            if only_thread is not None and self.threads[index] != only_thread:
                continue
            total[self.names[nid]] += self.durs[index]
        return total


# --------------------------------------------------------------------------- #
# Formatting helpers
# --------------------------------------------------------------------------- #
def fmt_ms(ns: float) -> str:
    return f"{ns / 1e6:.3f}"


def table(rows: list[list[str]], header: list[str]) -> None:
    widths = [len(h) for h in header]
    for row in rows:
        for i, cell in enumerate(row):
            widths[i] = max(widths[i], len(cell))
    print("  ".join(h.ljust(widths[i]) for i, h in enumerate(header)))
    for row in rows:
        print("  ".join(cell.ljust(widths[i]) for i, cell in enumerate(row)))


def zone_rows(capture: Capture, totals: collections.Counter,
              counts: collections.Counter, wall_ns: float,
              limit: int | None = None) -> list[list[str]]:
    rows = []
    for name, total in totals.most_common():
        count = counts[name]
        rows.append([
            name,
            f"{total / 1e9:.2f}",
            f"{100.0 * total / wall_ns:.1f}" if wall_ns else "-",
            str(count),
            fmt_ms(total / max(1, count)),
            fmt_ms(max(
                (capture.durs[i] for i in capture.by_name.get(name, [])),
                default=0,
            )),
        ])
        if limit and len(rows) >= limit:
            break
    return rows


ZONE_HEADER = ["zone", "total_s", "%wall", "n", "mean_ms", "max_ms"]


# --------------------------------------------------------------------------- #
# Subcommands
# --------------------------------------------------------------------------- #
def cmd_summary(capture: Capture, args) -> None:
    wall_ns = capture.span()[1] - capture.span()[0]
    main = args.thread if args.thread is not None else capture.detect_main_thread()
    print(f"capture span {wall_ns / 1e9:.1f}s, "
          f"{len(capture.starts)} events, {len(capture.names)} zones, "
          f"{len(capture.plots)} plots")
    print(f"detected main thread {main} "
          f"(override with --thread)\n")
    totals = capture.totals()
    counts = collections.Counter()
    for nid in capture.name_ids:
        counts[capture.names[nid]] += 1
    print("== all threads, sorted by total time "
          "(a worker zone can exceed 100% of wall) ==")
    table(zone_rows(capture, totals, counts, wall_ns, args.limit), ZONE_HEADER)
    print("\n== main thread only ==")
    main_totals = capture.totals(only_thread=main)
    table(zone_rows(capture, main_totals, counts, wall_ns, args.limit),
          ZONE_HEADER)


def frame_table(capture: Capture, main: int, frame_zone: str):
    starts = capture.frames(main, frame_zone)
    if len(starts) < 2:
        raise SystemExit(
            f"frame zone {frame_zone!r} has {len(starts)} occurrences on "
            f"thread {main}; pass --frame-zone/--thread"
        )
    bounds = starts + [capture.span()[1]]
    import bisect

    windows = [bounds[i + 1] - bounds[i] for i in range(len(starts))]
    per_frame = [collections.Counter() for _ in starts]
    for index, nid in enumerate(capture.name_ids):
        if capture.threads[index] != main:
            continue
        slot = bisect.bisect_right(bounds, capture.starts[index]) - 1
        if 0 <= slot < len(starts):
            per_frame[slot][capture.names[nid]] += capture.durs[index]
    return starts, windows, per_frame


def cmd_frames(capture: Capture, args) -> None:
    main = args.thread if args.thread is not None else capture.detect_main_thread()
    frame_zone = args.frame_zone or capture.detect_frame_zone(main)
    starts, windows, per_frame = frame_table(capture, main, frame_zone)
    ordered = sorted(windows)
    pct = lambda q: ordered[min(len(ordered) - 1, int(q * len(ordered)))]  # noqa: E731
    print(f"frames={len(windows)} frame_zone={frame_zone} main_thread={main}")
    print(f"mean={fmt_ms(statistics.fmean(windows))}ms "
          f"median={fmt_ms(pct(.5))}ms p90={fmt_ms(pct(.9))}ms "
          f"p99={fmt_ms(pct(.99))}ms max={fmt_ms(ordered[-1])}ms")
    print("\nworst frames by window (time to the next frame start):\n")
    top = sorted(range(len(windows)), key=lambda i: -windows[i])[:args.limit]
    rows = []
    for i in top:
        work = sum(v for k, v in per_frame[i].items() if k.startswith("Frame/"))
        rows.append([
            str(i),
            f"{starts[i] / 1e9:.2f}",
            fmt_ms(windows[i]),
            fmt_ms(work),
            f"{100.0 * work / windows[i]:.0f}%",
        ])
    table(rows, ["frame", "start_s", "window_ms", "frame_zones_ms", "busy"])
    print("\nbusy < ~30% with a huge window means gameplay was not running "
          "(menu, alt-tab, swapped-out process), not a hitch.")


def cmd_spikes(capture: Capture, args) -> None:
    main = args.thread if args.thread is not None else capture.detect_main_thread()
    frame_zone = args.frame_zone or capture.detect_frame_zone(main)
    starts, windows, per_frame = frame_table(capture, main, frame_zone)
    top = sorted(range(len(windows)), key=lambda i: -windows[i])[:args.limit]
    for i in top:
        frame = per_frame[i]
        work = sum(v for k, v in frame.items() if k.startswith("Frame/"))
        print(f"\n=== frame {i}  start {starts[i] / 1e9:.2f}s  "
              f"window {fmt_ms(windows[i])}ms  frame zones {fmt_ms(work)}ms"
              f"{'   [idle gap]' if work < 0.3 * windows[i] else ''}")
        # Deepest useful list: children, not their own children, so the
        # percentages stay readable. Print the top 12 by duration.
        shown = 0
        for name, total in frame.most_common():
            print(f"  {fmt_ms(total):>10}ms  {name}")
            shown += 1
            if shown >= args.zones:
                break


def cmd_timeline(capture: Capture, args) -> None:
    main = args.thread if args.thread is not None else capture.detect_main_thread()
    bucket_ns = int(args.bucket * 1e9)
    buckets = collections.defaultdict(collections.Counter)
    for index, nid in enumerate(capture.name_ids):
        if capture.threads[index] != main:
            continue
        buckets[capture.starts[index] // bucket_ns][capture.names[nid]] += (
            capture.durs[index]
        )
    # Columns: frame-level zones in loop order, then the biggest remaining
    # ones, so a regime change is visible at a glance.
    frame_zones = sorted({n for n in capture.names if n.startswith("Frame/")})
    others = collections.Counter()
    for bucket in buckets.values():
        for name, total in bucket.items():
            others[name] += total
    # Keep the outermost zone of each nesting chain: a child whose total
    # matches a kept parent (within 2%) adds noise, not information.
    columns = list(frame_zones)
    kept_totals = [others[name] for name in columns]
    for name, total in others.most_common():
        if len(columns) >= args.columns:
            break
        if name in frame_zones:
            continue
        if any(abs(total - kept) <= 0.02 * max(total, kept)
               for kept in kept_totals):
            continue
        columns.append(name)
        kept_totals.append(total)
    span_per_bucket = args.bucket * 1e9
    print(f"main thread {main}, bucket {args.bucket:g}s, "
          f"ms per bucket (of {span_per_bucket / 1e6:.0f}ms)")
    header = ["t_s"] + [c.replace("Gameplay/", "G/").replace("Frame/", "F/")
                        for c in columns]
    rows = []
    for key in sorted(buckets):
        rows.append([f"{key * args.bucket:.0f}"] +
                    [fmt_ms(buckets[key][c]).split(".")[0] for c in columns])
    table(rows, header)


def cmd_region(capture: Capture, args) -> None:
    main = args.thread if args.thread is not None else capture.detect_main_thread()
    start = int(args.t0 * 1e9)
    end = int(args.t1 * 1e9)
    wall = end - start
    main_totals = collections.Counter()
    worker_totals = collections.Counter()
    counts = collections.Counter()
    for index, nid in enumerate(capture.name_ids):
        ts = capture.starts[index]
        if ts < start or ts >= end:
            continue
        name = capture.names[nid]
        counts[name] += 1
        if capture.threads[index] == main:
            main_totals[name] += capture.durs[index]
        else:
            worker_totals[name] += capture.durs[index]
    print(f"window {args.t0:g}s..{args.t1:g}s ({wall / 1e9:.1f}s), "
          f"main thread {main}")
    print("\n== main thread ==")
    table(zone_rows(capture, main_totals, counts, wall, args.limit), ZONE_HEADER)
    print("\n== workers (parallel: totals can exceed 100% of wall) ==")
    table(zone_rows(capture, worker_totals, counts, wall, args.limit), ZONE_HEADER)


def cmd_window(capture: Capture, args) -> None:
    main = args.thread if args.thread is not None else capture.detect_main_thread()
    start = int(args.t0 * 1e9)
    end = start + int(args.width * 1e9)
    rows = []
    for index, nid in enumerate(capture.name_ids):
        if capture.threads[index] != main:
            continue
        ts = capture.starts[index]
        if start <= ts < end:
            rows.append((ts, capture.names[nid], capture.durs[index]))
    rows.sort(key=lambda r: -r[2])
    print(f"main thread {main}, {args.width * 1e3:.0f}ms from {args.t0:g}s, "
          f"{len(rows)} zones, longest first")
    for ts, name, dur in rows[:args.zones]:
        print(f"  +{fmt_ms(ts - start):>9}ms  {fmt_ms(dur):>9}ms  {name}")


def cmd_threads(capture: Capture, args) -> None:
    bucket_ns = int(args.bucket * 1e9)
    coverage = collections.defaultdict(float)
    for index, nid in enumerate(capture.name_ids):
        start = capture.starts[index]
        end = start + capture.durs[index]
        second = start // bucket_ns
        while second * bucket_ns < end:
            low = max(start, second * bucket_ns)
            high = min(end, (second + 1) * bucket_ns)
            coverage[(capture.threads[index], second)] += (high - low) / 1e6
            second += 1
    threads = sorted({t for t, _ in coverage})
    seconds = sorted({s for _, s in coverage})
    if not threads or not seconds:
        raise SystemExit("no events")
    full = args.bucket * 1e3
    print(f"ms of zone span per {full:.0f}ms bucket; ~{full:.0f} means the "
          f"thread was busy or blocked the whole time")
    print("nested zones count more than once, so compare threads with each "
          "other rather than reading a main-thread value as utilisation")
    print("t_s  " + " ".join(f"{t:>5}" for t in threads))
    step = max(1, args.step)
    for second in range(seconds[0], seconds[-1] + 1, step):
        cells = []
        for thread in threads:
            total = sum(coverage.get((thread, s), 0.0)
                        for s in range(second, second + step))
            cells.append(f"{total / step:5.0f}")
        print(f"{second * args.bucket:4.0f} " + " ".join(cells))


def cmd_plots(capture: Capture, args) -> None:
    wanted = [name.strip() for name in args.names.split(",") if name.strip()]
    missing = [n for n in wanted if n not in capture.plots]
    for name in wanted:
        if name in missing:
            continue
        points = capture.plots[name]
        buckets = collections.defaultdict(list)
        for ts, value in points:
            buckets[int(ts / 1e9 / args.bucket)].append(value)
        print(f"=== {name}  ({len(points)} samples) ===")
        rows = []
        for key in sorted(buckets):
            values = buckets[key]
            rows.append([f"{key * args.bucket:.0f}", str(len(values)),
                         f"{min(values):.3f}", f"{statistics.fmean(values):.3f}",
                         f"{max(values):.3f}"])
        table(rows, ["t_s", "n", "min", "mean", "max"])
        print()
    if missing:
        print("not in this capture: " + ", ".join(missing), file=sys.stderr)
        print("half the value of a plot is the one that never appears: it "
              "means the subsystem did not run.", file=sys.stderr)


def cmd_zones(capture: Capture, args) -> None:
    for name in sorted(capture.names):
        print(name)


# --------------------------------------------------------------------------- #
def main() -> int:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--dir", type=Path, default=Path("."),
                        help="directory with the tracy_extract.py output")
    common.add_argument("--thread", type=int, help="main thread id")
    common.add_argument("--frame-zone", help="little zone that runs once per frame")
    common.add_argument("--limit", type=int, default=25)

    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    subs = parser.add_subparsers(dest="command", required=True)

    subs.add_parser("summary", parents=[common]).set_defaults(fn=cmd_summary)
    p = subs.add_parser("frames", parents=[common])
    p.set_defaults(fn=cmd_frames)
    p = subs.add_parser("spikes", parents=[common])
    p.add_argument("--zones", type=int, default=12)
    p.set_defaults(fn=cmd_spikes)
    p = subs.add_parser("timeline", parents=[common])
    p.add_argument("bucket", nargs="?", type=float, default=5.0)
    p.add_argument("--columns", type=int, default=10)
    p.set_defaults(fn=cmd_timeline)
    p = subs.add_parser("region", parents=[common])
    p.add_argument("t0", type=float)
    p.add_argument("t1", type=float)
    p.set_defaults(fn=cmd_region)
    p = subs.add_parser("window", parents=[common])
    p.add_argument("t0", type=float)
    p.add_argument("width", nargs="?", type=float, default=0.05)
    p.add_argument("--zones", type=int, default=20)
    p.set_defaults(fn=cmd_window)
    p = subs.add_parser("threads", parents=[common])
    p.add_argument("bucket", nargs="?", type=float, default=1.0)
    p.add_argument("--step", type=int, default=5)
    p.set_defaults(fn=cmd_threads)
    p = subs.add_parser("plots", parents=[common])
    p.add_argument("names")
    p.add_argument("bucket", nargs="?", type=float, default=10.0)
    p.set_defaults(fn=cmd_plots)
    subs.add_parser("zones", parents=[common]).set_defaults(fn=cmd_zones)

    args = parser.parse_args()
    events = args.dir / "events.csv.gz"
    if not events.exists():
        raise SystemExit(
            f"{events} not found: run tracy_extract.py on the capture first"
        )
    capture = Capture(args.dir)
    args.fn(capture, args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
