#!/usr/bin/env python3
# logs.py [session ...]: reads the test sessions' logs (wasmkit/logs, written by serve.py) and
# tells for each how it went: boot time, frames and latency, failures. No argument: the last 5.
# SPDX-License-Identifier: BSD-2-Clause
import glob, json, os, sys
d = os.environ.get("WK_LOGS", os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "logs"))
files = sys.argv[1:] or sorted(glob.glob(os.path.join(d, "*.jsonl")), key=os.path.getmtime)[-5:]
for f in files:
    ev = [json.loads(l) for l in open(f)]
    start = next((e for e in ev if e["ev"] == "start"), {})
    boot = next((e for e in ev if e["ev"] == "boot"), {})
    st = [e for e in ev if e["ev"] == "stats"]
    bad = [e for e in ev if e["ev"] in ("js-error", "js-rejection", "pd-error", "proc-error", "server")]
    print(f"== {os.path.basename(f)}  test={start.get('test') or '-'} {start.get('url','')}  {start.get('ua','')[:60]}")
    print(f"   boot {boot.get('ms','?')} ms, {len(ev)} events, {len(st)} stat windows, spawns {sum(e['ev']=='spawn' for e in ev)}")
    for e in st[-6:]:
        print(f"   t={e['t']//1000:>4}s raf {e['raf']:>3}/s drawn {e['drawn']:>3}/s  move {e['move']:>4} click {e['click']} key {e['key']}"
              f"  latency p50 {e['lat_p50']} p95 {e['lat_p95']} max {e['lat_max']} ms (n={e['lat_n']})")
    for e in bad[:20]:
        print(f"   !! t={e['t']//1000}s {e['ev']}: {e.get('msg') or e.get('line') or e}")
