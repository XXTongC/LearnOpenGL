"""Validate T23 native observations without manufacturing missing M0 input samples."""
import argparse
import csv
from datetime import datetime
from pathlib import Path
import hashlib
import json
from statistics import mean, median

from evidence import managed_resources, latency_delta, check_resources, fields, input_rows, pair_changes, require, summarize

CASES = ("editor", "solar", "shadows", "pressure")
M0 = "a06962ca20b5a8e12b227c07d5e3c8750b07022d302b8f178f07b38725676566"
ORIGINAL = "f8b64a401461288c5579ca14d06d0e4085d5cb2d8738e748a64113bea2090be5"


def digest(file):
    with file.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def save(dest, rows):
    with dest.open("w", newline="", encoding="utf-8-sig") as f:
        w = csv.DictWriter(f, fieldnames=list(dict.fromkeys(k for row in rows for k in row)))
        w.writeheader()
        w.writerows(rows)


def image(path, size):
    magic, dim, depth, data = path.read_bytes().split(b"\n", 3)
    require(
        magic == b"P6"
        and list(map(int, dim.split())) == size
        and depth == b"255"
        and len(data) == size[0] * size[1] * 3,
        f"{path}: malformed image",
    )
    return data


def diff(a, b):
    require(len(a) == len(b), "image sizes differ")
    if a == b:
        return 0
    total = 0
    for start in range(0, len(a), 12288):
        left, right = a[start : start + 12288], b[start : start + 12288]
        if left != right:
            total += sum(left[i : i + 3] != right[i : i + 3] for i in range(0, len(left), 3))
    return total


def load(work, c, v, size, n, programs, group):
    meta = json.loads((work / "run.json").read_text())
    require(
        meta["case"] == c
        and meta["mode"] == v
        and meta["exit"] == 0
        and not (work / "err.log").stat().st_size,
        f"{work}: identity/exit",
    )
    require(meta["requested"] == meta["sizes"][-1][1] == size, f"{work}: client mismatch")
    k = v if v in ("A0", "A") else ("candidate" if group in ("small", "wall") else "probe")
    require(
        len(meta["program"]) == 64 and programs.setdefault(k, meta["program"]) == meta["program"],
        f"{work}: program changed",
    )
    binary = work.parents[1] / ("bin/text2.exe" if k == "probe" else "candidate.exe")
    if k in ("probe", "candidate") and binary.is_file():
        require(digest(binary) == meta["program"], f"{work}: binary hash mismatch")
    log = (work / "out.log").read_text(errors="replace")
    if c == "control":
        require(
            "belt=1200 " in log and "pbrShadowAtlasPointDrawCalls=6," in log, f"{work}: A0/A fixture"
        )
        return meta, log
    mode = "threaded" if v == "C" else "single"
    require(
        f"FrameRun runId={work.name} execution={mode}" in log
        and f"requested={mode} effective={mode} sampling=exact trace=off" in log,
        f"{work}: config",
    )
    require(("FrameCost " in log) == (group in ("cpu", "gpu")), f"{work}: profiler")
    if c in ("editor", "pressure"):
        require(f"FrameReplay complete={n} " in log, f"{work}: incomplete replay")
        if v != "A":
            require(
                f"FrameFixture castShadow=1 meshes={128 if c=='editor' else 4096}" in log,
                f"{work}: shadow flag",
            )
    else:
        require(
            "belt=1200 " in log and f"seed=2468 beltShadows={int(c=='shadows')}" in log, f"{work}: belt"
        )
        if n >= 55:
            require("action=follow-meteor" in log, f"{work}: follow")
    if v != "A":
        dim = "x".join(map(str, size))
        require(f"FrameSurface requested={dim} actual={dim}" in log, f"{work}: framebuffer")
        peak = 2 if v == "C" else 1
        require(
            f"published={n} collected={n} swapped={n} outstanding=0 rejected=0 peak={peak} skipped=0 pendingFences=0"
            in log,
            f"{work}: retirement",
        )
    return meta, log


