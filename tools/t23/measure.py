from pathlib import Path
import argparse, os, subprocess, time, ctypes as ct, ctypes.wintypes as wt, json, datetime, sys, hashlib, re, shutil

root = Path(__file__).resolve().parents[2]
cases = ("editor", "solar", "shadows", "pressure")
# Run only from an isolated evidence root. The binaries, scenes and config are
# fixed inputs, independent of the current shell's rendering options.
user = ct.windll.user32
user.SetProcessDPIAware()


def window(pid):
    hwnd = 0
    while True:
        hwnd = user.FindWindowExW(0, hwnd, None, "MyFirstWindow")
        if not hwnd:
            return 0
        owner = wt.DWORD()
        user.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        if owner.value == pid:
            return hwnd


def size(hwnd):
    rect = wt.RECT()
    if not user.GetClientRect(hwnd, ct.byref(rect)):
        return None
    return rect.right, rect.bottom


def sha(p):
    with p.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def sample(pid):
    class Counters(ct.Structure):
        _fields_ = [("cb", wt.DWORD), ("faults", wt.DWORD), ("sizes", ct.c_size_t * 9)]

    api = ct.windll.kernel32
    api.OpenProcess.restype = wt.HANDLE
    handle = wt.HANDLE(api.OpenProcess(0x410, False, pid))
    if not handle:
        return None
    try:
        data = Counters()
        data.cb = ct.sizeof(data)
        handles = wt.DWORD()
        if api.K32GetProcessMemoryInfo(handle, ct.byref(data), data.cb) and api.GetProcessHandleCount(
            handle, ct.byref(handles)
        ):
            return data.sizes[8], data.sizes[1], handles.value
    finally:
        api.CloseHandle(handle)


