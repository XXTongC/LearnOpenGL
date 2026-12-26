"""PROD-16 gates, based only on real input receipts and same-round B/C."""
import argparse
from pathlib import Path

from analyze import CASES, fields, input_rows, latency_delta, require, timeline, summarize, load


def check(root, cases=CASES, every_round=False):
    programs = {}
    failed = []
    for case in cases:
        rows = []
        overlap_counts = []
        index_counts = []
        for r in range(1, 7):
            end = None
            for variant in "BC" if r % 2 else "CB":
                work = root / "input" / f"{case}-BC-{r}-{variant}"
                meta, log = load(work, case, variant, [1920, 1080], 721, programs, "input")
                require(not end or meta["start"] >= end, f"{work}: order")
                end = meta["end"]
                frames = timeline(work, log, variant, 721)
                events = input_rows(log, 721)[119:719]
                p95 = summarize([x[-2] for x in events])["p95"]
                rows.append(dict(round=r, variant=variant, callbackP95=p95))
                if case == "pressure":
                    indices = [
                        fields(line).get("indexNs")
                        for line in log.splitlines()
                        if line.startswith("PresentedFrame ")
                    ][120:720]
                    # Historical logs can still be used for the original latency test.
                    if any(indices):
                        require(all(indices), f"{work}: missing index interval")
                        hits = 0
                        for pair, frame in zip(indices, frames[120:720]):
                            start, finish = map(int, pair.split(","))
                            require(frame["worldEnd"] <= start < finish, f"{work}: index clock")
                            hits += max(start, frame["begin"]) < min(finish, frame["end"])
                        require((variant == "C") == bool(hits), f"{work}: unexpected index overlap")
                        if variant == "C":
                            index_counts.append(hits)
                if variant == "C":
                    overlap_counts.append(
                        sum(
                            max(a["begin"], b["world"]) < min(a["end"], b["worldEnd"])
                            for a, b in zip(frames[119:719], frames[120:720])
                        )
                    )
        if index_counts:
            print(case, "same-frame GT index and RT draw", index_counts)
        change, count = latency_delta(rows)
        print(
            case,
            "callback-to-swap P95 delta ms",
            round(change, 4),
            "within",
            count,
            "overlap",
            overlap_counts,
        )
        # T23 requires a steady non-wait overlap witness. Report runs
        # without one, even when the workload has a witness in another run.
        if min(overlap_counts) == 0:
            print(
                case,
                "rounds without a draw overlap:",
                [i for i, x in enumerate(overlap_counts, 1) if not x],
            )
        if change > 2 or not any(overlap_counts) or (every_round and not min(overlap_counts)):
            failed.append(case)
    require(not failed, f"latency or overlap failed: {failed}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("cases", nargs="*")
    parser.add_argument(
        "--every-round", action="store_true", help="Additionally require overlap in every run"
    )
    args = parser.parse_args()
    require(set(args.cases).issubset(CASES), "unknown workload")
    check(args.root, args.cases or CASES, args.every_round)