def timeline(work, log, v, n):
    frames = []
    if v == "A":
        require("FrameCheck id=T01 case=manifest execution=single passed=yes" in log, "M0 T01")
        with (work / "out/frame-boundaries.csv").open() as f:
            for i, row in enumerate(csv.DictReader(f), 1):
                a, b, t = [int(row[k]) for k in ("beginNs", "drawDoneNs", "swapReturnedNs")]
                require(
                    int(row["frameId"]) == i
                    and a <= b <= t
                    and (i == 1 or t - frames[-1]["swap"] == int(row["intervalNs"])),
                    f"{work}: M0 time",
                )
                frames.append(dict(swap=t, begin=a, end=b, post=t - b))
    else:
        for line in log.splitlines():
            if not line.startswith("PresentedFrame "):
                continue
            r = fields(line)
            i = len(frames) + 1
            require(
                int(r["id"]) == i
                and r["rejected"] == r["ownerRebinds"] == "0"
                and r["ui"] == "1"
                and int(r["passes"]) > 0
                and (r["owner"] == r["gt"]) == (v == "B")
                and int(r["capture"]) == int(i in (1, n))
                and int(r["fenceChecked"]) == int(i > 1),
                f"{work}: bad receipt {i}",
            )
            w, x = map(int, r["worldNs"].split(","))
            a, b = map(int, r["sceneNs"].split(","))
            swap, wait, call = [int(r[k]) for k in ("swapNs", "presentWaitNs", "swapCallNs")]
            require(
                w <= x <= a < b <= swap - wait - call and min(wait, call) >= 0, f"{work}: timeline {i}"
            )
            frames.append(
                dict(
                    swap=swap,
                    begin=a,
                    end=b,
                    post=swap - b,
                    wait=wait,
                    call=call,
                    world=w,
                    worldEnd=x,
                    draws=int(r["pointDraws"]),
                )
            )
    require(
        len(frames) == n and all(a["swap"] < b["swap"] for a, b in zip(frames, frames[1:])),
        f"{work}: frame count/order",
    )
    return frames


def replay(work, c, n):
    if c not in ("editor", "pressure"):
        return ""
    file = work / "out/frame-baseline-replay.csv"
    with file.open(encoding="utf-8-sig") as f:
        rows = list(csv.DictReader(f))
    require(len(rows) == n, f"{work}: replay length")
    for i, r in enumerate(rows, 1):
        values = tuple(
            int(r[k]) for k in ("nodes", "animated", "opaqueDraws", "visibleEffects", "cameraRejected")
        )
        expected = (128, 1, 128, 0, 0) if c == "editor" else (4096, 256, 4096, 4, 0)
        require(
            int(r["frameId"]) == i and int(r["tick"]) == i - 1 and values == expected,
            f"{work}: bad workload at {i}",
        )
    if c == "editor" and n == 721:
        require(rows[-1]["dragCommits"] == "12", f"{work}: drag count")
    return digest(file)