def run(work, v, case, width, height, n=721, diagnostic="wall"):
    soak = diagnostic == "soak"
    next_sample = 0
    diag = diagnostic not in ("wall", "control", "small", "soak")
    t0 = time.monotonic()
    work.mkdir(parents=True)
    for folder in ["out", "Saved", "Log"]:
        (work / folder).mkdir()
    subprocess.run(
        [
            "powershell.exe",
            "-NoProfile",
            "-Command",
            """$ErrorActionPreference='Stop';foreach($f in 'Content','shaders','Texture','fbx','scene','config'){New-Item -ItemType Junction -Path $f -Target (Join-Path $env:DSH_SRC $f) | Out-Null}""",
        ],
        cwd=work,
        env=dict(os.environ, DSH_SRC=str(root)),
        check=True,
    )
    shutil.copyfile(root / "audit/run/imgui.ini", work / "imgui.ini")
    exe = {"A0": opts.a0, "A": opts.a}.get(v, opts.probe if diag else opts.candidate)
    mode = "threaded" if v == "C" else "single"
    fixture = "solar-follow" if case in ("solar", "shadows") else case
    args = (
        ["--verify-solar-system-belt-timing"]
        if case == "control"
        else [
            "--verify-frame-pipeline=" + ("baseline" if v == "A" else "production"),
            "--frame-baseline-fixture=" + fixture,
            "--frame-run-id=" + work.name,
            "--render-execution=" + mode,
            "--verify-frame-limit=" + str(n),
            "--project=" + str(root),
            "--render-sampling=exact",
            "--frame-trace=off",
        ]
    )
    if case == "shadows":
        args.append("--belt-shadows")
    env = dict(
        os.environ,
        DSH_VFX_VERIFY_WIDTH=str(width),
        DSH_VFX_VERIFY_HEIGHT=str(height),
        DSH_TEST_FIXTURE_CAST_SHADOW="1",
    )
    for key in (
        "DSH_PROFILE_SNAPSHOT",
        "DSH_T23_MEMORY",
        "DSH_T23_INPUT",
        "DSH_T23_CPU",
        "DSH_T23_PAUSE",
        "DSH_TEST_FRAME_BACKPRESSURE",
        "DSH_TEST_PROD17",
    ):
        env.pop(key, None)
    if diagnostic in ("input", "pause", "arrival"):
        env["DSH_T23_INPUT"] = "1"
    if diagnostic == "pause":
        env["DSH_T23_PAUSE"] = "1"
    if diagnostic == "memory":
        env["DSH_T23_MEMORY"] = "1"
    if diagnostic in ("cpu", "gpu"):
        env["DSH_PROFILE_SNAPSHOT"] = "1"
    if diagnostic == "cpu":
        env["DSH_T23_CPU"] = "1"
    info = subprocess.STARTUPINFO()
    info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    info.wShowWindow = 0
    utc = lambda: datetime.datetime.now(datetime.timezone.utc).isoformat().replace("+00:00", "Z")
    meta = dict(
        program=sha(exe), mode=v, case=case, requested=[width, height], args=args, start=utc(), sizes=[]
    )
    posts = []
    with (work / "out.log").open("wb") as out, (work / "err.log").open("wb") as err:
        p = subprocess.Popen(
            [str(exe), *args], cwd=work, env=env, stdout=out, stderr=err, startupinfo=info
        )
        try:
            h = 0
            last_size, last_progress, warned = 0, t0, False
            while p.poll() is None:
                if not h:
                    h = window(p.pid)
                if h:
                    actual = size(h)
                    if (
                        actual
                        and min(actual) > 0
                        and (not meta["sizes"] or meta["sizes"][-1][1] != actual)
                    ):
                        meta["sizes"].append([round(time.monotonic() - t0, 3), actual])
                        if actual != (width, height) and len(meta["sizes"]) == 1:
                            style = user.GetWindowLongW(h, -16)
                            user.SetWindowLongW(h, -16, (style & ~0xCF0000) | 0x80000000)
                            user.SetWindowPos(h, 0, 0, 0, width, height, 0x4034)
                elapsed = time.monotonic() - t0
                if soak and elapsed >= next_sample:
                    row = sample(p.pid)
                    if row:
                        with (work / "samples.csv").open("a", encoding="ascii") as f:
                            print(elapsed, *row, sep=",", file=f)
                    next_sample = elapsed + 2
                # The limited runtime flushes a receipt per swap. Monitor the
                # child's output without touching its context or the GT.
                written = os.fstat(out.fileno()).st_size
                now = time.monotonic()
                if written > last_size:
                    last_size, last_progress, warned = written, now, False
                if not warned and now - last_progress >= 5:
                    print(f"warning: no progress for 5s in {work}", file=sys.stderr, flush=True)
                    warned = True
                if now - last_progress >= 30:
                    raise TimeoutError(f"no progress for 30s in {work}")
                if elapsed > (1800 if soak else 420):
                    raise TimeoutError(work)
                if diagnostic == "arrival" and h and actual == (width, height):
                    # A separate process with an unsynchronised cadence. Never move the OS cursor.
                    seq = len(posts)
                    xy = (620 + seq % 1000) | ((321 + seq // 1000) << 16)
                    stamp = time.perf_counter_ns()
                    if user.PostMessageW(h, 0x0200, 0, xy):
                        posts.append(stamp)
                    time.sleep((0.013, 0.017, 0.023, 0.029)[seq % 4])
                else:
                    time.sleep(0.05 if h else 0.002)
        finally:
            if p.poll() is None:
                p.kill()
                p.wait()
    if diagnostic == "arrival":
        meta["posts"] = posts
    meta.update(end=utc(), exit=p.returncode)
    (work / "run.json").write_text(json.dumps(meta, indent=2), encoding="utf8")
    print(work.name, meta["sizes"], p.returncode, meta["end"], flush=True)
    if p.returncode or (work / "err.log").stat().st_size:
        raise RuntimeError(str(work))

    if not meta["sizes"] or meta["sizes"][-1][1] != (width, height):
        raise ValueError(f"{work}: actual client size mismatch")
    if v in ("B", "C") and f"actual={width}x{height}" not in (work / "out.log").read_text(
        errors="replace"
    ):
        raise ValueError(f"{work}: actual framebuffer mismatch")


def series(group, w, h, workloads, rounds):
    for i in range(1, rounds + 1):
        for case in workloads:
            for pair in ("BC",) if opts.candidate_only or group not in ("wall", "small") else ("AB", "BC"):
                for v in pair if i % 2 else pair[::-1]:
                    work = opts.directory / group / f"{case}-{pair}-{i}-{v}"
                    n = {"pause": 120, "memory": 48, "cpu": 180, "gpu": 731}.get(group, 721)
                    run(work, v, case, w, h, n, group)


if __name__ == "__main__":
    ap = argparse.ArgumentParser(description="T23 Windows / Release x64 paired measurements")
    ap.add_argument("directory", type=Path)
    ap.add_argument(
        "phase", choices=["control", "wall", "small", "input", "pause", "cpu", "gpu", "memory", "soak", "arrival"]
    )
    ap.add_argument("--a0", type=Path)
    ap.add_argument("--a", type=Path)
    ap.add_argument("--candidate", type=Path)
    ap.add_argument("--probe", type=Path)
    ap.add_argument("--cases", nargs="+", choices=cases, default=cases)
    ap.add_argument("--candidate-only", action="store_true", help="Measure only the B/C wall-clock pair")
    opts = ap.parse_args()
    if opts.candidate_only and opts.phase not in ("wall", "small"):
        ap.error("--candidate-only applies only to wall and small")
    opts.directory = opts.directory.resolve()
    for attr in ("a0", "a", "candidate", "probe"):
        p = getattr(opts, attr)
        if p is not None:
            setattr(opts, attr, p.resolve(strict=True))
    needed = {
        "control": ["a0", "a"],
        "wall": ["a", "candidate"],
        "small": ["a", "candidate"],
        "soak": ["candidate"],
    }
    if opts.candidate_only:
        needed[opts.phase] = ["candidate"]
    for name in needed.get(opts.phase, ["probe"]):
        if getattr(opts, name) is None:
            ap.error(f"--{name} is required by {opts.phase}")
    if opts.phase == "control":
        for i in range(1, 4):
            for v in ("A0", "A") if i % 2 else ("A", "A0"):
                run(opts.directory / "control" / f"control-{i}-{v}", v, "control", 1920, 1080)
    elif opts.phase == "soak":
        run(opts.directory / "soak" / "editor-C", "C", "editor", 1920, 1080, 200000, "soak")
    elif opts.phase == "small":
        series("small", 1280, 720, opts.cases, 1)
    else:
        series(opts.phase, 1920, 1080, opts.cases, 6 if opts.phase in ("wall", "input") else 1)
