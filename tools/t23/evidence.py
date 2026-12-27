"""Independent T23 observations. Never infer a callback from a frame start."""
from math import isfinite
import re
from statistics import median


def require(value, message):
    if not value:
        raise ValueError(message)


def latency(callback, sampled, swap):
    require(0 < callback <= sampled < swap, "invalid input timeline")
    return (swap - callback) / 1e6, (swap - sampled) / 1e6


def fields(line):
    return dict(re.findall(r"(\w+)=(\S+)", line))


def input_rows(log, last):
    inputs, swaps = {}, {}
    for line in log.splitlines():
        if line.startswith(("T23Input ", "PresentedFrame ")):
            values = fields(line)
            i = int(values["id"])
            target = inputs if line.startswith("T23Input ") else swaps
            require(i not in target, f"duplicate record {i}")
            target[i] = values
    require(set(inputs) == set(range(2, last + 1)), "incomplete callback series")
    result = []
    previous = 0
    for i in range(2, last + 1):
        v = inputs[i]
        require(i in swaps and int(v["seq"]) == i, f"wrong source frame {i}")
        cb, sample, swap = int(v["callback"]), int(v["sampled"]), int(swaps[i]["swapNs"])
        raw, dt, stall = int(v["raw"]), float(v["dt"]), int(v["pause"])
        require(raw > 0 and cb > previous and isfinite(dt) and dt >= 0, f"invalid clock at {i}")
        previous = cb
        result.append((i, cb, sample, swap, raw, dt, stall, *latency(cb, sample, swap)))
    return result


def summarize(ms):
    require(len(ms) == 600 and all(isfinite(x) and x > 0 for x in ms), "bad sample set")
    ordered = sorted(ms)
    return dict(fps=600000 / sum(ms), p50=ordered[299], p95=ordered[569], p99=ordered[593])


def pair_changes(old, new):
    require(len(old) == len(new) == 6 and min(old) > 0, "invalid matched rounds")
    values = [(b - a) * 100 / a for a, b in zip(old, new)]
    return median(values), sum(x < 0 for x in values)


def latency_delta(rows):
    values = {(int(x["round"]), x["variant"]): float(x["callbackP95"]) for x in rows}
    require(
        len(rows) == 12 and set(values) == {(i, v) for i in range(1, 7) for v in "BC"},
        "unmatched input series",
    )
    require(all(isfinite(x) and x > 0 for x in values.values()), "non-positive latency")
    changes = [values[i, "C"] - values[i, "B"] for i in range(1, 7)]
    return median(changes), sum(x <= 2 for x in changes)


def managed_resources(log, variant, upload, capture):
    """Cross-check production ledgers against the independent 1080p probe."""
    rows = [fields(line) for line in log.splitlines() if line.startswith("ResourceSummary ")]
    require(len(rows) == 1, "missing or duplicate production ledger")
    data = {key: int(val) for key, val in rows[0].items()}
    for name in ("cpuLive", "pagesLive", "retiring", "captureLive", "pending"):
        require(data.get(name) == 0, f"missing or outstanding {name}")
    require(data.get("cpuSlots") == (1 if variant == "B" else 2), "incorrect slot count")
    require(0 < data.get("cpuPeak", 0) <= 16 << 20, "slot budget")
    require(1 <= data.get("pagesPeak", 0) <= 3, "page budget")
    require(0 <= data.get("retiringPeak", -1) <= data["pagesPeak"], "retirement mismatch")
    # The probe also sees static buffer initialization during draw.
    require(0 < data.get("uploadPeak", 0) <= upload <= 16 << 20, "upload mismatch")
    require(data.get("capturePeak") == 1920 * 1080 * 3 <= capture <= 32 << 20, "readback mismatch")
    require(data.get("pageWait", -1) >= 0 and data.get("pageWaitNs", -1) >= 0, "wait evidence")
    return data


def check_resources(slot, upload, capture, outstanding, pending):
    mib = 1 << 20
    bounds = [
        ("slot", slot, 16 * mib),
        ("upload", upload, 16 * mib),
        ("capture", capture, 32 * mib),
        ("outstanding", outstanding, 2),
        ("pending", pending, 0),
    ]
    return [name for name, measured, limit in bounds if not 0 <= measured <= limit]