def wall(root, out, programs, group, cases, pairs=("AB", "BC")):
    results, slow, witness, intervals = [], [], [], []
    size = [1280, 720] if group == "small" else [1920, 1080]
    rounds = 1 if group == "small" else 6
    for c in cases:
        for pair in pairs:
            for i in range(1, rounds + 1):
                previous = None
                for v in pair if i % 2 else pair[::-1]:
                    work = root / group / f"{c}-{pair}-{i}-{v}"
                    meta, log = load(work, c, v, size, 721, programs, group)
                    frames = timeline(work, log, v, 721)
                    times = [(frames[j]["swap"] - frames[j - 1]["swap"]) / 1e6 for j in range(120, 720)]
                    pic = (
                        work
                        / "out"
                        / (
                            "production-last.ppm"
                            if v != "A"
                            else (
                                "solar_system_belt_timing_verification.ppm"
                                if c in ("solar", "shadows")
                                else "frame_baseline_verification.ppm"
                            )
                        )
                    )
                    pixels = image(pic, size)
                    require(
                        datetime.fromisoformat(meta["start"]).timestamp()
                        <= pic.stat().st_mtime
                        <= datetime.fromisoformat(meta["end"]).timestamp() + 0.001,
                        f"{work}: stale screenshot",
                    )
                    first = None
                    if v != "A":
                        image(work / "out/production-first.ppm", size)
                        first = digest(work / "out/production-first.ppm")
                    rec = replay(work, c, 721)
                    require(
                        datetime.fromisoformat(meta["end"]) > datetime.fromisoformat(meta["start"]),
                        f"{work}: clock",
                    )
                    changes = None
                    if previous:
                        prev_time, prev_image, prev_replay, prev_first = previous
                        require(
                            datetime.fromisoformat(meta["start"]) >= datetime.fromisoformat(prev_time),
                            f"{work}: pair order",
                        )
                        changes = diff(prev_image, pixels)
                        require(prev_replay == rec, f"{work}: different inputs")
                        if pair == "BC":
                            require(
                                first == prev_first and changes == 0, f"{work}: different B/C images"
                            )
                    previous = (meta["end"], pixels, rec, first)
                    key = dict(work=work.name, case=c, pair=pair, round=i, variant=v)
                    overlaps = 0
                    for j in range(120, 720):
                        f = frames[j]
                        p = frames[j - 1]
                        if v != "A":
                            overlap = min(p["end"], f["worldEnd"]) - max(p["begin"], f["world"])
                            if overlap > 0:
                                if not overlaps:
                                    witness.append(
                                        dict(
                                            **key,
                                            gt=j + 1,
                                            rt=j,
                                            gtBegin=f["world"],
                                            gtEnd=f["worldEnd"],
                                            rtBegin=p["begin"],
                                            rtEnd=p["end"],
                                            overlapNs=overlap,
                                        )
                                    )
                                overlaps += 1
                        intervals.append(
                            dict(work=work.name, frame=j + 1, intervalMs=times[j - 120], **f)
                        )
                    require(v == "C" or not overlaps, f"{work}: serial overlap")
                    for j in sorted(range(120, 720), key=lambda j: -times[j - 120])[:3]:
                        f = frames[j]
                        segments = {
                            "before": f["begin"] - frames[j - 1]["swap"],
                            "scene" if v != "A" else "frameBody": f["end"] - f["begin"],
                            "post": f["post"] - f.get("wait", 0) - f.get("call", 0),
                            "fence": f.get("wait", 0),
                            "swapCall": f.get("call", 0),
                        }
                        slow.append(
                            dict(
                                **key,
                                frame=j + 1,
                                totalMs=times[j - 120],
                                largest=max(segments, key=segments.get),
                                **{k + "Ms": x / 1e6 for k, x in segments.items()},
                            )
                        )
                    draws = (
                        frames[-1].get("draws")
                        if v != "A"
                        else int(fields(log)["pbrShadowAtlasPointDrawCalls"].rstrip(","))
                    )
                    results.append(
                        dict(
                            **key,
                            **summarize(times),
                            overlaps=overlaps,
                            pointDraws=draws,
                            first=first,
                            last=digest(pic),
                            differentPixels=changes,
                            replay=rec,
                            start=meta["start"],
                            end=meta["end"],
                        )
                    )
    for name, data in [
        ("runs", results),
        ("slow", slow),
        ("overlap", witness),
        ("intervals", intervals),
    ]:
        save(out / f"{group}-{name}.csv", data)
    if rounds == 1:
        return
    table = []
    for c in cases:
        for pair in pairs:
            for metric in ("fps", "p50", "p95", "p99"):
                a, b = (
                    [x[metric] for x in results if (x["case"], x["pair"], x["variant"]) == (c, pair, v)]
                    for v in pair
                )
                delta, wins = pair_changes(a, b)
                if metric == "fps":
                    wins = sum(y > x for x, y in zip(a, b))
                table.append(
                    dict(
                        case=c,
                        pair=pair,
                        metric=metric,
                        old=median(a),
                        new=median(b),
                        delta=delta,
                        wins=wins,
                    )
                )
            print(c, pair, "FPS P50 P95 P99", *[round(x["delta"], 2) for x in table[-4:]])
    save(out / "paired.csv", table)


