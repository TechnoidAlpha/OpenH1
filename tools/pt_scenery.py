"""Offline scenery compiler. See docs/scenery-pipeline.md."""
import argparse
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import time

from scenery import bake


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("build", "check", "preview"))
    parser.add_argument("maps", type=Path, nargs="+")
    parser.add_argument("--pick", nargs="+", default=[], metavar="MAP:TAG")
    parser.add_argument("--out", type=Path, default=Path("build/scenery"))
    parser.add_argument("--jobs", type=int, choices=range(1, 5), default=2)
    args = parser.parse_args()
    start = time.monotonic()
    if len({p.stem.lower() for p in args.maps}) != len(args.maps):
        parser.error("map names must be unique in one output folder")

    def process(path):
        pack, state = bake.run(path, args.out, args.action != "build")
        print(state, bake.summary(pack), flush=True)
        return pack

    with ThreadPoolExecutor(args.jobs) as pool:
        packs = list(pool.map(process, sorted(args.maps)))
    if args.action == "preview":
        from scenery.preview import gallery
        gallery(args.out, sorted(args.maps), packs, args.pick)
    print(f"{len(packs)} maps in {time.monotonic() - start:.2f} s")


if __name__ == "__main__":
    main()
