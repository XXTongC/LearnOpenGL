"""Cross-check frame-paced T23Input with messages sent independently of GT."""
import sys
from math import ceil
from pathlib import Path

from analyze import CASES, fields, input_rows, load, require, save, timeline


def check(root):
    programs, rows = {}, []
    for case in CASES:
        for variant in "BC":
            work = root / "arrival" / f"{case}-BC-1-{variant}"
            meta, log = load(work, case, variant, [1920, 1080], 721, programs, "arrival")
            frames = timeline(work, log, variant, 721)
            overlaps = {
                i
                for i, (a, b) in enumerate(zip(frames[119:719], frames[120:720]), 121)
                if max(a["begin"], b["world"]) < min(a["end"], b["worldEnd"])
            }
            events = {f: (sample, swap) for f, _, sample, swap, *_ in input_rows(log, 721)}
            posts = meta["posts"]
            seen = set()
            start, end = events[120][0], events[720][0]
            steady = {i for i, t in enumerate(posts) if start <= t < end}
            for line in log.splitlines():
                if not line.startswith("T23Arrival "):
                    continue
                v = fields(line)
                i, f, cb = (int(v[k]) for k in ("seq", "id", "callback"))
                if i not in steady:
                    continue
                sample, swap = events[f]
                require(i not in seen and posts[i] <= cb <= sample < swap, f"{work}: bad message {i}")
                seen.add(i)
                rows.append(
                    dict(
                        case=case,
                        variant=variant,
                        seq=i,
                        frame=f,
                        overlap=f in overlaps,
                        dispatchMs=(cb - posts[i]) / 1e6,
                        totalMs=(swap - posts[i]) / 1e6,
                    )
                )
            require(len(steady) >= 30 and steady == seen, f"{work}: messages {len(seen)}/{len(steady)}")
            data = rows[-len(seen) :]
            print(
                case,
                variant,
                len(data),
                "overlaps",
                len(overlaps),
                "dispatch / post-to-swap P95 ms",
                *(
                    round(sorted(r[k] for r in data)[ceil(len(data) * 0.95) - 1], 3)
                    for k in ("dispatchMs", "totalMs")
                ),
            )
    (root / "results").mkdir(exist_ok=True)
    save(root / "results" / "arrival.csv", rows)


if __name__ == "__main__":
    check(Path(sys.argv[1]))