def control(root, out, programs):
    rows = []
    reference = None
    for i in range(1, 4):
        for v in ("A0", "A"):
            work = root / "control" / f"control-{i}-{v}"
            meta, log = load(work, "control", v, [1920, 1080], 120, programs, "control")
            file = work / "out/solar_system_belt_timing_verification.ppm"
            data = image(file, [1920, 1080])
            if reference is None:
                reference = data
            record = fields(
                next(x for x in log.splitlines() if x.startswith("PBR verification renderer stats:"))
            )
            rows.append(
                dict(
                    variant=v,
                    round=i,
                    image=digest(file),
                    fromFirst=diff(reference, data),
                    **{
                        k: int(record[k].rstrip(","))
                        for k in (
                            "rendererPasses",
                            "cameraBoundsTested",
                            "cameraBoundsRejected",
                            "pbrShadowAtlasPointFacesRendered",
                            "pbrShadowAtlasPointDrawCalls",
                        )
                    },
                )
            )
    require(
        set(x["image"] for x in rows if x["variant"] == "A")
        <= set(x["image"] for x in rows if x["variant"] == "A0"),
        "M0 produced an unobserved control image",
    )
    save(out / "control.csv", rows)


def real_input(root, out, programs, cases, group):
    summary, details = [], []
    for c in cases:
        first = len(summary)
        for i in range(1, 7 if group == "input" else 2):
            previous = None

            for v in "BC" if i % 2 else "CB":
                work = root / group / f"{c}-BC-{i}-{v}"
                n = 721 if group == "input" else 120
                meta, log = load(work, c, v, [1920, 1080], n, programs, group)
                require(not previous or previous <= meta["start"], f"{work}: wrong order")
                previous = meta["end"]
                timeline(work, log, v, n)
                series = input_rows(log, n)
                require(any(abs(x[5] - 1 / 60) > 0.001 for x in series), f"{work}: fixed clock")
                injected = {x[0]: x[6] for x in series if x[6]}
                require(
                    injected == ({31: 25, 61: 90, 91: 400} if group == "pause" else {}),
                    f"{work}: wrong stalls",
                )
                for frame, cb, sample, swap, raw, dt, stall, total, after in series:
                    if stall:
                        require(
                            raw / 1e6 >= stall - 2 and dt <= 0.250001,
                            f"{work}: pause missing or unclamped",
                        )
                    details.append(
                        dict(
                            work=work.name,
                            frame=frame,
                            callbackNs=cb,
                            sampledNs=sample,
                            swapNs=swap,
                            rawElapsedNs=raw,
                            gameDt=dt,
                            pauseMs=stall,
                            callbackMs=total,
                            sampledMs=after,
                        )
                    )
                wait = fields(next(x for x in log.splitlines() if x.startswith("T23Wait ")))
                if group == "input":
                    measured = series[119:719]
                    require(measured[0][0] == 121 and measured[-1][0] == 720, "input frame range")
                    total = summarize([x[-2] for x in measured])["p95"]
                    after = summarize([x[-1] for x in measured])["p95"]
                    summary.append(
                        dict(
                            case=c,
                            round=i,
                            variant=v,
                            callbackP95=total,
                            sampledP95=after,
                            beforeSlotP95=sorted(x[-2] - x[-1] for x in measured)[569],
                            longestWaitMs=int(wait["longestNs"]) / 1e6,
                            waits=int(wait["count"]),
                        )
                    )
        if group == "input":
            change, _ = latency_delta(summary[first:])
            print(c, "paired callback P95 delta ms", round(change, 3))
    if summary:
        save(out / "latency.csv", summary)
        records = dependencies(root, summary)
        save(out / "latency-detail.csv", records)
        table = []
        for c in cases:
            case = [x for x in records if x["case"] == c]
            delta, within = latency_delta(case)
            b, a = [[x for x in case if x["variant"] == v] for v in "BC"]
            table.append(
                dict(
                    case=c,
                    callbackB=median(x["callbackP95"] for x in b),
                    callbackC=median(x["callbackP95"] for x in a),
                    sampleB=median(x["sampledP95"] for x in b),
                    sampleC=median(x["sampledP95"] for x in a),
                    delta=delta,
                    under2=within,
                    prior=sum(x["priorUnswapped"] for x in a),
                    **{
                        k: median(x[k] for x in a)
                        for k in [
                            "preSampleMs",
                            "sampleToSceneMs",
                            "sceneMs",
                            "afterSceneMs",
                            "previousSwapRemainingMs",
                        ]
                    },
                )
            )
        save(out / "latency-summary.csv", table)
    save(out / f"{group}-events.csv", details)


