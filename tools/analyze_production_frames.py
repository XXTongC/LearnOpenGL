"""Audit production replay logs and compare six matched runs, using swap returns."""
import argparse
import csv
import hashlib
import re
import statistics as st
from pathlib import Path

CASES = ("editor", "solar-follow", "shadows", "pressure")
MODES = ("single", "threaded")
METRICS = ("fps", "p50", "p95", "p99")


def require(value, message):
    if not value:
        raise ValueError(message)


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def summarize(ms):
    require(len(ms) == 600 and min(ms) > 0, "missing or invalid frame intervals")
    ordered = sorted(ms)
    return dict(fps=1000 / st.mean(ms), p50=ordered[299], p95=ordered[569], p99=ordered[593])


def check_run(work, case, mode):
    log = (work / "out.log").read_text(errors="replace")
    require(not (work / "err.log").stat().st_size, f"{work}: standard error")
    fixture = "solar-follow" if case == "shadows" else case
    require(f"requested={mode} effective={mode} sampling=exact trace=off" in log
            and f"fixture={fixture}" in log, f"{work}: identity")
    peak = 1 if mode == "single" else 2
    require(f"ProductionSummary published=721 collected=721 swapped=721 outstanding=0 rejected=0 peak={peak} skipped=0" in log,
            f"{work}: incomplete retirement or incorrect peak")
    hashes = {}
    for point in ("first", "last"):
        image = work / "out" / f"production-{point}.ppm"
        with image.open("rb") as f:
            require(f.readline().strip() == b"P6", f"{image}: format")
            width, height = map(int, f.readline().split())
            require(f.readline().strip() == b"255" and image.stat().st_size == f.tell() + width * height * 3,
                    f"{image}: truncated capture")
        hashes[point] = digest(image)
        hashes[point + "Size"] = f"{width}x{height}"
    if case in ("editor", "pressure"):
        content = work / "out" / "frame-baseline-replay.csv"
        hashes["replay"] = digest(content)
        with content.open(encoding="utf-8-sig") as f:
            replay = list(csv.DictReader(f))
        require(len(replay) == 721 and "FrameReplay complete=721 " in log, f"{work}: replay length")
        for i, row in enumerate(replay, 1):
            require(int(row["frameId"]) == i and int(row["tick"]) == i-1, f"{work}: replay sequence")
            row_load = tuple(int(row[key]) for key in ("nodes", "animated", "opaqueDraws", "visibleEffects", "cameraRejected"))
            expected = (128, 1, 128, 0, 0) if case == "editor" else (4096, 256, 4096, 4, 0)
            require(row_load == expected, f"{work}: workload at {i}")
        if case == "editor":
            require(int(replay[-1]["dragCommits"]) == 12, f"{work}: missing drags")
    else:
        require("belt=1200 " in log and f"seed=2468 beltShadows={int(case == 'shadows')}" in log
                and "frame=55 action=follow-meteor" in log, f"{work}: solar workload")
    rows = [dict(re.findall(r"(\w+)=([^ ]+)", line)) for line in log.splitlines()
            if line.startswith("PresentedFrame ")]
    require(len(rows) == 721, f"{work}: wrong receipt count")
    # Older executables lack presentation telemetry. Keep their logs readable
    # for matched comparisons, but check the complete contract on new runs.
    paced = "pendingFences=" in log or any("fenceChecked" in row for row in rows)
    if paced:
        require("pendingFences=0" in log, f"{work}: leaked presentation fence")
    fixture_cast = re.search(r"^FrameFixture castShadow=([01]) meshes=(\d+)$", log, re.M)
    if paced and case in ("editor", "pressure"):
        require(fixture_cast and int(fixture_cast[2]) == (128 if case == "editor" else 4096),
                f"{work}: missing mesh shadow workload")
    overlaps = []
    swap = []
    previous_scene = None
    for i, row in enumerate(rows, 1):
        require(int(row["id"]) == i and int(row["passes"]) > 0 and row["ui"] == "1"
                and row["rejected"] == row["ownerRebinds"] == "0"
                and (row["owner"] == row["gt"]) == (mode == "single")
                and int(row["capture"]) == int(i in (1, 721)), f"{work}: bad receipt {i}")
        w0, w1 = map(int, row["worldNs"].split(","))
        r0, r1 = map(int, row["sceneNs"].split(","))
        swap.append(int(row["swapNs"]))
        require(w0 <= w1 <= r0 < r1 <= swap[-1], f"{work}: invalid timestamps at {i}")
        if paced:
            wait, call = int(row["presentWaitNs"]), int(row["swapCallNs"])
            require(int(row["fenceChecked"]) == int(i > 1) and min(wait, call) >= 0
                    and wait + call <= swap[-1] - r1, f"{work}: invalid presentation at {i}")
            if fixture_cast:
                require((int(row["pointDraws"]) > 0) == (fixture_cast[1] == "1"),
                        f"{work}: unexpected shadow draws at {i}")
        if 121 <= i <= 720:
            prev0, prev1 = previous_scene
            overlaps.append(max(0, min(prev1, w1) - max(prev0, w0)))
        previous_scene = r0, r1
    count = sum(t > 0 for t in overlaps)
    require(not count if mode == "single" else count > 0, f"{work}: unexpected overlap {count}")
    ms = [(swap[j] - swap[j-1]) / 1e6 for j in range(120, 720)]
    return dict(**summarize(ms), overlapFrames=count, overlapMs=sum(overlaps)/1e6), hashes, ms


