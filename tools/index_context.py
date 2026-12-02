#!/usr/bin/env python3
import json
import re
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "contexto_indice.json"
PROMPTS_LOG = ROOT / "tools" / "prompts_log.jsonl"

IGNORE_PREFIXES = (
    ".git/", ".cache/", "third_party/", "projects/gnu-sel4/build",
    "projects/gnu-sel4/ports/wayland/gen/",
    "projects/gnu-sel4/vm/rootfs/out",
)

C_SYM = re.compile(r"^(?:static\s+)?(?:inline\s+)?[\w\s\*]+?\b([a-zA-Z_]\w*)\s*\([^;]*\)\s*(?:\{|;)", re.M)
PY_SYM = re.compile(r"^(?:def|class)\s+([a-zA-Z_]\w*)", re.M)

def run_cmd(cmd):
    try:
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, timeout=5)
        return r.stdout.strip() if r.returncode == 0 else ""
    except Exception:
        return ""

def should_skip(rel_str):
    return any(rel_str.startswith(p) for p in IGNORE_PREFIXES)

if len(sys.argv) >= 3 and sys.argv[1] == "--local":
    PROMPTS_LOG.parent.mkdir(parents=True, exist_ok=True)
    with PROMPTS_LOG.open("a", encoding="utf-8") as f:
        f.write(json.dumps({"ts": datetime.now(timezone.utc).isoformat(), "prompt": sys.argv[2], "scope": "local"}, ensure_ascii=False) + "\n")

files_index = []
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
    syms = []
    if p.suffix in {".c", ".h"}:
        for m in C_SYM.finditer(txt):
            s = m.group(1)
            if s and s not in {"if", "for", "while", "switch", "return"} and s not in syms:
                syms.append(s)
    elif p.suffix == ".py":
        for m in PY_SYM.finditer(txt):
            s = m.group(1)
            if s and s not in syms:
                syms.append(s)
    files_index.append({"path": rel, "lines": txt.count("\n") + 1, "bytes": p.stat().st_size, "symbols": syms[:40]})

recent_prompts = []
if PROMPTS_LOG.exists():
    for line in PROMPTS_LOG.read_text(encoding="utf-8", errors="ignore").splitlines()[-15:]:
        if line.strip():
            try:
                recent_prompts.append(json.loads(line))
            except Exception:
                pass

gh_runs = []
gh_out = run_cmd(["gh", "run", "list", "--limit", "5", "--json", "databaseId,name,status,conclusion,headBranch,createdAt"])
if gh_out:
    try:
        gh_runs = json.loads(gh_out)
    except Exception:
        pass

last_ts = run_cmd(["git", "log", "-1", "--format=%cI"])
local_prompts = []
if PROMPTS_LOG.exists() and last_ts:
    cut = datetime.fromisoformat(last_ts)
    for line in PROMPTS_LOG.read_text(encoding="utf-8", errors="ignore").splitlines():
        try:
            e = json.loads(line)
            if e.get("scope") == "local" and datetime.fromisoformat(e["ts"]) > cut:
                local_prompts.append(e)
        except Exception:
            pass

data = {
    "local": {
        "nota": "LOCAL: cambios en ARM64 (qemu-arm) sin commit/push hasta visto bueno.",
        "desde_commit": run_cmd(["git", "log", "-1", "--oneline"]),
        "diff_stat": [l for l in run_cmd(["git", "diff", "HEAD", "--stat"]).splitlines() if l.strip()],
        "untracked": [l for l in run_cmd(["git", "ls-files", "--others", "--exclude-standard"]).splitlines() if l.strip()],
        "prompts": local_prompts[-15:],
    },
    "generated_at": datetime.now(timezone.utc).isoformat(),
    "git": {
        "branch": run_cmd(["git", "rev-parse", "--abbrev-ref", "HEAD"]),
        "last_commit": run_cmd(["git", "log", "-1", "--oneline"]),
        "last_commit_files": [l for l in run_cmd(["git", "diff-tree", "--no-commit-id", "--name-status", "-r", "HEAD"]).splitlines() if l.strip()],
        "changed_files": [l for l in run_cmd(["git", "status", "--short"]).splitlines() if l.strip()],
    },
    "recent_prompts": recent_prompts,
    "gh_recent_runs": gh_runs,
    "files": files_index,
}

OUT.write_text(json.dumps(data, indent=2, ensure_ascii=False))
print(f"Generado {OUT.name} ({len(files_index)} archivos, {len(recent_prompts)} prompts)")
