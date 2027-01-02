"""Join accepted scalar END counters with sparse per-layout buckets."""
import argparse
import collections
import re
from pathlib import Path

PRIMS = {0: "empty", 1: "points", 2: "lines", 5: "triangles", 6: "strip", 7: "fan", 8: "quads"}


def profile(path, race, frames=0):
    sites, attrs, hits = {}, collections.defaultdict(dict), collections.Counter()
    previous = start = None
    running = not race
    pending = collections.Counter()
    with path.open(encoding="utf-8", errors="replace") as lines:
        for line in lines:
            if line.startswith("telemetry=td_pilot phase=6 "):
                running = True
            if not line.startswith("telemetry=pb_"):
                continue
            d = dict(re.findall(r"(\w+)=(\w+)", line))
            event = d["telemetry"]
            if event == "pb_overflow":
                raise ValueError("incomplete site profile")
            if event == "pb_origin":
                sites[d["id"]] = d
            elif event == "pb_layout":
                attrs[d["id"]][int(d["attr"])] = d["format"]
            elif event == "pb_count":
                pending[d["id"]] += int(d["n"])
            elif event == "pb_routes":
                current = int(d["flips"]), int(d["scalar_draws"])
                if previous and sum(pending.values()) != current[1] - previous[1]:
                    raise ValueError(f"missing END records at {current}")
                if running and not start:
                    start = current
                elif start:
                    hits.update(pending)
                previous = current
                pending.clear()
                if frames and start and current[0] - start[0] >= frames:
                    break
    if not start or previous[0] <= start[0] or frames and previous[0]-start[0]!=frames:
        raise ValueError("missing interval")
    if previous[1]-start[1] != sum(hits.values()):
        raise ValueError("profile totals disagree")
    print("flips", start[0], previous[0], "scalar", sum(hits.values()))
    by_prim = collections.Counter()
    by_kind = collections.Counter()
    for key, count in hits.items():
        by_prim[PRIMS[int(sites[key]["prim"])]] += count
        by_kind[("empty", "indices", "inline", "immediate")[int(sites[key]["kind"])]] += count
    print("nonempty", sum(hits.values()) - by_kind["empty"])
    print(dict(by_prim))
    print(dict(by_kind))
    print("count primitive writer_hint first_header kind mode shader active_attributes")
    for key, count in hits.most_common():
        d = sites[key]
        fmt = ",".join(f"{i}={v}" for i, v in sorted(attrs[key].items()))
        print(count, PRIMS[int(d["prim"])], d["writer"], d["first"], d["kind"],
              d["mode"], d["shader"], fmt)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--race", action="store_true")
    parser.add_argument("--frames", type=int, default=0, help="exact multiple of 60 flips")
    args = parser.parse_args()
    profile(args.log, args.race, args.frames)
