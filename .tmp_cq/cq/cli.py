"""cq — the Code Conquest participant CLI.

    cq setup PATH/TO/Engine        remember where the engine is and build it
    cq new mybot --lang python     start a bot from the starter template
    cq run mybot                   play mybot against the Python starter bot
    cq run mybot cpp -s 7 --open   pick the opponent and seed, open the replay
    cq bench mybot --vs cpp        many seeds from both seats: win rate
    cq check mybot                 sanity-check a bot before you submit it
    cq view                        watch the last match in your browser
    cq logs                        show your bot's stderr from the last match

Run `cq COMMAND -h` for each command's options. Standard library only (Python 3.8+).
"""
import argparse
import concurrent.futures
import datetime
import html
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import webbrowser

VERSION = "0.1.0"
CONFIG_FILE = os.path.join(os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "cq", "config.json")
WORK = ".cq"  # match output lives in ./.cq/ (relative to where cq is run)
STARTERS = {"python": "starter_bots/python", "cpp": "starter_bots/cpp"}
ALIASES = {"python": "python", "py": "python", "starter-python": "python", "cpp": "cpp", "c++": "cpp", "starter-cpp": "cpp"}
ENGINE_SOURCES = ("engine/main.cpp", "engine/game.hpp", "engine/process.hpp", "engine/config.hpp")
UPGRADES = ["CARGO", "DRILL", "ARMOR", "WEAPON", "SENSOR"]


class CQError(Exception):
    """A user-facing error: printed without a traceback, exit code 1."""


# ----------------------------------------------------------------------------- output helpers

_color = sys.stdout.isatty() and os.environ.get("NO_COLOR") is None and os.environ.get("TERM") != "dumb"


def c(text, code):
    return f"\033[{code}m{text}\033[0m" if _color else str(text)


def bold(t): return c(t, "1")
def dim(t): return c(t, "2")
def red(t): return c(t, "31")
def green(t): return c(t, "32")
def yellow(t): return c(t, "33")


PLAYER_CODES = ["38;5;75", "38;5;209", "38;5;114", "38;5;183"]  # roughly the viewer's player colours


def pc(p, text):
    return c(text, PLAYER_CODES[p % 4])


def nice(path):
    """Relative path when it's under the current folder, else absolute."""
    r = os.path.relpath(path)
    return path if r.startswith("..") else r


def info(msg):
    print(msg, file=sys.stderr)


# ----------------------------------------------------------------------------- engine discovery

def load_config():
    try:
        with open(CONFIG_FILE) as f:
            return json.load(f)
    except (OSError, ValueError):
        return {}


def save_config(cfg):
    os.makedirs(os.path.dirname(CONFIG_FILE), exist_ok=True)
    with open(CONFIG_FILE, "w") as f:
        json.dump(cfg, f, indent=2)


def is_engine_dir(d):
    return bool(d) and os.path.isfile(os.path.join(d, "engine", "main.cpp"))


def find_engine(explicit=None):
    """--engine, $CQ_ENGINE, `cq setup`'s saved path, then the current dir and its parents (and their Engine/)."""
    for src, d in (("--engine", explicit), ("CQ_ENGINE", os.environ.get("CQ_ENGINE")), ("cq setup", load_config().get("engine"))):
        if d:
            d = os.path.abspath(os.path.expanduser(d))
            if is_engine_dir(d):
                return d
            if src != "cq setup":
                raise CQError(f"{src} points at {d}, which is not an engine directory (no engine/main.cpp)")
    d = os.getcwd()
    while True:
        for cand in (d, os.path.join(d, "Engine")):
            if is_engine_dir(cand):
                return cand
        parent = os.path.dirname(d)
        if parent == d:
            break
        d = parent
    raise CQError("cannot find the engine. Run `cq setup PATH/TO/Engine` once (the folder containing engine/main.cpp).")


def engine_bin(eng):
    return os.path.join(eng, "conquest")


