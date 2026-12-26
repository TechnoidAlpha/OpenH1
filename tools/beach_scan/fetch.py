#!/usr/bin/env python3
"""Poly Haven's CC0 stone models, 1K glTF (geometry is the same at every resolution; only the
textures differ), each into <out>/<id>/. Usage: fetch.py <out dir> <id>..."""
import json
import os
import sys
import urllib.request

UA = {"User-Agent": "goath1-asset-survey"}
out = sys.argv[1]


def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=120) as r:
        return r.read()


for aid in sys.argv[2:]:
    files = json.loads(get(f"https://api.polyhaven.com/files/{aid}"))
    g = files["gltf"]
    res = "1k" if "1k" in g else sorted(g)[0]
    ent = g[res]["gltf"]
    d = os.path.join(out, aid)
    os.makedirs(d, exist_ok=True)
    name = os.path.basename(ent["url"])
    open(os.path.join(d, name), "wb").write(get(ent["url"]))
    for rel, inc in ent.get("include", {}).items():
        if not (rel.endswith(".bin") or "_diff_" in rel or "_arm_" in rel or "_rough_" in rel):
            continue  # geometry, albedo and AO/roughness/metal: the per-vertex attributes come from these
        p = os.path.normpath(os.path.join(d, rel))
        assert p.startswith(os.path.normpath(d) + os.sep), rel
        if os.path.exists(p):
            continue
        os.makedirs(os.path.dirname(p), exist_ok=True)
        open(p, "wb").write(get(inc["url"]))
    print(aid, res, name)
