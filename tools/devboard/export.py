"""Exports the repo's development state for the dev board (tools/devboard/index.html).

Reads only local files and git: the last CTest log (or a fresh run with --run-tests),
docs/security/findings.json, docs/ROADMAP.md, docs/DEPENDENCIES.md and git history.
Writes tools/devboard/data.js (gitignored), which index.html loads straight from disk, so
the board opens with a double-click (file://, no server). Nothing here touches the network.

Usage: python -I tools/devboard/export.py [--run-tests] [--watch SECONDS]
  --run-tests  run ctest and the Qt test binaries first (otherwise the last ctest log is read)
  --watch N    re-export every N seconds; an open board picks the changes up by itself
"""

import argparse
import datetime as dt
import json
import pathlib
import re
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

ROOT = pathlib.Path(__file__).resolve().parents[2]
OUT_DIR = ROOT / "local" / "devboard"
BUILD = ROOT / "build" / "win-debug"
QT_BINARIES = {"ytm_app_tests": "App", "ytm_qml_tests": "QML"}


def git(*args, cwd=ROOT):
    """Runs git and returns stdout as text ('' on failure)."""
    try:
        return subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True, encoding="utf-8", check=True).stdout
    except (subprocess.CalledProcessError, FileNotFoundError):
        return ""


def demojibake(text):
    """Repairs UTF-8 that was once decoded as cp1252 (e.g. a mangled arrow)."""
    if "â" not in text and "Ã" not in text:
        return text
    try:
        return text.encode("cp1252").decode("utf-8")
    except (UnicodeEncodeError, UnicodeDecodeError):
        return text


# --- Tests -----------------------------------------------------------------------

def suite_areas():
    """Maps a GoogleTest suite name to the tests/ subfolder that defines it."""
    areas = {}
    pattern = re.compile(r"^\s*TEST(?:_F|_P)?\(\s*(\w+)\s*,", re.M)
    for path in (ROOT / "tests").rglob("*.cpp"):
        rel = path.relative_to(ROOT / "tests").parts
        area = rel[1] if rel[0] == "engine" and len(rel) > 2 else rel[0].capitalize()
        for suite in pattern.findall(path.read_text(encoding="utf-8", errors="replace")):
            areas.setdefault(suite, area)
    return areas


def classify(name):
    """Unit, fixture (recorded data) or live (real account / network) test."""
    test = name.split(".", 1)[-1]
    if test.startswith("LIVE_"):
        return "live"
    if test.startswith("FIXTURE_"):
        return "fixture"
    return "unit"


def parse_junit(path, area):
    """Per-case rows from a Qt Test JUnit report (written by --run-tests)."""
    if not path.exists():
        return []
    rows = []
    for case in ET.parse(path).getroot().iter("testcase"):
        name = case.get("name", "")
        if name in ("initTestCase", "cleanupTestCase"):
            continue
        if case.find("failure") is not None or case.find("error") is not None:
            status = "failed"
        elif case.find("skipped") is not None:
            status = "skipped"
        else:
            status = "passed"
        suite = case.get("classname", area)
        rows.append({"name": f"{suite}.{name}", "suite": suite, "area": area, "kind": "unit", "status": status,
                     "seconds": float(case.get("time") or 0)})
    return rows


def parse_ctest_log(log_path, areas):
    """Turns CTest's LastTest.log into one row per test (Qt binaries expanded per case)."""
    text = log_path.read_text(encoding="utf-8", errors="replace")
    rows = []
    starts = list(re.finditer(r"^\d+/\d+ Testing: (\S+)", text, re.M))
    for index, head in enumerate(starts):
        block = text[head.start():starts[index + 1].start() if index + 1 < len(starts) else len(text)]
        name = head.group(1)
        passed = "Test Passed." in block
        seconds = float(m.group(1)) if (m := re.search(r"Test time =\s*([\d.]+) sec", block)) else 0.0
        if name in QT_BINARIES:
            cases = parse_junit(OUT_DIR / f"{name}.xml", QT_BINARIES[name])
            if cases:
                rows.extend(cases)
            else:
                rows.append({"name": name, "suite": name, "area": QT_BINARIES[name], "kind": "unit",
                             "status": "passed" if passed else "failed", "seconds": round(seconds, 3)})
            continue
        suite = name.split(".")[0]
        status = "skipped" if "[  SKIPPED ]" in block else ("passed" if passed else "failed")
        rows.append({"name": name, "suite": suite, "area": areas.get(suite, "Other"), "kind": classify(name),
                     "status": status, "seconds": round(seconds, 3)})
    started = re.search(r"Start testing: (.+)", text)
    return rows, started.group(1).strip() if started else ""