def dependencies(root, summary):
    records = []
    for x in summary:
        c = x["case"]
        v = x["variant"]
        i = x["round"]
        p = root / "input" / f"{c}-BC-{i}-{v}"
        log = (p / "out.log").read_text(errors="replace")
        frames = timeline(p, log, v, 721)
        series = input_rows(log, 721)[119:719]
        slow = sorted(series, key=lambda r: -r[-2])[:30]
        d = []
        for f, cb, sample, sw, *_ in slow:
            r = frames[f - 1]
            d.append(
                [
                    (sample - cb) / 1e6,
                    (r["begin"] - sample) / 1e6,
                    (r["end"] - r["begin"]) / 1e6,
                    (sw - r["end"]) / 1e6,
                    max(0, frames[f - 2]["swap"] - cb) / 1e6,
                ]
            )
        records.append(
            dict(
                **x,
                priorUnswapped=sum(frames[f - 2]["swap"] > cb for f, cb, *_ in series),
                **dict(
                    zip(
                        [
                            "preSampleMs",
                            "sampleToSceneMs",
                            "sceneMs",
                            "afterSceneMs",
                            "previousSwapRemainingMs",
                        ],
                        map(mean, zip(*d)),
                    )
                ),
            )
        )
    return records


def budgets(root, out, programs, cases):
    observations = []
    for c in cases:
        for v in "BC":
            work = root / "memory" / f"{c}-BC-1-{v}"
            _, log = load(work, c, v, [1920, 1080], 48, programs, "memory")
            timeline(work, log, v, 48)
            regions = [fields(line) for line in log.splitlines() if line.startswith("T23Region ")]
            require([x["id"] for x in regions] == list("1234"), f"{work}: memory evidence")
            peaks = [int(x["peak"]) for x in regions]
            owner = fields(next(line for line in log.splitlines() if line.startswith("T23Upload ")))
            upload = int(owner["peak"])
            ledger = {}
            if "ResourceSummary " in log:
                ledger = managed_resources(log, v, upload, peaks[3])
            # Keep the historical two-image requirement for pre-PROD-17 probes.
            require(
                min(peaks) > 0 and upload > 0 and peaks[3] >= 1920 * 1080 * (3 if ledger else 6),
                f"{work}: missing allocations",
            )
            stats = fields(
                next(line for line in log.splitlines() if line.startswith("ProductionSummary "))
            )
            failures = check_resources(
                max(peaks[:2]), upload, peaks[3], int(stats["peak"]), int(stats["pendingFences"])
            )
            observations.append(
                dict(
                    case=c,
                    variant=v,
                    oddPeak=peaks[0],
                    evenPeak=peaks[1],
                    renderPeak=peaks[2],
                    capturePeak=peaks[3],
                    maxBufferBytes=upload,
                    maxBufferCalls=owner["calls"],
                    inFlight=stats["peak"],
                    observedViolations=",".join(failures),
                    **{"live" + x["id"]: int(x["live"]) for x in regions},
                    **{"managed_" + k: n for k, n in ledger.items()},
                )
            )
    save(out / "memory.csv", observations)


def profiles(root, out, programs, cases, group):
    rows = []
    for c in cases:
        for v in "BC":
            work = root / group / f"{c}-BC-1-{v}"
            n = 731 if group == "gpu" else 180
            _, log = load(work, c, v, [1920, 1080], n, programs, group)
            timeline(work, log, v, n)
            costs = [fields(x) for x in log.splitlines() if x.startswith("FrameCost ")]
            require([int(x["id"]) for x in costs] == list(range(1, n + 1)), f"{work}: cost rows")
            m = costs[120:720] if group == "gpu" else costs[30:-1]
            result = dict(
                case=c,
                variant=v,
                **{
                    k: mean(int(x[k]) for x in m) / 1e6
                    for k in ("copy", "extract", "apply", "ui", "presentWait", "swap")
                },
            )
            if group == "gpu":
                issued, received, depth = {}, {}, []
                with (work / "out/t23-gpu.csv").open() as f:
                    for kind, current, source, number, value in csv.reader(f):
                        j, i, k, x = map(int, (current, source, number, value))
                        if kind == "issued":
                            require(j == i and i not in issued, f"{work}: wrong GPU source")
                            issued[i] = k
                            depth.append(x)
                        else:
                            require(kind == "result" and 0 < i < j <= n, f"{work}: GPU read order")
                            received.setdefault(i, []).append(x)
                valid = [
                    i
                    for i in range(121, 721)
                    if issued.get(i, 0) > 0 and len(received.get(i, [])) == issued[i]
                ]
                result.update(
                    completeSources=len(valid),
                    peakGroups=max(depth),
                    pendingAtLast=depth[-1],
                    meanGpuMs=mean(sum(received[i]) for i in valid) / 1e6,
                )
            else:
                require(not any(int(x["gpu"]) for x in m), f"{work}: profiling mixed")
            rows.append(result)
    save(out / f"{group}.csv", rows)