def paired(runs, case, metric):
    changes = [(runs[case, r, "threaded"][metric]/runs[case, r, "single"][metric]-1)*100
               for r in range(1, 7)]
    return st.median(changes), sum(x > 0 if metric == "fps" else x < 0 for x in changes)


def analyze(directory, cases=CASES):
    order = (directory / "done.txt").read_text().splitlines()
    expected = [f"{case}-{r}-{m}" for r in range(1, 7) for case in cases
                for m in (MODES if r % 2 else MODES[::-1])]
    require([x.split()[0] for x in order] == expected, "missing, repeated or unordered runs")
    runs, hashes, frames = {}, {}, {}
    resolutions = set()
    for case in cases:
        for r in range(1, 7):
            for mode in MODES:
                key = case, r, mode
                runs[key], hashes[key], frames[key] = check_run(directory / f"{case}-{r}-{mode}", case, mode)
                resolutions.update((hashes[key]["firstSize"], hashes[key]["lastSize"]))
            require(hashes[case, r, "single"] == hashes[case, r, "threaded"], f"{case}-{r}: mismatched replay or capture")
    require(len(resolutions) == 1, "resolution mismatch")
    return runs, hashes, frames


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--cases", nargs="+", choices=CASES, default=CASES,
                        help="Workloads in the same order as the measurement run")
    args = parser.parse_args()
    runs, hashes, frames = analyze(args.directory, args.cases)
    print("Validated", len(runs), "runs", sum(map(len,frames.values())), "intervals",
          next(iter(hashes.values()))["firstSize"])
    for name, mapping in (("stats", runs), ("hashes", hashes)):
        fields = list(dict.fromkeys(k for entry in mapping.values() for k in entry))
        with (args.directory / (name+".csv")).open("w", newline="", encoding="utf-8-sig") as f:
            writer = csv.writer(f)
            writer.writerow(["case", "round", "mode"] + fields)
            for key, row in mapping.items():
                writer.writerow([*key, *(row.get(k, "") for k in fields)])
    with (args.directory / "intervals.csv").open("w", newline="", encoding="utf-8-sig") as f:
        writer = csv.writer(f)
        writer.writerow(["case", "round", "mode", "id", "ms"])
        for key, seq in frames.items():
            writer.writerows([*key, i, v] for i, v in enumerate(seq, 121))
    for case in args.cases:
        for mode in MODES:
            print(case, mode, *(f"{k}={st.median(runs[case,r,mode][k] for r in range(1,7)):.3f}"
                                for k in METRICS + ("overlapFrames",)))
        print(*(f"{k} {d:+.2f}% improved {n}/6" for k in METRICS for d,n in [paired(runs, case, k)]))


if __name__ == "__main__":
    main()
