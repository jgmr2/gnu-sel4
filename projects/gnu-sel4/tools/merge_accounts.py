#!/usr/bin/env python3
"""Adds accounts to /etc/passwd, /etc/group or /etc/shadow without touching the ones there.

    merge_accounts.py KIND BASE EXTRA OUT

KIND is passwd, group or shadow. Lines of EXTRA whose name (first field) BASE lacks are
appended; for group, the members of a group both have are joined. OUT is written only when
something changed (and removed otherwise), so the caller knows whether to install it.
SPDX-License-Identifier: BSD-2-Clause
"""
import os
import sys


def main():
    kind, base, extra, out = sys.argv[1:5]
    lines = open(base).read().splitlines()
    names = {l.split(":")[0]: i for i, l in enumerate(lines) if l and not l.startswith("#")}
    changed = False
    for l in open(extra).read().splitlines():
        if not l or l.startswith("#"):
            continue
        f = l.split(":")
        if f[0] not in names:
            names[f[0]] = len(lines)
            lines.append(l)
            changed = True
        elif kind == "group":
            g = lines[names[f[0]]].split(":")
            have = [m for m in g[3].split(",") if m] if len(g) > 3 else []
            add = [m for m in f[3].split(",") if m and m not in have]
            if add:
                g += [""] * (4 - len(g))
                g[3] = ",".join(have + add)
                lines[names[f[0]]] = ":".join(g)
                changed = True
    if changed:
        with open(out, "w") as o:
            o.write("\n".join(lines) + "\n")
    elif os.path.exists(out):
        os.remove(out)


if __name__ == "__main__":
    main()