def durability(root, out, programs):
    work = root / "soak" / "editor-C"
    n = 200000
    meta = json.loads((work / "run.json").read_text())
    require(
        meta["exit"] == 0
        and not (work / "err.log").stat().st_size
        and meta["sizes"][-1][1] == [1920, 1080]
        and meta["program"] == programs.setdefault("candidate", meta["program"]),
        "soak identity",
    )
    swaps = []
    summary = ""
    with (work / "out.log").open(errors="replace") as f:
        for line in f:
            if line.startswith("PresentedFrame "):
                row = fields(line)
                i = len(swaps) + 1
                require(
                    int(row["id"]) == i
                    and row["owner"] != row["gt"]
                    and row["ownerRebinds"] == row["rejected"] == "0"
                    and int(row["pointDraws"]) > 0
                    and int(row["fenceChecked"]) == int(i > 1),
                    f"bad soak receipt {i}",
                )
                swaps.append(int(row["swapNs"]))
            elif line.startswith("ProductionSummary "):
                summary = line
    require(
        len(swaps) == n
        and all(b > a for a, b in zip(swaps, swaps[1:]))
        and f"published={n} collected={n} swapped={n} outstanding=0 rejected=0 peak=2 skipped=0 pendingFences=0"
        in summary,
        "soak retirement",
    )
    seconds = (swaps[-1] - swaps[0]) / 1e9
    require(seconds >= 600, "less than 10 minutes of swaps")
    with (work / "samples.csv").open() as f:
        samples = [
            (float(t), int(mem) / 1048576, int(h)) for t, mem, ws, h in csv.reader(f) if float(t) > 60
        ]
    end = samples[-1][0]
    require(
        end >= seconds - 5 and all(b[0] - a[0] < 6 for a, b in zip(samples, samples[1:])),
        "memory sampling gap",
    )
    save(
        out / "soak.csv",
        [
            dict(
                seconds=seconds,
                frames=n,
                firstFps=600e9 / (swaps[719] - swaps[119]),
                lastFps=600e9 / (swaps[-2] - swaps[-602]),
                handlesMin=min(x[2] for x in samples),
                handlesMax=max(x[2] for x in samples),
                peakMiB=max(x[1] for x in samples),
                firstMiB=median(m for t, m, h in samples if t < 120),
                lastMiB=median(m for t, m, h in samples if t > end - 60),
            )
        ],
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument(
        "--groups",
        nargs="+",
        default=["control", "wall", "small", "input", "pause", "memory", "cpu", "gpu", "soak"],
    )
    parser.add_argument("--cases", nargs="+", choices=CASES, default=CASES)
    parser.add_argument("--candidate-only", action="store_true", help="Analyze only B/C for wall and small")
    args = parser.parse_args()
    root = args.directory
    out = root / "results"
    out.mkdir(exist_ok=True)
    programs = {"A0": ORIGINAL, "A": M0}
    for group in args.groups:
        if group == "control":
            control(root, out, programs)
        elif group == "soak":
            durability(root, out, programs)
        elif group in ("wall", "small"):
            wall(root, out, programs, group, args.cases, ("BC",) if args.candidate_only else ("AB", "BC"))
        elif group in ("input", "pause"):
            real_input(root, out, programs, args.cases, group)
        elif group == "memory":
            budgets(root, out, programs, args.cases)
        elif group in ("cpu", "gpu"):
            profiles(root, out, programs, args.cases, group)
        else:
            raise ValueError(group)
    print("Validated observations", args.groups, programs)


if __name__ == "__main__":
    main()
