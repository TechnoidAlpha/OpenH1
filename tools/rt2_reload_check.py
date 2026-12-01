#!/usr/bin/env python3
"""rt2_reload_check.py: a reload (rt_reload) must leave a replay in a fresh start's state.

One replay service of a recording (a picture run: the GPU shared, never timed), with glibc's heap checks on
(MALLOC_CHECK_=3, MALLOC_PERTURB_): the moment's frames played fresh, then after a reload to other kernels
(HALO_LT_DI=old, which makes and draws other pipelines) and back, then after a second reload of the build's own
kernels. Each play's light-pass work (rt_frames "work": every draw's kernel, target formats, rectangle and control
words, in order) must be the fresh play's, and the replay must still be running (a heap error ends it).
The bench's timings and pictures after a reload are a fresh start's only if this passes.

    tools/rt2_reload_check.py --build local/<ref> --recording <name> [--host 5900x] [--frames 4]
"""

import argparse
import difflib
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rt2_bench  # noqa: E402
import rt2_scorecard  # noqa: E402

HEAP = ["MALLOC_CHECK_=3", "MALLOC_PERTURB_=165"]


def play(service, first, count):
    reply = service.ask({"cmd": "rt_frames", "n": first, "count": count, "last": 1, "work": True})
    return reply.get("work") or "", (reply.get("stats") or {}).get("mean")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--build", required=True, help="a goat-rig build with the replay (local/<name>, a branch)")
    parser.add_argument("--recording", required=True, help="a workbench recording (~/dev/rt2-recordings.md)")
    parser.add_argument("--host", default="5900x")
    parser.add_argument("--frames", type=int, default=4, help="frames played up to the moment each time")
    parser.add_argument("--replay", help="the replay's path on the rig (default: the build's)")
    args = parser.parse_args()
    rt2_bench._what = "run"
    folder = f"{rt2_bench.REMOTE}/{args.recording}"
    moment = rt2_bench.meta_of(args.host, folder)["frame"]
    first = moment - args.frames + 1
    rt2_bench.owner_check(args.host)
    env = list(rt2_bench.shown_env(rt2_bench.denoiser_env(args.host, folder))) + HEAP
    service = rt2_scorecard.Service(args.host, args.replay or rt2_scorecard.replay_path(args.build),
                                    f"{folder}/moment.hrpl", env, "shared")
    service = rt2_bench.denoiser_checked(service, args.host, folder)
    failed = []
    try:
        fresh, fresh_mean = play(service, first, args.frames)
        if not fresh.strip():
            raise SystemExit("rt2_reload_check: the replay said no light-pass work (no \"work\" in rt_frames)")
        steps = [("reload to HALO_LT_DI=old", {"cmd": "rt_reload", "env": "HALO_LT_DI=old", "dir": ""}),
                 ("reload back (the build's kernels)", {"cmd": "rt_reload", "env": "-HALO_LT_DI", "dir": ""}),
                 ("second reload (the build's kernels)", {"cmd": "rt_reload", "env": "", "dir": ""})]
        for name, request in steps:
            service.ask(request)
            work, mean = play(service, first, args.frames)
            if "DI=old" in name:
                if work == fresh:
                    failed.append(f"{name}: the same work as the build's kernels (the reload changed nothing)")
                continue
            same = work == fresh
            print(f"{name}: work {'same' if same else 'DIFFERENT'} ({work.count(chr(10))} draws); "
                  f"mean {mean} (fresh {fresh_mean})")
            if not same:
                diff = list(difflib.unified_diff(fresh.splitlines(), work.splitlines(), "fresh", name, lineterm="",
                                                 n=0))
                print("\n".join(diff[:40]))
                failed.append(f"{name}: the light pass's work is not a fresh start's")
        service.ask({"cmd": "info"})
    except RuntimeError as error:
        failed.append(str(error))
    finally:
        service.close()
    if failed:
        print("FAILED:\n  " + "\n  ".join(failed))
        return 1
    print(f"ok: two reloads leave the replay drawing a fresh start's work ({fresh.count(chr(10))} draws), "
          "no heap error")
    return 0


if __name__ == "__main__":
    sys.exit(main())
