#!/usr/bin/env python3
"""Context indexer for gnu-sel4 (cloud branch).

Run before (--phase pre) and after (--phase post) each prompt/task to index:
- files (line counts, >500-line rule violations)
- functions & top-level variables
- dependency chains (#include, Python imports, Make includes)
- compilation errors & test suite results (via --build-log / --test-log or saved state)
"""
import argparse
import json
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "contexto_indice.json"
PROMPTS_LOG = ROOT / "tools" / "prompts_log.jsonl"
STATE_FILE = ROOT / "tools" / "indexer_state.json"

MAX_LINES_RULE = 500
IGNORE_PREFIXES = (
    ".git/", ".cache/", "third_party/", "projects/gnu-sel4/build",
    "projects/gnu-sel4/ports/wayland/gen/",
    "projects/gnu-sel4/vm/rootfs/out",
)
SKIP_KEYWORDS = {"if", "for", "while", "switch", "return", "sizeof", "else"}

C_FUNC_RE = re.compile(
    r"^(?:static\s+)?(?:inline\s+)?[\w\s\*]+?\b([a-zA-Z_]\w*)\s*\([^;]*\)\s*(?:\{|;)",
    re.M,
)
C_VAR_RE = re.compile(
    r"^(?:static\s+)?(?:const\s+)?(?:volatile\s+)?(?:unsigned\s+|signed\s+)?"
    r"(?:struct\s+\w+|enum\s+\w+|[\w]+(?:\s*\*+)?)\s+([a-zA-Z_]\w*)"
    r"(?:\s*\[[^\]]*\])?\s*(?:=|;)",
    re.M,
)
C_INC_RE = re.compile(r'^\s*#\s*include\s+[<"]([^>"]+)[>"]', re.M)
PY_FUNC_RE = re.compile(r"^(?:def|class)\s+([a-zA-Z_]\w*)", re.M)
PY_VAR_RE = re.compile(r"^([A-Z_][A-Z0-9_]*|[a-z_]\w*)\s*(?::[^=]+)?=", re.M)
PY_IMP_RE = re.compile(r"^(?:from\s+([\w.]+)\s+import|import\s+([\w.,\s]+))", re.M)
MK_VAR_RE = re.compile(r"^([A-Za-z_][A-Za-z0-9_]*)\s*(?::=|\?=|\+=|=)", re.M)
MK_INC_RE = re.compile(r"^-?include\s+(.+)$", re.M)
ERR_RE = re.compile(r"^(.+?:\d+(?::\d+)?:\s*(?:fatal\s+)?error:.+)$", re.M)


def run_cmd(cmd):
    try:
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=5)
        return r.stdout.strip() if r.returncode == 0 else ""
    except Exception:
        return ""


def should_skip(rel_str):
    return any(rel_str.startswith(p) for p in IGNORE_PREFIXES)


def unique_keep_order(items, limit=60):
    seen, out = set(), []
    for item in items:
        if item and item not in seen:
            seen.add(item)
            out.append(item)
            if len(out) >= limit:
                break
    return out


def extract_c(txt):
    funcs = [m.group(1) for m in C_FUNC_RE.finditer(txt) if m.group(1) not in SKIP_KEYWORDS]
    vars_ = [m.group(1) for m in C_VAR_RE.finditer(txt) if m.group(1) not in SKIP_KEYWORDS]
    deps = [m.group(1) for m in C_INC_RE.finditer(txt)]
    return unique_keep_order(funcs), unique_keep_order(vars_), unique_keep_order(deps)


def extract_py(txt):
    funcs = [m.group(1) for m in PY_FUNC_RE.finditer(txt)]
    vars_ = [m.group(1) for m in PY_VAR_RE.finditer(txt)]
    deps = []
    for m in PY_IMP_RE.finditer(txt):
        if m.group(1):
            deps.append(m.group(1))
        elif m.group(2):
            deps.extend(x.strip().split(" as ")[0] for x in m.group(2).split(","))
    return unique_keep_order(funcs), unique_keep_order(vars_), unique_keep_order(deps)


def extract_mk(txt):
    vars_ = [m.group(1) for m in MK_VAR_RE.finditer(txt)]
    deps = [m.group(1).strip() for m in MK_INC_RE.finditer(txt)]
    return [], unique_keep_order(vars_), unique_keep_order(deps)


def load_state():
    if STATE_FILE.exists():
        try:
            return json.loads(STATE_FILE.read_text(encoding="utf-8"))
        except Exception:
            pass
    return {"build": {"status": "unknown", "errors": []}, "tests": {"status": "unknown", "summary": []}}