def export_tests(run):
    """Optionally runs ctest and the Qt binaries (JUnit), then parses the results."""
    if run:
        try:
            subprocess.run(["ctest", "--preset", "win-debug"], cwd=ROOT, stdout=subprocess.DEVNULL)
        except FileNotFoundError:
            print("ctest is not on PATH: run tools/devboard/refresh.ps1 (it loads the dev shell), or dot-source tools/dev-shell.ps1 first")
        for binary in QT_BINARIES:
            exe = BUILD / "app" / f"{binary}.exe"
            if exe.exists():
                subprocess.run([str(exe), "-o", f"{OUT_DIR / (binary + '.xml')},junitxml"], cwd=exe.parent,
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    log = BUILD / "Testing" / "Temporary" / "LastTest.log"
    if not log.exists():
        return [], ""
    return parse_ctest_log(log, suite_areas())


def export_growth():
    """Number of tests at every commit of the current branch (first parent), cached by sha."""
    cache_path = OUT_DIR / "growth-cache.json"
    try:
        cache = json.loads(cache_path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        cache = {}
    count = lambda out: sum(int(l.rsplit(":", 1)[1]) for l in out.splitlines() if ":" in l)
    rows = []
    for line in reversed(git("log", "--first-parent", "--date=iso-strict", "--format=%H %ad").splitlines()):
        sha, date = line.split(" ", 1)
        if sha not in cache:
            cache[sha] = (count(git("grep", "-c", "-E", r"^\s*TEST(_F|_P)?\(", sha, "--", "tests"))
                          + count(git("grep", "-c", "-E", r"function test_", sha, "--", "tests/qml"))
                          + count(git("grep", "-c", "-E", r"^    void \w+\(\) \{", sha, "--", "tests/app")))
        rows.append({"sha": sha[:7], "date": date, "tests": cache[sha]})
    cache_path.write_text(json.dumps(cache), encoding="utf-8")
    return rows


# --- Roadmap ---------------------------------------------------------------------

def export_roadmap():
    """One row per checkbox: phase, item id, title, done, nesting depth."""
    rows, phase, phase_title, milestone = [], None, "", ""
    heading = re.compile(r'^## Phase (\d+):\s*(.+?)(?:\s*→\s*(?:Milestone\s+)?(M\d+)\s*"([^"]+)")?(?:\s*\*.*)?$')
    for raw in (ROOT / "docs" / "ROADMAP.md").read_text(encoding="utf-8").splitlines():
        line = demojibake(raw)
        if h := heading.match(line):
            phase, phase_title = int(h.group(1)), h.group(2).strip()
            milestone = " ".join(filter(None, [h.group(3), h.group(4)]))
            continue
        if line.startswith("## "):
            phase = None
            continue
        if phase is None:
            continue
        if c := re.match(r"^(\s*)- \[([ xX])\]\s*(?:\*\*)?([\d.]+\w*)?(?:\*\*)?\s*(.*)$", line):
            title = re.sub(r"[*`]", "", c.group(4)).strip()
            title = re.split(r"(?<=[a-z)])[:.](?:\s|$)", title, maxsplit=1)[0][:120] if title else ""
            rows.append({"phase": phase, "phaseTitle": phase_title, "milestone": milestone, "item": c.group(3) or "",
                         "title": title, "done": c.group(2).lower() == "x", "depth": len(c.group(1).replace("\t", "  ")) // 2})
    return rows


def export_future():
    """Future considerations (`## Future consideration F<n>: …`): parked work, not counted as progress."""
    out, cur = [], None
    heading = re.compile(r'^## Future consideration (F\d+):\s*(.+?)(?:\s*→.*)?$')
    for raw in (ROOT / "docs" / "ROADMAP.md").read_text(encoding="utf-8").splitlines():
        line = demojibake(raw)
        if h := heading.match(line):
            cur = {"id": h.group(1), "title": re.sub(r"[*`]", "", h.group(2)).strip()[:120], "done": 0, "total": 0, "note": ""}
            out.append(cur)
            continue
        if line.startswith("## ") or line.startswith("# "):
            cur = None
            continue
        if cur is None:
            continue
        if line.startswith("> ") and not cur["note"]:
            cur["note"] = re.sub(r"[*`]", "", line[2:]).strip()[:300]
        if c := re.match(r"^\s*- \[([ xX])\]", line):
            cur["total"] += 1
            cur["done"] += c.group(1).lower() == "x"
    return out


# --- Commits and in-flight work --------------------------------------------------

def export_commits():
    """Every commit on our branches with its Conventional Commit type and scope."""
    refs = [r for r in git("for-each-ref", "--format=%(refname:short)", "refs/heads").split() if not r.startswith("worktree-")]
    rows, seen = [], set()
    for line in git("log", "--date=iso-strict", "--format=%H%x1f%ad%x1f%s", *refs).splitlines():
        sha, date, subject = (line.split("\x1f") + ["", ""])[:3]
        if sha in seen:
            continue
        seen.add(sha)
        m = re.match(r"^(\w+)(?:\(([^)]+)\))?!?:\s*(.*)$", subject)
        rows.append({"sha": sha[:7], "date": date[:10], "time": date, "type": m.group(1) if m else "other",
                     "scope": (m.group(2) or "") if m else "", "subject": (m.group(3) if m else subject)[:140]})
    return rows


def export_work():
    """In-flight worktrees (parallel agents): commits ahead and files being changed."""
    rows = []
    current = git("rev-parse", "--abbrev-ref", "HEAD").strip()
    for block in git("worktree", "list", "--porcelain").strip().split("\n\n"):
        fields = dict(l.split(" ", 1) for l in block.splitlines() if " " in l)
        path, branch = fields.get("worktree", ""), fields.get("branch", "").replace("refs/heads/", "")
        if not branch.startswith("worktree-"):
            continue
        base = git("merge-base", branch, current).strip()
        ahead = git("log", "--format=%s", f"{base}..{branch}").splitlines() if base else []
        changed = git("status", "--short", cwd=path).splitlines()
        areas = sorted({"/".join(c[3:].strip('"').split("/")[:2]) for c in changed})
        rows.append({"worker": "agent " + branch.split("-")[-1][:6], "commits": len(ahead), "changedFiles": len(changed),
                     "lastCommit": ahead[0][:120] if ahead else "", "areas": ", ".join(areas)[:240]})
    return rows


# --- Dependencies ----------------------------------------------------------------

def export_dependencies():
    """Latest audit row per dependency from docs/DEPENDENCIES.md tables."""
    deps, audit = {}, "2026-11-25"
    for raw in (ROOT / "docs" / "DEPENDENCIES.md").read_text(encoding="utf-8").splitlines():
        line = demojibake(raw)
        if a := re.match(r"^## Audit (\d{4}-\d{2}-\d{2})", line):
            audit = a.group(1)
        if not line.startswith("| **"):
            continue
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        name = re.sub(r"\*\*(.+?)\*\*.*", r"\1", cells[0]).strip()
        verdict_raw = re.sub(r"[*`]", "", cells[-1])
        verdict = re.match(r"\s*(USE WITH CONDITIONS|USE|SKIP|REPLACE|AVOID)", verdict_raw)
        deps[name] = {"name": name, "pin": re.sub(r"[*`]", "", cells[1])[:90],
                      "verdict": verdict.group(1) if verdict else verdict_raw.split(":")[0][:30].strip(),
                      "audited": audit, "cves": re.sub(r"[*`]", "", cells[-3] if len(cells) >= 5 else "")[:220]}
    return list(deps.values())


def export_needs_you():
    """Rows of docs/NEEDS_YOU.md: what is waiting on the user."""
    try:
        text = (ROOT / "docs" / "NEEDS_YOU.md").read_text(encoding="utf-8")
    except OSError:
        return []
    rows = []
    for line in text.splitlines():
        cells = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cells) != 6 or cells[0].lower() not in ("open", "waiting", "done"):
            continue
        clean = lambda v, n: re.sub(r"[*`]", "", v)[:n]
        rows.append({"status": cells[0].lower(), "kind": clean(cells[1], 20), "ask": clean(cells[2], 300),
                     "unblocks": clean(cells[3], 240), "area": clean(cells[4], 40), "since": clean(cells[5], 10)})
    return rows


def export_ci():
    """The latest local CI run (tools/ci/run-ci.ps1 writes local/ci/latest.json), or None."""
    path = ROOT / "local" / "ci" / "latest.json"
    if not path.exists():
        return None
    try:
        run = json.loads(path.read_text(encoding="utf-8-sig"))
    except (OSError, ValueError):
        return None
    return {
        "status": run.get("status", ""),
        "sha": (run.get("sha") or "")[:8],
        "branch": run.get("branch", ""),
        "finished": run.get("finished") or run.get("started", ""),
        "tests": run.get("tests"),
        "steps": [{"name": s.get("name", ""), "status": s.get("status", ""), "seconds": s.get("seconds", 0)} for s in run.get("steps") or []],
    }


def export_once(run_tests):
    """Collects everything and writes tools/devboard/data.js atomically."""
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    tests, tested_at = export_tests(run_tests)
    try:
        findings = json.loads((ROOT / "docs" / "security" / "findings.json").read_text(encoding="utf-8"))["findings"]
    except (OSError, ValueError, KeyError):
        findings = []  # mid-merge (conflict markers) or missing: show none rather than stop the watcher
    keys = ("id", "milestone", "area", "severity", "status", "kind", "title", "technique", "fix", "commit")
    board = {
        "generated": dt.datetime.now().astimezone().isoformat(timespec="seconds"),
        "testedAt": tested_at,
        "branch": git("rev-parse", "--abbrev-ref", "HEAD").strip(),
        "head": git("rev-parse", "--short", "HEAD").strip(),
        "tests": tests,
        "findings": [{k: f.get(k, "") for k in keys} for f in findings],
        "roadmap": export_roadmap(),
        "future": export_future(),
        "commits": export_commits(),
        "work": export_work(),
        "dependencies": export_dependencies(),
        "growth": export_growth(),
        "ci": export_ci(),
        "needsYou": export_needs_you(),
    }
    target = ROOT / "tools" / "devboard" / "data.js"
    temp = target.with_name("data.tmp")
    temp.write_text("window.DEVBOARD = " + json.dumps(board, ensure_ascii=False, separators=(",", ":")) + ";\n",
                    encoding="utf-8", newline="\n")
    for attempt in range(10):  # an open board never reads half a file
        try:
            temp.replace(target)
            break
        except PermissionError:  # a reader (the board, an indexer, Diversion) holds data.js for a moment
            if attempt == 9:
                print("data.js is locked; skipped this refresh")
                return
            time.sleep(0.3)
    sizes = ", ".join(f"{k} {len(v)}" for k, v in board.items() if isinstance(v, list))
    print(f"{board['generated']}: {sizes}")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--run-tests", action="store_true")
    parser.add_argument("--watch", type=int, default=0, metavar="SECONDS")
    args = parser.parse_args()
    export_once(args.run_tests)
    while args.watch > 0:
        time.sleep(args.watch)
        export_once(False)
    return 0


if __name__ == "__main__":
    sys.exit(main())