def engine_stale(eng):
    b = engine_bin(eng)
    if not os.path.isfile(b):
        return True
    t = os.path.getmtime(b)
    return any(os.path.getmtime(os.path.join(eng, s)) > t for s in ENGINE_SOURCES if os.path.exists(os.path.join(eng, s)))


def build_engine(eng, force=False, quiet=False):
    if not force and not engine_stale(eng):
        return
    if not quiet:
        info(dim(f"building engine in {eng} ..."))
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
    if not cxx:
        raise CQError("no C++ compiler found (need g++ or clang++ with C++17)")
    cmd = [cxx, "-O2", "-std=c++17", "-o", "conquest", "engine/main.cpp"]
    r = subprocess.run(cmd, cwd=eng, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        raise CQError("engine build failed:\n" + r.stdout)


def ensure_engine(args):
    eng = find_engine(getattr(args, "engine", None))
    if sys.platform == "win32":
        raise CQError("the engine runs on Linux and macOS. On Windows, use WSL.")
    build_engine(eng)
    return eng


# ----------------------------------------------------------------------------- bots

def resolve_bot(eng, name):
    """A bot directory, or an alias for a starter bot (python, cpp)."""
    if os.path.isdir(name):
        d = os.path.abspath(name)
    elif name.lower() in ALIASES:
        d = os.path.join(eng, STARTERS[ALIASES[name.lower()]])
    else:
        raise CQError(f"'{name}' is not a directory (or one of: python, cpp)")
    if not os.path.isfile(os.path.join(d, "bot.cmd")):
        raise CQError(f"{d} has no bot.cmd (one line: the command that starts your bot, e.g. `python3 bot.py`)")
    return d


def bot_command(d):
    with open(os.path.join(d, "bot.cmd")) as f:
        for line in f:
            t = line.split()
            if t and not t[0].startswith("#"):
                return t
    return []


def build_bot(d, quiet=False):
    """Run `make` in a bot dir that has a Makefile (C++, Rust, Java...). make is a no-op when up to date."""
    if not os.path.isfile(os.path.join(d, "Makefile")):
        return
    if not shutil.which("make"):
        info(yellow(f"warning: {d} has a Makefile but `make` is not installed; using the binary as it is"))
        return
    r = subprocess.run(["make", "-s"], cwd=d, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    if r.returncode != 0:
        raise CQError(f"building {os.path.basename(d)} failed (make in {d}):\n{r.stdout}")
    if r.stdout.strip() and not quiet:
        info(dim(r.stdout.rstrip()))


def static_check(d):
    """Problems you can spot without running the bot. Returns (errors, warnings)."""
    errors, warnings = [], []
    cmd = bot_command(d)
    if not cmd:
        return ["bot.cmd is empty (it must hold the command that starts your bot)"], warnings
    exe = cmd[0]
    if "/" in exe:
        p = os.path.normpath(os.path.join(d, exe))
        if not os.path.exists(p):
            errors.append(f"bot.cmd runs {exe}, which does not exist" + (" (run make?)" if os.path.isfile(os.path.join(d, "Makefile")) else ""))
        elif not os.access(p, os.X_OK):
            errors.append(f"{exe} is not executable (chmod +x {exe})")
        if not os.path.realpath(p).startswith(os.path.realpath(d) + os.sep):
            warnings.append(f"bot.cmd runs {exe}, outside the bot folder; only the bot folder is available in the sandbox")
    elif not shutil.which(exe):
        errors.append(f"bot.cmd runs `{exe}`, which is not on your PATH")
    for a in cmd[1:]:
        if not a.startswith("-") and re.search(r"\.(py|js|jar|rb|lua)$", a) and not os.path.exists(os.path.join(d, a)):
            errors.append(f"bot.cmd mentions {a}, which is not in {d}")
    if exe.startswith("python") and "-u" not in cmd:
        py = [a for a in cmd[1:] if a.endswith(".py")]
        if py and os.path.isfile(os.path.join(d, py[0])):
            src = open(os.path.join(d, py[0]), errors="replace").read()
            if "flush" not in src and "-u" not in cmd:
                warnings.append("Python output is block-buffered when piped: use print(..., flush=True) or `python3 -u` in bot.cmd")
    return errors, warnings


# ----------------------------------------------------------------------------- matches

def new_match_dir(names, seed):
    stamp = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    safe = "-vs-".join(re.sub(r"[^A-Za-z0-9_.-]", "_", n) for n in names)
    base = os.path.join(WORK, "matches", f"{stamp}_{safe}_s{seed}")
    d, k = base, 1
    while os.path.exists(d):
        k += 1
        d = f"{base}_{k}"
    os.makedirs(os.path.join(d, "logs"))
    return os.path.abspath(d)


def engine_args(args):
    a = []
    if getattr(args, "turns", None):
        a += ["--turns", str(args.turns)]
    if getattr(args, "size", None):
        m = re.fullmatch(r"(\d+)(?:x(\d+))?", args.size)
        if not m:
            raise CQError("--size expects N or WxH, e.g. 48 or 48x32")
        a += ["--width", m.group(1), "--height", m.group(2) or m.group(1)]
    for s in getattr(args, "set", None) or []:
        a += ["--set", s]
    return a


def play(eng, bots, seed, extra, out_dir=None, replay=True, timeout=None):
    """Run one match. Returns (results dict, out_dir). out_dir=None plays in a temp dir and keeps nothing."""
    tmp = None
    if out_dir is None:
        tmp = tempfile.mkdtemp(prefix="cq_")
        out_dir = tmp
    try:
        res_path = os.path.join(out_dir, "results.json")
        cmd = [engine_bin(eng), "-q", "-s", str(seed), "--results", res_path, "--logs", os.path.join(out_dir, "logs"),
               "--replay", os.path.join(out_dir, "replay.json") if replay else ""] + extra + bots
        r = subprocess.run(cmd, cwd=out_dir, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=timeout)
        if r.returncode != 0 or not os.path.isfile(res_path):
            raise CQError("engine failed:\n" + (r.stderr or r.stdout).strip())
        with open(res_path) as f:
            res = json.load(f)
        res["_stderr"] = r.stderr.strip()
        return res, out_dir
    finally:
        if tmp:
            shutil.rmtree(tmp, ignore_errors=True)


def log_files(match_dir):
    d = os.path.join(match_dir, "logs")
    out = {}
    for f in sorted(os.listdir(d)) if os.path.isdir(d) else []:
        m = re.match(r"p(\d+)_.*\.stderr\.log$", f)
        if m:
            out[int(m.group(1))] = os.path.join(d, f)
    return out


def log_summary(path):
    """Counts of engine warnings in a bot's stderr log, grouped by message (turn numbers stripped)."""
    groups = {}
    try:
        with open(path, errors="replace") as f:
            for line in f:
                m = re.match(r"\[turn (\d+)\] engine warning: (.*)", line.strip())
                if m:
                    key = re.sub(r"\d+", "#", m.group(2))
                    g = groups.setdefault(key, [0, int(m.group(1)), m.group(2)])
                    g[0] += 1
    except OSError:
        pass
    return groups


def print_results(res, match_dir=None, cfg_turns=None):
    players = sorted(res["players"], key=lambda q: q["rank"])
    w = res["winner"]
    head = "draw" if w < 0 else f"winner: {pc(w, bold(res['players'][w]['name']))}"
    print(f"{bold('Code Conquest')}  seed {res['seed']}  {res['turns_played']} turns  {head}")
    print(dim(f"  {'#':>2}  {'bot':<16} {'score':>6} {'rovers':>6} {'mined':>6} {'raided':>6} {'kills':>5} {'lost':>5} {'t/o':>3} {'max ms':>6}"))
    for q in players:
        line = (f"  {q['rank']:>2}  {pc(q['index'], (q['name'][:16]).ljust(16))} {q['score']:>6} {q['rovers']:>6} {q['mined']:>6} "
                f"{q['raided']:>6} {q['kills']:>5} {q['lost']:>5} {q['timeouts']:>3} {q['max_ms']:>6}")
        print(line)
        if q["eliminated"]:
            print(red(f"        eliminated: {q['reason']}"))
    if match_dir:
        for p, path in log_files(match_dir).items():
            g = log_summary(path)
            if g:
                n = sum(v[0] for v in g.values())
                top = sorted(g.values(), key=lambda v: -v[0])[:3]
                print(yellow(f"  p{p}: {n} engine warning{'s' * (n != 1)}") + dim(" — " + "; ".join(f"{v[2]} (x{v[0]})" for v in top)))
        print(dim(f"  match: {nice(match_dir)}   (cq view · cq logs)"))


def last_match(required=True):
    try:
        with open(os.path.join(WORK, "last")) as f:
            d = f.read().strip()
        if os.path.isdir(d):
            return d
    except OSError:
        pass
    if required:
        raise CQError("no match yet in this folder. Run `cq run BOT` first, or pass a replay file.")
    return None


# ----------------------------------------------------------------------------- viewer

def viewer_assets():
    here = os.path.dirname(os.path.abspath(__file__))
    for d in (os.environ.get("CQ_VIEWER_DIR"), os.path.join(here, "viewer"), os.path.join(here, "..", "..", "viewer")):
        if not d:
            continue
        js, css = os.path.join(d, "viewer.js"), os.path.join(d, "viewer.css")
        if os.path.isfile(js) and os.path.isfile(css):
            return js, css
    raise CQError("replay viewer files are missing from this install (viewer.js). Rebuild with Tools/build.sh.")


def viewer_html(replay_text, name, turn=0, theme="dark"):
    js_path, css_path = viewer_assets()
    js = open(js_path, encoding="utf-8").read().replace("</script", "<\\/script")
    css = open(css_path, encoding="utf-8").read().replace("</style", "<\\/style")
    data = replay_text.replace("<", "\\u003c")  # keeps "</script>" in player names from closing the tag
    return f"""<!DOCTYPE html>
<html lang="en" data-theme="{html.escape(theme)}">
<head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<title>{html.escape(name)} — Code Conquest replay</title>
<style>{css}</style></head>
<body><div id="root"></div>
<script id="cq-replay" type="application/json" data-name="{html.escape(name)}" data-turn="{int(turn)}">{data}</script>
<script>{js}</script>
</body></html>
"""


# ----------------------------------------------------------------------------- commands

def cmd_setup(args):
    d = os.path.abspath(os.path.expanduser(args.path)) if args.path else find_engine()
    if not is_engine_dir(d) and is_engine_dir(os.path.join(d, "Engine")):
        d = os.path.join(d, "Engine")
    if not is_engine_dir(d):
        raise CQError(f"{d} is not an engine directory (expected engine/main.cpp inside)")
    cfg = load_config()
    cfg["engine"] = d
    save_config(cfg)
    print(f"engine: {d}  " + dim(f"(saved in {CONFIG_FILE})"))
    build_engine(d, force=args.rebuild)
    build_bot(os.path.join(d, STARTERS["cpp"]), quiet=True)
    print(green("ready.") + " Next: " + bold("cq new mybot") + " then " + bold("cq run mybot"))


def cmd_build(args):
    eng = find_engine(args.engine)
    build_engine(eng, force=True)
    print(green(f"built {engine_bin(eng)}"))


def cmd_doctor(args):
    ok = True

    def row(good, label, detail=""):
        nonlocal ok
        ok &= bool(good) or good is None
        mark = green("ok ") if good else (yellow("-- ") if good is None else red("!! "))
        print(f"  {mark} {label:<14} {detail}")

    print(bold(f"cq {VERSION}"))
    row(sys.version_info >= (3, 8), "python", sys.version.split()[0])
    row(sys.platform != "win32", "platform", sys.platform + ("  (use WSL)" if sys.platform == "win32" else ""))
    cxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
    row(bool(cxx), "c++ compiler", cxx or "need g++ or clang++")
    row(bool(shutil.which("make")) or None, "make", shutil.which("make") or "optional; used for bots with a Makefile")
    try:
        eng = find_engine(args.engine)
        row(True, "engine", eng)
        b = engine_bin(eng)
        row(not engine_stale(eng) or None, "engine binary", b if not engine_stale(eng) else "missing or out of date (cq run rebuilds it)")
    except CQError as e:
        row(False, "engine", str(e))
    try:
        viewer_assets()
        row(True, "viewer", "bundled")
    except CQError as e:
        row(False, "viewer", str(e))
    return 0 if ok else 1


def cmd_new(args):
    eng = find_engine(args.engine)
    src = os.path.join(eng, STARTERS[ALIASES[args.lang]])
    dst = os.path.abspath(args.dir)
    if os.path.exists(dst) and os.listdir(dst):
        raise CQError(f"{dst} already exists and is not empty")

    def ignore(_d, names):
        return [n for n in names if n in ("bot", "__pycache__") or n.endswith((".o", ".pyc", ".log"))]

    shutil.copytree(src, dst, ignore=ignore, dirs_exist_ok=True)
    print(green(f"created {nice(dst)}") + dim(f"  (from {nice(src)})"))
    for f in sorted(os.listdir(dst)):
        print(dim(f"  {f}"))
    rel = nice(dst)
    print(f"Next: edit it, then {bold('cq run ' + rel)}  (plays the Python starter bot; add an opponent dir or `cpp` to change)")


def cmd_run(args):
    eng = ensure_engine(args)
    names = list(args.bots)
    if len(names) == 1:
        names.append(args.vs)
    if len(names) not in (1, 2, 4):
        raise CQError("a match has 2 or 4 bots (give 1 bot to play it against --vs)")
    bots = [resolve_bot(eng, n) for n in names]
    for b in dict.fromkeys(bots):
        if not args.no_build:
            build_bot(b)
        errors, _ = static_check(b)
        if errors:
            raise CQError(f"{b}:\n  " + "\n  ".join(errors) + "\n(run `cq check` for more)")
    seed = args.seed
    out = new_match_dir([os.path.basename(b) for b in bots], seed)
    res, out = play(eng, bots, seed, engine_args(args), out)
    with open(os.path.join(WORK, "last"), "w") as f:
        f.write(out)
    if args.json:
        res.pop("_stderr", None)
        print(json.dumps({"dir": out, "replay": os.path.join(out, "replay.json"), "results": res,
                          "logs": {str(k): v for k, v in log_files(out).items()}}))
    else:
        if res.get("_stderr"):
            info(dim(res["_stderr"]))
        print_results(res, out)
    if args.open:
        open_viewer(os.path.join(out, "replay.json"), quiet=args.json)
    return 0


def cmd_bench(args):
    eng = ensure_engine(args)
    me = resolve_bot(eng, args.bot)
    opps = [resolve_bot(eng, o) for o in (args.vs or ["python"])]
    for b in dict.fromkeys([me] + opps):
        build_bot(b, quiet=True)
        errors, _ = static_check(b)
        if errors:
            raise CQError(f"{b}:\n  " + "\n  ".join(errors))
    extra = engine_args(args)
    seeds = range(args.first_seed, args.first_seed + args.seeds)
    games = [(o, s, seat) for o in opps for s in seeds for seat in (0, 1)]
    stats = {o: {"w": 0, "l": 0, "d": 0, "score": 0, "opp": 0, "elim": [], "timeouts": 0, "max_ms": 0, "lost_seeds": []} for o in opps}

    def one(g):
        o, s, seat = g
        res, _ = play(eng, [me, o] if seat == 0 else [o, me], s, extra, replay=False)
        return g, res

    info(dim(f"{len(games)} games ({args.seeds} seeds x 2 seats x {len(opps)} opponent{'s' * (len(opps) != 1)}), {args.jobs} at a time ..."))
    done = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as ex:
        for (o, s, seat), res in ex.map(one, games):
            done += 1
            if sys.stderr.isatty():
                print(f"\r  {done}/{len(games)}", end="", file=sys.stderr, flush=True)
            q, r = res["players"][seat], res["players"][1 - seat]
            st = stats[o]
            k = "d" if res["winner"] < 0 else ("w" if res["winner"] == seat else "l")
            st[k] += 1
            st["score"] += q["score"]
            st["opp"] += r["score"]
            st["timeouts"] += q["timeouts"]
            st["max_ms"] = max(st["max_ms"], q["max_ms"])
            if q["eliminated"]:
                st["elim"].append(f"seed {s} seat {seat}: {q['reason']}")
            if k == "l":
                st["lost_seeds"].append(f"{s}{'ab'[seat]}")
    if sys.stderr.isatty():
        print("\r" + " " * 20 + "\r", end="", file=sys.stderr)

    name = os.path.basename(me)
    print(bold(f"{name}") + dim(f"  seeds {seeds.start}..{seeds.stop - 1}, both seats"))
    print(dim(f"  {'opponent':<16} {'W':>3} {'L':>3} {'D':>3} {'win%':>5} {'avg score':>9} {'vs':>6} {'t/o':>4} {'max ms':>6}"))
    for o, st in stats.items():
        n = st["w"] + st["l"] + st["d"]
        pct = 100 * (st["w"] + 0.5 * st["d"]) / n
        col = green if pct >= 60 else red if pct < 40 else yellow
        print(f"  {os.path.basename(o)[:16]:<16} {st['w']:>3} {st['l']:>3} {st['d']:>3} {col(f'{pct:>4.0f}%')} "
              f"{st['score'] / n:>9.0f} {st['opp'] / n:>6.0f} {st['timeouts']:>4} {st['max_ms']:>6}")
        if st["lost_seeds"]:
            print(dim(f"      lost: {' '.join(st['lost_seeds'][:12])}{' ...' if len(st['lost_seeds']) > 12 else ''}"
                      f"   (a = you were p0, b = p1; replay with cq run {args.bot} {os.path.basename(o)} -s SEED)"))
        for e in st["elim"][:5]:
            print(red(f"      eliminated {e}"))
    return 0


def cmd_check(args):
    eng = ensure_engine(args)
    d = resolve_bot(eng, args.bot)
    print(bold(f"checking {nice(d)}"))
    failed = False

    def say(good, msg):
        nonlocal failed
        failed |= good is False
        print(f"  {green('ok ') if good else yellow('-- ') if good is None else red('!! ')} {msg}")

    say(True, f"bot.cmd: {' '.join(bot_command(d)) or '(empty)'}")
    try:
        build_bot(d, quiet=True)
        if os.path.isfile(os.path.join(d, "Makefile")):
            say(True, "make succeeded")
    except CQError as e:
        say(False, str(e))
        return 1
    errors, warnings = static_check(d)
    for e in errors:
        say(False, e)
    for w in warnings:
        say(None, w)
    if errors:
        return 1

    budget = None
    for seed in args.seeds:
        out = tempfile.mkdtemp(prefix="cq_check_")
        try:
            res, _ = play(eng, [d, resolve_bot(eng, args.vs)], seed, ["--turns", str(args.turns)], out, replay=False, timeout=600)
            q = res["players"][0]
            if q["eliminated"]:
                say(False, f"seed {seed}: eliminated — {q['reason']}")
                tail = open(log_files(out).get(0, os.devnull), errors="replace").read().strip().splitlines()[-8:]
                for line in tail:
                    print(dim(f"       | {line}"))
                continue
            budget = budget or turn_budget(res, eng)
            say(True, f"seed {seed}: played {res['turns_played']} turns, {q['spawned']} spawned, mined {q['mined']}, score {q['score']}")
            if q["timeouts"]:
                say(False, f"seed {seed}: {q['timeouts']} timeout(s); max think time {q['max_ms']} ms")
            elif budget and q["max_ms"] > budget * 0.6:
                say(None, f"seed {seed}: slowest turn {q['max_ms']} ms of a {budget} ms budget — the judge machine may be slower")
            g = log_summary(log_files(out).get(0, ""))
            for v in sorted(g.values(), key=lambda v: -v[0])[:5]:
                say(None, f"seed {seed}: engine warning x{v[0]} (first on turn {v[1]}): {v[2]}")
        finally:
            shutil.rmtree(out, ignore_errors=True)
    print(red(bold("problems found")) if failed else green(bold("looks good")))
    return 1 if failed else 0


def turn_budget(res, eng):
    m = re.search(r"int turn_ms\s*=\s*(\d+)", open(os.path.join(eng, "engine", "config.hpp")).read())
    return int(m.group(1)) if m else None


def open_viewer(replay_path, turn=0, no_open=False, out=None, quiet=False, theme="dark"):
    with open(replay_path, encoding="utf-8") as f:
        text = f.read()
    try:
        r = json.loads(text)
        if r.get("format") != "code-conquest-replay":
            raise CQError(f"{replay_path} is not a Code Conquest replay")
    except ValueError:
        raise CQError(f"{replay_path} is not valid JSON")
    name = os.path.basename(os.path.dirname(replay_path)) if os.path.basename(replay_path) == "replay.json" else os.path.basename(replay_path)
    out = out or os.path.join(os.path.dirname(os.path.abspath(replay_path)), "view.html")
    with open(out, "w", encoding="utf-8") as f:
        f.write(viewer_html(text, name, turn, theme))
    url = "file://" + os.path.abspath(out)
    if not quiet:
        info(dim(f"viewer: {out}"))
    if not no_open:
        webbrowser.open(url)
    return out


def cmd_view(args):
    target = args.replay or last_match()
    p = os.path.join(target, "replay.json") if os.path.isdir(target) else target
    if not os.path.isfile(p):
        raise CQError(f"no replay at {p}")
    open_viewer(p, args.turn, args.no_open, args.out, theme=args.theme)


def cmd_logs(args):
    d = args.match or last_match()
    files = log_files(d)
    if not files:
        raise CQError(f"no logs in {d}")
    for p, path in files.items():
        if args.player is not None and p != args.player:
            continue
        print(bold(f"==> p{p}: {nice(path)}"))
        lines = open(path, errors="replace").read().splitlines()
        if args.tail:
            lines = lines[-args.tail:]
        if args.warnings:
            lines = [ln for ln in lines if "engine warning" in ln]
        for ln in lines:
            print(yellow(ln) if "engine warning" in ln else ln)


def cmd_map(args):
    eng = ensure_engine(args)
    cmd = [engine_bin(eng), "--map-only", "-s", str(args.seed)] + engine_args(args) + ["x"] * args.players
    r = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if r.returncode:
        raise CQError(r.stderr.strip())
    print(r.stdout, end="")


def cmd_matches(args):
    root = os.path.join(WORK, "matches")
    ds = sorted(os.listdir(root), key=lambda n: os.path.getmtime(os.path.join(root, n)), reverse=True)[:args.n] if os.path.isdir(root) else []
    if not ds:
        print(dim("no matches yet (cq run BOT)"))
    for name in ds:
        d = os.path.join(root, name)
        try:
            res = json.load(open(os.path.join(d, "results.json")))
            w = res["winner"]
            who = "draw" if w < 0 else res["players"][w]["name"]
            scores = " : ".join(str(q["score"]) for q in res["players"])
            print(f"  {name:<60} {dim('winner')} {who:<14} {dim(scores)}")
        except (OSError, ValueError, KeyError):
            print(f"  {name}  {dim('(incomplete)')}")


# ----------------------------------------------------------------------------- argument parsing

def main(argv=None):
    ap = argparse.ArgumentParser(prog="cq", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version", version=f"cq {VERSION}")
    sub = ap.add_subparsers(dest="cmd", metavar="COMMAND")

    def add(name, fn, help, engine=True, match=False):
        p = sub.add_parser(name, help=help, description=help)
        p.set_defaults(fn=fn)
        if engine:
            p.add_argument("--engine", metavar="DIR", help="engine folder (default: cq setup's, $CQ_ENGINE, or found from here)")
        if match:
            p.add_argument("--turns", type=int, help="number of turns (default from config.hpp)")
            p.add_argument("--size", metavar="WxH", help="map size, e.g. 48 or 48x32")
            p.add_argument("--set", action="append", metavar="KEY=VALUE", help="override any config value (repeatable)")
        return p

    p = add("setup", cmd_setup, "remember the engine folder and build it", engine=False)
    p.add_argument("path", nargs="?", help="the Engine folder (containing engine/main.cpp)")
    p.add_argument("--rebuild", action="store_true", help="rebuild even if up to date")

    add("build", cmd_build, "rebuild the engine binary")
    add("doctor", cmd_doctor, "check that everything cq needs is installed")

    p = add("new", cmd_new, "create a bot folder from a starter bot")
    p.add_argument("dir")
    p.add_argument("--lang", choices=sorted(set(ALIASES)), default="python", type=str.lower)

    p = add("run", cmd_run, "play one match and print the result", match=True)
    p.add_argument("bots", nargs="+", metavar="BOT", help="bot folders, or `python` / `cpp` for the starter bots; 1, 2 or 4")
    p.add_argument("--vs", default="python", metavar="BOT", help="opponent when only one bot is given (default: python starter)")
    p.add_argument("-s", "--seed", type=int, default=1)
    p.add_argument("-o", "--open", action="store_true", help="open the replay in the viewer afterwards")
    p.add_argument("--json", action="store_true", help="print machine-readable JSON (used by the VS Code extension)")
    p.add_argument("--no-build", action="store_true", help="don't run make in bot folders")

    p = add("bench", cmd_bench, "play many seeds from both seats and report the win rate", match=True)
    p.add_argument("bot")
    p.add_argument("--vs", action="append", metavar="BOT", help="opponent (repeatable; default: python starter)")
    p.add_argument("-n", "--seeds", type=int, default=10)
    p.add_argument("--first-seed", type=int, default=1)
    p.add_argument("-j", "--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))

    p = add("check", cmd_check, "sanity-check a bot: bot.cmd, build, and short test games")
    p.add_argument("bot")
    p.add_argument("--vs", default="python", metavar="BOT")
    p.add_argument("--turns", type=int, default=100)
    p.add_argument("--seeds", type=int, nargs="+", default=[1, 2])

    p = add("view", cmd_view, "open a replay in the viewer (default: the last match)", engine=False)
    p.add_argument("replay", nargs="?", help="replay.json or a match folder")
    p.add_argument("-t", "--turn", type=int, default=0, help="start at this turn")
    p.add_argument("--theme", choices=["dark", "light"], default="dark")
    p.add_argument("--out", help="where to write the viewer HTML (default: next to the replay)")
    p.add_argument("--no-open", action="store_true", help="write the HTML but don't open a browser")

    p = add("logs", cmd_logs, "show bots' stderr from a match (default: the last one)", engine=False)
    p.add_argument("match", nargs="?", help="match folder")
    p.add_argument("-p", "--player", type=int, help="only this player index")
    p.add_argument("-n", "--tail", type=int, help="only the last N lines")
    p.add_argument("-w", "--warnings", action="store_true", help="only engine warnings")

    p = add("map", cmd_map, "print the map for a seed", match=True)
    p.add_argument("-s", "--seed", type=int, default=1)
    p.add_argument("-p", "--players", type=int, choices=[2, 4], default=2)

    p = add("matches", cmd_matches, "list recent matches in this folder", engine=False)
    p.add_argument("-n", type=int, default=15)

    args = ap.parse_args(argv)
    if not getattr(args, "fn", None):
        ap.print_help()
        return 0
    try:
        return args.fn(args) or 0
    except CQError as e:
        info(red("error: ") + str(e))
        return 1
    except subprocess.TimeoutExpired:
        info(red("error: ") + "the engine did not finish in time")
        return 1
    except KeyboardInterrupt:
        return 130


if __name__ == "__main__":
    sys.exit(main())