def parse_build_log(path_str):
    p = Path(path_str)
    if not p.exists():
        return {"status": "missing_log", "errors": [], "log": path_str}
    txt = p.read_text(errors="ignore")
    errs = ERR_RE.findall(txt)[:50]
    make_errs = [l for l in txt.splitlines() if "make:" in l and ("Error" in l or "***" in l)][:20]
    all_errs = unique_keep_order(errs + make_errs, limit=50)
    return {
        "status": "failed" if all_errs else "ok",
        "error_count": len(all_errs),
        "errors": all_errs,
        "updated_at": datetime.now(timezone.utc).isoformat(),
    }


def parse_test_log(path_str):
    p = Path(path_str)
    if not p.exists():
        return {"status": "missing_log", "summary": [], "log": path_str}
    lines = p.read_text(errors="ignore").splitlines()
    hits = [l for l in lines if any(k in l for k in ("PASS", "FAIL", "ERROR", "passed", "failed", "OK"))][-40:]
    failed = any("FAIL" in l or "ERROR" in l for l in hits)
    return {
        "status": "failed" if failed else "ok",
        "summary": hits,
        "updated_at": datetime.now(timezone.utc).isoformat(),
    }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--phase", choices=("pre", "post"), default="post")
    ap.add_argument("--prompt", default="")
    ap.add_argument("--build-log", default="")
    ap.add_argument("--test-log", default="")
    ap.add_argument("--local", default="")
    args = ap.parse_args()

    prompt_text = args.prompt or args.local
    if prompt_text:
        PROMPTS_LOG.parent.mkdir(parents=True, exist_ok=True)
        entry = {"ts": datetime.now(timezone.utc).isoformat(), "phase": args.phase, "prompt": prompt_text}
        with PROMPTS_LOG.open("a", encoding="utf-8") as f:
            f.write(json.dumps(entry, ensure_ascii=False) + "\n")

    state = load_state()
    if args.build_log:
        state["build"] = parse_build_log(args.build_log)
    if args.test_log:
        state["tests"] = parse_test_log(args.test_log)
    if args.build_log or args.test_log:
        STATE_FILE.write_text(json.dumps(state, indent=2, ensure_ascii=False))

    files_index, over_500, dep_graph = [], [], {}
    for p in sorted(ROOT.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(ROOT).as_posix()
        if should_skip(rel) or rel == "contexto_indice.json":
            continue
        if p.suffix not in {".c", ".h", ".py", ".sh", ".mk"} and p.name not in {"Makefile", "TODO.md"}:
            continue
        try:
            txt = p.read_text(errors="ignore")
        except Exception:
            continue

        lines = txt.count("\n") + 1
        funcs, vars_, deps = [], [], []
        if p.suffix in {".c", ".h"}:
            funcs, vars_, deps = extract_c(txt)
        elif p.suffix == ".py":
            funcs, vars_, deps = extract_py(txt)
        elif p.suffix == ".mk" or p.name == "Makefile":
            funcs, vars_, deps = extract_mk(txt)

        if deps:
            dep_graph[rel] = deps
        if lines > MAX_LINES_RULE and p.suffix in {".c", ".h", ".py", ".sh", ".mk"}:
            over_500.append({"path": rel, "lines": lines})

        files_index.append({
            "path": rel,
            "lines": lines,
            "over_500": lines > MAX_LINES_RULE,
            "bytes": p.stat().st_size,
            "functions": funcs,
            "variables": vars_,
            "depends_on": deps,
        })

    recent_prompts = []
    if PROMPTS_LOG.exists():
        for line in PROMPTS_LOG.read_text(encoding="utf-8", errors="ignore").splitlines()[-15:]:
            if line.strip():
                try:
                    recent_prompts.append(json.loads(line))
                except Exception:
                    pass

    data = {
        "generated_at": datetime.now(timezone.utc).isoformat(),
        "phase": args.phase,
        "rules": {"max_lines_per_file": MAX_LINES_RULE, "violations": over_500},
        "arch_focus": {"target": "x86_64", "deferred_parity": "aarch64"},
        "git": {
            "branch": run_cmd(["git", "rev-parse", "--abbrev-ref", "HEAD"]),
            "last_commit": run_cmd(["git", "log", "-1", "--oneline"]),
            "changed_files": [l for l in run_cmd(["git", "status", "--short"]).splitlines() if l.strip()],
        },
        "build": state.get("build", {}),
        "tests": state.get("tests", {}),
        "dependencies": dep_graph,
        "recent_prompts": recent_prompts,
        "files": files_index,
    }
    OUT.write_text(json.dumps(data, indent=2, ensure_ascii=False))
    print(
        f"[{args.phase}] {OUT.name}: {len(files_index)} archivos, "
        f"{len(over_500)} >{MAX_LINES_RULE}L, build={data['build'].get('status')}, "
        f"tests={data['tests'].get('status')}"
    )


if __name__ == "__main__":
    main()
