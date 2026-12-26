#!/usr/bin/env python3
"""How far the ray-traced lighting (lt2, docs/lt2.md) drifts from the classic look, per scene and per region, and
how much of it each cause makes: the auto exposure, the tone map and the bake's light (docs/lt2-findings.md, "Drift
from classic"). It measures; it changes nothing of lt2's.

    GOAT_RIG_ALLOW_LONG="<reason>" python3 tools/lt2_classic_drift.py all --build master \
        --out ~/dev/lt2-baselines/<date> --parallel 2 --warm 75
        every level's runs on omarchy, the shots fetched, measured, the side-by-sides and the table (the one command;
        --warm's runs, for bakes not yet in the rig's cache, play past goat-rig's 120 s)
    python3 tools/lt2_classic_drift.py shoot --build master --out DIR [--levels b30,a50]
    python3 tools/lt2_classic_drift.py all --build <ref> --out DIR --scenes b30_door_in,a50_base_in --classic-from OLD
        only those scenes' levels, lt2 and raw alone: classic's frames copied from an earlier run (OLD)
    python3 tools/lt2_classic_drift.py measure --out DIR        the numbers again from shots already fetched
    python3 tools/lt2_classic_drift.py doors b30                a level's thresholds: the BSP's cluster portals between
                                                                a cluster with a sky and one without (camera sites)
    python3 tools/lt2_classic_drift.py survey b30 --build master --out DIR [--extra "bsp x y z yaw pitch;..."]
                                                                classic pictures from both sides of each threshold

The scenes (SCENES) are cameras at indoor/outdoor thresholds (found by `doors`: the structure's cluster portals
between a sky cluster and a skyless one), held by the script's camera (debug_camera_set) in a campaign start with
the AI erased, at a fixed frame time (debug.frame_time 1/60) and the rig's fixed seed, so each run of a level plays
the same frames and every variant is shot at the same game moment. Each level is played three times on the rig
(goat-rig run --shared, 1280x720, the MCC import linked, the HUD hidden):

- classic: the menu setting off and every enhanced drawing option at its classic value (rt2_clips.py's true classic:
  display.dynamic_lights "classic" among them), the reference (GOAT Classic matches the real Xbox);
- lt2: the menu setting on, everything else at its default (what players see: the auto exposure and the tone map);
  HALO_RT_EXPOSURE_DEBUG logs the exposure;
- raw: lt2 with debug.screenshot_halves, which skips the tone map (and with it the exposure): the frame's half
  floats, the light at exposure 1 with no tone map; HALO_LT2_VIEW=cycle:16 with eight shots 16 frames apart at each
  camera gives every lane's view (none, vis, still, direct, movers, reflect, lights, volume) from the same run.

From the raw run's half floats come the two variants not drawn: lt2 at exposure 1 with the tone map (Khronos PBR
Neutral, xgpu_hdr.c's hdr_neutral, applied here), and lt2 with neither (the half floats as they are). lt2's bake is
shared between the runs (HALO_LT2_BAKE_CACHE on the rig); a level whose bakes take longer than its timeline (a50,
c10) needs --warm (an lt2 run first that holds each BSP until its bake is written). measure says, from the lt2 and
raw runs' logs, whether every BSP's bake was whole before the shots. The raw shots' views are named by the cycle's
phase (view_phase).

Measured per region (a 4x3 grid, the whole frame, the pixels lt2 leaves unlit (every view, the vis view's hashed
hues too, draws them alike: the sky, and any surface lt2 does not light) and the rest, the structure and objects),
each variant against classic, in linear light (the sRGB stills decoded; Rec. 709 luminance):
- stops: the mean of log2 of the luminance ratio (additive: lt2 = exposure + tone map + bake, exactly, over a
  region), and its per-pixel rms;
- contrast: the standard deviation of log2 luminance, the variant's less classic's (stops);
- chroma and hue: Oklab's mean chroma, the ratio, and the hue of the mean colour, the shift in degrees;
- black level (the 0.5th percentile), the 5th and 95th percentiles of luminance, as 8-bit sRGB values.
Each of the still, direct and reflect views' share of their sum, per region, says whose light the remaining drift
is (an indication: the views do not add up to the picture exactly). results.json, table.md, the side-by-sides
(<scene>.png: classic | lt2 | lt2 at exposure 1 | the difference in stops) and the lanes' views
(<scene>_terms.jpg: still, direct, movers, reflect) go to --out.

The objects (the replay mode's: record, measure --build): each shot's pixels by the class of the object that drew them
last in classic's recording (its ID buffer and its draws' marks: ui_masks' classes_<j>.png), each class a region
measured as the others: bipeds (the player's model too), vehicles, weapons (the first-person view's with them, and
first_person alone: its weapon and arms), other objects; "objects" all of them and "structure" the surfaces less them.
table.md's objects' table has each class's numbers, and <scene>_<class>.png its crop (classic | lt2 | lt2 at exposure 1
| the difference). The objects' scenes (OBJECT_SCENES, --objects) are runs of their own with the AI kept, the world
slowed to all but still before each shot (OBJECT_SPEED):

    python3 tools/lt2_classic_drift.py record --build <ref> --objects
    python3 tools/lt2_classic_drift.py measure --build <ref> --quick --objects --out DIR
"""

import os

# (numpy's BLAS on one thread: the measures' small products spun for minutes on a busy Mac with its threads, while
# the replay mode's own threads wait on the rig)
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")
os.environ.setdefault("OMP_NUM_THREADS", "1")

import argparse  # noqa: E402
import concurrent.futures
import json
import math
import shlex
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
try:
    import rt2_clips  # noqa: E402  (the true classic settings, the rig's ssh target)
except ImportError:  # (on the rig, where only --rig-doors runs)
    rt2_clips = None

RIG = ROOT / "tools" / "rig" / "goat-rig"
HOST = "omarchy"
REMOTE = "goat-rig/scratch/lt2-drift"
SIZE = "1280x720"
FRAME = 1.0 / 60.0
# (seconds of the scenario's clock) after a BSP switch, before its first camera: the lt2 run bakes it in this
BAKE_WAIT = 14.0
# a camera's hold; the classic and lt2 shots at SHOT into it (the auto exposure adapted: 0.4 s darker, 1.5 s
# brighter), the raw run's eight view shots from VIEWS_AT, CYCLE frames apart
HOLD, SHOT, VIEWS_AT, CYCLE = 6.0, 5.5, 2.6, 16
VIEWS = ("none", "vis", "still", "direct", "movers", "reflect", "lights", "volume")
TERMS = ("still", "direct", "movers", "reflect")
LOCK = threading.Lock()

# the replay mode (record, measure --build): its recordings, bakes and pictures on the rig
REPLAY_REMOTE = "goat-rig/scratch/lt2-drift-replay"
# --quick's scenes: a sunlit doorway, an indoor red-lit base (its bake the longest), a lamp-lit room, the night
QUICK = ("b30_gate_out", "a50_base_in", "c10_facility", "a50_lamps_night")
# the raw views drawn by the replay (the light at exposure 1, no tone map): none's light, vis's and the terms' for the
# sky's mask and the lanes' shares, and the picture without its reflections (noreflect: the reflections' light at a
# ten-thousandth, HALO_LT2_REFLECT_PREVIEW), whose difference from none's is the reflections' part of the picture as
# the compose adds it (in Halo's gamma). The reflect view is no such part: it shows the reflected radiance over the
# specular albedo's luminance (lt2_reflect_trace.comp), 1.3 to 4.5 times its part at objects' pixels
RAW_VIEWS = ("none", "vis") + TERMS + ("noreflect",)
# a raw view's settings, past HALO_LT2_VIEW=<view>'s (noreflect last: its preview is left set)
VIEW_ENV = {"noreflect": "HALO_LT2_VIEW=none HALO_LT2_REFLECT_PREVIEW=0.0001"}
# lt2's clock a frame at a time (1/60 s, debug.frame_time's), not the wall clock: its frames' seconds and the auto
# exposure's adaptation are then the same whatever the speed a run or a replay draws at (with the wall clock a
# replay's exposure was up to 0.14 stops off the game's where it had not settled: b30_gate_in)
LT2_CLOCK = f"HALO_LT2_FRAME_SECONDS={FRAME:.10f}"
# the plays each raw view is held for before its picture (the game's raw run gave each view 16 frames: its cycle)
SWITCH_EVERY = CYCLE
# the sources whose change can change a bake without changing its key (lt2_bake_key hashes the bake's version, its
# kernels' SPIR-V, the structure and its lights, but not the C that drives it): the replay's bake cache is a folder
# per hash of these files' git objects in the build, so a build that changes them bakes again
BAKE_SOURCES = ("port/linux/vulkan/xgpu_vulkan_lt2_bake.c",
                "port/linux/vulkan/xgpu_vulkan_lt2_emitters.inc",
                "port/linux/vulkan/xgpu_vulkan_lt2_hybrid_legacy.inc",
                "port/linux/vulkan/xgpu_vulkan_lt2.h",
                "port/linux/vulkan/xgpu_vulkan_lt_lights.c", "port/linux/vulkan/xgpu_vulkan_lt_lights.h",
                "port/linux/vulkan/xgpu_vulkan_lt_sky.c", "port/linux/vulkan/xgpu_vulkan_rt.c")

# the levels: the scenario's second the first camera's cues start at (past a skipped opening), the BSP it starts in
# (b30's Pelican cutscene holds the camera to about 36 s; a50's game stops drawing the script's camera in bsp 0 from
# about 62 s, so its bsp 0 cameras come first: their shots at 55.5 and 61.5 s)
LEVELS = {
    "b30": {"opening": 40.0, "start_bsp": 0},
    "a50": {"opening": 40.0, "start_bsp": 0, "bake_wait": 10.0},
    "a10": {"opening": 14.0, "start_bsp": 0},
    "a30": {"opening": 20.0, "start_bsp": 1},
    "c10": {"opening": 40.0, "start_bsp": 0},
    "d40": {"opening": 7.0, "start_bsp": 0},
    "b40": {"opening": 20.0, "start_bsp": 0},
    # the objects' runs (OBJECT_SCENES): a level played again with its AI kept, a run of its own (its recording is
    # not the level's: the level's keys, and lt2's recordings of them, stay as they are); "map" is the level played
    "b30_objects": {"map": "b30", "start_bsp": 0, "objects": True,
                    # (a Warthog by the landing zone, where the marines run to from the Pelicans)
                    "cues": [(27, 'debug_object_place "vehicles\\warthog\\warthog -57.5 34.0 1.6 120"')]},
    "a10_objects": {"map": "a10", "start_bsp": 0, "objects": True, "cues": []},
    # the glowing surfaces' runs (#1785): b40's lamps and fixtures, a50's lift and lobby (the play tests of
    # 2026-12-05); runs of their own, so the level's keys stay as they are. b40's switch always cued
    "b40": {"opening": 40.0, "start_bsp": -1},
    "b40_glows": {"map": "b40", "opening": 40.0, "start_bsp": -1},
    "a50_glows": {"map": "a50", "opening": 40.0, "start_bsp": 0, "bake_wait": 10.0},
}
# the objects' scenes: the world all but stopped before each shot (game_speed OBJECT_SPEED from OBJECT_LEAD seconds of
# the scenario's clock before it, the speed put back after it), so that its moving bipeds stand still for lt2's
# temporal history (OBJECT_LEAD / OBJECT_SPEED seconds of frames: 300 at 1/60 s). Not game_speed 0: the scenario's
# clock is the game's ticks (sim_trace_scenario_seconds), so with the time stopped no later cue and no shot would come
OBJECT_SPEED, OBJECT_LEAD = 0.02, 0.1
# the frames an objects' scene's replay plays whole before its shot (the slowed frames and 10 s before them: the
# exposure adapts as in the game)
OBJECT_WARM = round(OBJECT_LEAD / OBJECT_SPEED / FRAME) + 600
# a run's cues at most (network_test.c's cues[32]: the rest are left out, "network test: cues past 32 left out", which
# kept a10's window BSPs from loading before)
CUES_MOST = 32

# name: (level, BSP, camera x y z yaw pitch, place, what), each level's in the order they are filmed. The place says
# which numbers a scene gives (indoor, outdoor or both: a threshold seen from one side shows both). xbox_staged: the
# Xbox's certification cannot take the scene cleanly: its view holds objects the level's scripts place (a50_base_in,
# a10_cryo, a10_corridor: with the scripts off they are not there), or its weather differs run to run (a50_lamps_night's
# rain). Both sides of the drift are GOAT, staged alike, so the drift itself is not biased. The others were certified
# against the Xbox (2026-12-04: 0.39 to 1.95/255 mean, pixel-aligned; ~/dev/lt2-baselines/xbox-2026-12-04/<scene>)
SCENES = {
    # b30: the south entrance's open doorway from the sunlit platform and from the corridor inside; the beach in the
    # sun, turned away from the scripted Pelicans and Ghosts
    "b30_gate_out": {"level": "b30", "bsp": 0, "camera": (31.0, -22.0, 9.62, 180, -2), "place": "threshold",
                     "what": "the sunlit platform facing the south entrance's open doorway"},
    "b30_gate_in": {"level": "b30", "bsp": 0, "camera": (21.0, -22.0, 9.92, 0, -2), "place": "threshold",
                    "what": "inside the entrance corridor looking out to the bright doorway"},
    "b30_beach": {"level": "b30", "bsp": 0, "camera": (-73.0, 16.0, 3.4, 260, -6), "place": "outdoor",
                  "what": "the beach in daylight, the cliff"},
    # a50: outside at night in bsp 0 (before 62 s), then the Covenant base and ship in bsp 2 (portal 35, skyless 72 |
    # sky 64, y = -12.38)
    "a50_lift_night": {"level": "a50", "bsp": 0, "camera": (29.44, 10.52, 102.62, 120, 4), "place": "outdoor",
                       "what": "the gravity lift's pad at night, its purple beam, lamp-lit cliffs"},
    "a50_lamps_night": {"level": "a50", "bsp": 0, "camera": (26.76, 26.19, 102.5, 225, 0), "place": "outdoor",
                        "what": "Covenant ground lamps on rocks and sand, rain", "xbox_staged": True},
    "a50_base_in": {"level": "a50", "bsp": 2, "camera": (21.73, -16.38, -21.08, 90, -4), "place": "indoor",
                    "what": "inside the base's red-lit antechamber, facing its door", "xbox_staged": True},
    "a50_hangar": {"level": "a50", "bsp": 2, "camera": (40.16, -25.93, -26.18, 240, 6), "place": "indoor",
                   "what": "the ship's hangar, blue-lit pillars, purple lamps"},
    # a10: the cryo bay (bsp 0, a hangar-sized room: rt2_emitter_spots' a10_bsp0), a corridor (bsp 1's portal 34) and
    # the lifeboat launch bay open to space (bsp 6, the x30 cutscene's framing: more hull, less sky, which lt2 leaves
    # unlit)
    "a10_cryo": {"level": "a10", "bsp": 0, "camera": (-62.25, 1.2, 0.91, 15, -9), "place": "indoor",
                 "what": "the cryo bay, a hangar-sized lit room", "xbox_staged": True},
    "a10_halogen": {"level": "a10", "bsp": 0, "camera": (-51.0, 0.0, 1.6, 0, 30), "place": "indoor",
                    "what": "a cryo bay halogen fixture close up, from below: its lamps behind their grate"},
    "a10_corridor": {"level": "a10", "bsp": 1, "camera": (-7.02, -2.9, 0.53, 180, -4), "place": "indoor",
                     "what": "a ship corridor, ceiling lamps, a door at its end", "xbox_staged": True},
    "a10_launch_bay": {"level": "a10", "bsp": 6, "camera": (-39.42, -57.67, 1.99, 171.3, -7.2), "place": "threshold",
                       "what": "the lifeboat launch bay open to space"},
    # c10: the swamp at the player's start (no threshold portal in bsp 0: the facility's entrance shares sky
    # clusters) and the facility's first room (bsp 1, rt2_emitter_spots' c10_bsp1)
    "c10_swamp": {"level": "c10", "bsp": 0, "camera": (-138.0, -41.5, 39.8, 305, -6), "place": "outdoor",
                  "what": "the swamp at night in fog and rain, from the player's start"},
    "c10_facility": {"level": "c10", "bsp": 1, "camera": (-53.16, -6.05, 2.86, 0, -9), "place": "indoor",
                     "what": "the facility's first room below the swamp"},
    # d40: a dark lamp-lit interior (bsp 4, rt2_clips' d40_bsp4)
    "a30_f8_square": {"level": "a30", "bsp": 0, "camera": (51.061, 18.235, 69.609, 60.2, -7.2), "place": "outdoor",
                      "what": "F8 11.26.16"},
    "a30_f8_top": {"level": "a30", "bsp": 0, "camera": (55.0, 24.0, 95.0, 60.2, -89.0), "place": "outdoor",
                   "what": "F8 11.26.16 from above"},
    "a30_f8_back": {"level": "a30", "bsp": 0, "camera": (56.0, 25.5, 70.5, 222.0, -10.0), "place": "outdoor",
                    "what": "F8 11.26.16 toward the sun"},
    "d40_dark": {"level": "d40", "bsp": 4, "camera": (-92.43, -5.21, 8.11, 300, -9), "place": "indoor",
                 "what": "a dark maintenance room lit by yellow ceiling lamps"},
    # b40: the canyon's cliff up its face in the moon's shadow (the 2026-12-05 playtest's F8 14.07.57: the lit fog's
    # bands)
    "b40_f8_cliff": {"level": "b40", "bsp": 0, "camera": (35.542, -61.452, 0.186, 355.8, 45.7), "place": "outdoor",
                     "what": "F8 14.07.57, the cliff's fog"},
    # the objects' scenes (the objects' runs, LEVELS' "objects"): bipeds, vehicles and weapons in frame, the AI kept,
    # each shot at its second "at" of the scenario's clock; camera None is the player's own view (the first-person
    # weapon). All staged: the scripts' moments and a placed Warthog, so the Xbox's certification of them is to come
    # b30: the beach in the sun as the marines land (the player stands at (-61.4, 38.8, 0.8) facing -54 from 37 s)
    "b30_obj_fp": {"level": "b30_objects", "bsp": 0, "camera": None, "at": 40.0, "place": "outdoor", "objects": True,
                   "what": "the player's view on the sunlit beach: the rifle, a marine beside, marines ahead",
                   "xbox_staged": True},
    "b30_obj_beach": {"level": "b30_objects", "bsp": 0, "camera": (-57.4, 41.8, 1.8, -111, -8), "at": 43.0,
                      "place": "outdoor", "objects": True, "xbox_staged": True,
                      "what": "the sunlit beach from the landed Pelicans: the player's model, marines, a Ghost"},
    "b30_obj_warthog": {"level": "b30_objects", "bsp": 0, "camera": (-59.0, 30.0, 1.9, 100, -6), "at": 44.0,
                        "place": "outdoor", "objects": True, "xbox_staged": True,
                        "what": "the Pelicans on the beach from the south, marines, a Warthog close"},
    # a10: the cryo bay as the player wakes (lamp-lit, indoors): the crewman by the pod, the player in it
    "a10_obj_crew": {"level": "a10_objects", "bsp": 0, "camera": (-55.6, 0.2, 0.62, -5, -10), "at": 13.0,
                     "place": "indoor", "objects": True, "xbox_staged": True,
                     "what": "the cryo bay's crewman, close, under the bay's lamps"},
    "a10_obj_pod": {"level": "a10_objects", "bsp": 0, "camera": (-55.0, -1.0, 0.7, 120, -6), "at": 15.0,
                    "place": "indoor", "objects": True, "xbox_staged": True,
                    "what": "the player's model in the opened cryo pod, the crewman at its console"},
    # b40: bsp 3's lamp-lit wall, its round lamps and floor fixture (the play test's F8s of 2026-12-05 11.19.13,
    # 11.18.13, 11.18.33)
    "b40_f8_wall": {"level": "b40", "bsp": 3, "camera": (48.185, 21.738, 48.62, 268.9, 5.2), "place": "indoor",
                    "what": "bsp 3's lamp-lit wall (F8 11.19.13)"},
    "b40_f8_lamps": {"level": "b40", "bsp": 3, "camera": (37.721, 30.866, 48.57, 275.2, 29.5), "place": "outdoor",
                     "what": "round wall lamps (F8 11.18.13)"},
    "b40_f8_floor": {"level": "b40", "bsp": 3, "camera": (40.157, 35.389, 48.62, 147.1, -14.5), "place": "outdoor",
                     "what": "the floor fixture (F8 11.18.33)"},
    # the glowing surfaces (#1785): the play tests' F8 cameras of 2026-12-05
    "b40_lamp_yellow": {"level": "b40_glows", "bsp": 3, "camera": (37.721, 30.866, 48.57, 275.2, 29.5),
                        "place": "outdoor", "what": "a round yellow wall lamp in its cup (F8 11.18.13)"},
    "b40_spotlight": {"level": "b40_glows", "bsp": 3, "camera": (40.157, 35.389, 48.62, 147.1, -14.5),
                      "place": "outdoor", "what": "the cyan floor fixture on the bridge (F8 11.18.33)"},
    "b40_platform": {"level": "b40_glows", "bsp": 4, "camera": (22.788, -104.374, 48.662, 345.7, -69.2),
                     "place": "indoor", "what": "a lamp-lit platform by a door, looking down (F8 14.04.38)"},
    "b40_cave_lamp": {"level": "b40_glows", "bsp": 0, "camera": (188.378, -233.639, -10.426, 13.7, 23.6),
                      "place": "outdoor", "what": "a lamp over the tank's ledge (F8 14.17.15)"},
    "a50_lift_beam": {"level": "a50_glows", "bsp": 0, "camera": (36.781, 30.036, 102.974, 210.4, -5.7),
                      "place": "outdoor", "what": "the gravity lift's beam (F8 11.08.41)"},
    "a50_lobby_discs": {"level": "a50_glows", "bsp": 1, "camera": (-8.776, 16.415, -21.177, 182.4, -28.9),
                        "place": "indoor", "what": "the ship lobby's glowing floor discs (F8 11.15.19)"},
}
# --objects' scenes
OBJECT_SCENES = tuple(name for name, scene in SCENES.items() if scene.get("objects"))


def say(*words):
    with LOCK:
        print(*words, file=sys.stderr, flush=True)


def target(host):
    return rt2_clips.rig_target(host)


def ssh(host, script, check=True):
    result = subprocess.run(["ssh", "-o", "BatchMode=yes", target(host), "bash", "-s"], input=script, text=True,
                            capture_output=True)
    if check and result.returncode:
        raise SystemExit(f"lt2_classic_drift: {host}: {result.stderr.strip()[-600:]}")
    return result.stdout


def rig_home(host):
    return ssh(host, "echo $HOME").strip()


# ---------- the thresholds (run on the rig, beside its maps)

def rig_doors(map_path):
    """every cluster portal of every BSP of a map as JSON lines: its clusters, their skies, centroid, radius, normal"""
    from lightmap_fingerprint import TagCache
    base = 0x803A6000
    cache = TagCache(map_path)

    def floats(address, count):
        return struct.unpack_from(f"<{count}f", cache.memory, address - base)
    out = []
    for index, structure, _ in cache.bsps():
        # (structure_bsp_definitions.h: clusters at 0x134, 0x68 each, the sky index first; cluster portals at
        # 0x154, 0x40 each (door_portals.c's): clusters, plane, centroid, radius, flags, vertices at 0x34)
        clusters, clusters_at = cache.i32(structure + 0x134), cache.u32(structure + 0x138)
        sky = [cache.i16(clusters_at + k * 0x68) for k in range(clusters)]
        portals, portals_at = cache.i32(structure + 0x154), cache.u32(structure + 0x158)
        for p in range(portals):
            at = portals_at + p * 0x40
            c0, c1 = struct.unpack_from("<hh", cache.memory, at - base)
            centroid, radius = floats(at + 8, 3), floats(at + 0x14, 1)[0]
            count, vertices_at = cache.i32(at + 0x34), cache.u32(at + 0x38)
            vertices = [floats(vertices_at + 12 * k, 3) for k in range(count)]
            n = [0.0, 0.0, 0.0]
            for k in range(count):  # (Newell's normal)
                (x0, y0, z0), (x1, y1, z1) = vertices[k], vertices[(k + 1) % count]
                n[0] += (y0 - y1) * (z0 + z1)
                n[1] += (z0 - z1) * (x0 + x1)
                n[2] += (x0 - x1) * (y0 + y1)
            length = math.sqrt(sum(v * v for v in n)) or 1.0
            zs = [v[2] for v in vertices] or [centroid[2]]
            out.append({"bsp": index, "portal": p, "clusters": [c0, c1],
                        "sky": [sky[c] if 0 <= c < clusters else None for c in (c0, c1)],
                        "centroid": [round(v, 2) for v in centroid], "radius": round(radius, 2),
                        "normal": [round(v / length, 3) for v in n], "z": [round(min(zs), 2), round(max(zs), 2)]})
    print(json.dumps(out))


def doors(level, host=HOST, most_radius=6.0):
    """a level's thresholds: portals between a cluster with a sky and one without, door-sized and upright"""
    folder = f"{REMOTE}/tools"
    ssh(host, f"mkdir -p ~/{folder}")
    subprocess.run(["scp", "-q", "-o", "BatchMode=yes", str(Path(__file__)), str(ROOT / "tools/lightmap_fingerprint.py"),
                    f"{target(host)}:{folder}/"], check=True)
    out = ssh(host, f"cd ~/{folder} && python3 lt2_classic_drift.py --rig-doors ~/goat-rig/maps/{level}.map")
    portals = json.loads(out.strip().splitlines()[-1])
    found = []
    for p in portals:
        skies = p["sky"]
        if None in skies or (skies[0] >= 0) == (skies[1] >= 0):
            continue
        if not 0.5 <= p["radius"] <= most_radius or abs(p["normal"][2]) > 0.3:
            continue
        found.append(p)
    return found


def door_cameras(p, distance=4.0):
    """the two sides of a threshold portal: cameras distance from it on its normal, each looking at it"""
    cx, cy, _ = p["centroid"]
    nx, ny = p["normal"][0], p["normal"][1]
    length = math.hypot(nx, ny) or 1.0
    nx, ny = nx / length, ny / length
    low, high = p["z"]
    z = low + min(1.2, (high - low) / 2)
    cams = []
    for side in (1, -1):
        x, y = cx + side * distance * nx, cy + side * distance * ny
        yaw = math.degrees(math.atan2(-side * ny, -side * nx)) % 360
        cams.append((p["bsp"], round(x, 2), round(y, 2), round(z, 2), round(yaw, 1), -4.0))
    return cams


# ---------- a level's runs

def camera_line(cam):
    _, x, y, z, yaw, pitch = cam
    return f'debug_camera_set "{x} {y} {z} {yaw} {pitch} 0 70"'


def moment(second):
    """a shot's second just before its tick's (1/30 s): the first frame of that tick, so that shots CYCLE frames
    apart stay so whatever the rounding"""
    return round(round(second * 30) / 30 - 0.002, 4)


def plan(level, cams, bake_wait=BAKE_WAIT, hold=HOLD, shot=SHOT):
    """the cues and shots of a level's runs: cams [(bsp, x, y, z, yaw, pitch)] in order; returns the cues, the main
    shots' seconds (one a camera) and the raw run's view shots' seconds (eight a camera)"""
    info = LEVELS.get(level, {"opening": 60.0, "start_bsp": 0})
    if bake_wait == BAKE_WAIT:
        bake_wait = info.get("bake_wait", BAKE_WAIT)
    t = info["opening"]
    bsp = None
    cues = [(1, "object_cannot_take_damage (players)"), (1, "show_hud 0"), (1, "cinematic_show_letterbox 0"),
            (2, "ai_erase_all"),
            (t - 3, "object_cannot_take_damage (players)"), (t - 2, "ai_erase_all")]
    main, views = [], []
    for cam in cams:
        if cam[0] != bsp:
            cues.append((t, "ai_erase_all"))
            if cam[0] != info["start_bsp"] or bsp is not None:
                cues.append((t + 0.5, f"switch_bsp {cam[0]}"))
            # (the camera there from the start: a BSP the player is not in is drawn from it)
            cues.append((t + 1.0, camera_line(cam)))
            t += bake_wait
            bsp = cam[0]
        # (show_hud and the letterbox only at the start: their console echo, "false", shows for seconds)
        cues += [(t, camera_line(cam)), (t + 0.2, "ai_erase_all")]
        main.append(moment(t + shot))
        views += [moment(t + VIEWS_AT + k * CYCLE * FRAME) for k in range(len(VIEWS))]
        t += hold
    if len(cues) > CUES_MOST:
        raise SystemExit(f"lt2_classic_drift: {level}: {len(cues)} cues, the game takes {CUES_MOST} (the rest would be "
                         "left out silently)")
    return cues, main, views


def objects_plan(level, scenes):
    """an objects' run's cues and shots (its scenes [(name, scene)] in order): the AI kept, each scene's camera set half
    a second before its shot (the player's own view: the camera let go), the world slowed OBJECT_LEAD before the shot
    and put back after it; returns the cues and the shots' seconds"""
    info = LEVELS[level]
    cues = [(1, "object_cannot_take_damage (players)"), (1, "show_hud 0"), (1, "cinematic_show_letterbox 0"),
            *info.get("cues", [])]
    main, camera_set = [], False
    for _, scene in scenes:
        at = scene["at"]
        if scene["camera"] is not None:
            cues.append((at - 0.5, camera_line((scene["bsp"], *scene["camera"]))))
            camera_set = True
        elif camera_set:
            cues.append((at - 0.5, "debug_camera_set off"))
            camera_set = False
        cues += [(at - OBJECT_LEAD, f"game_speed {OBJECT_SPEED:g}"), (at + 0.1, "game_speed 1")]
        main.append(moment(at))
    if len(cues) > CUES_MOST:
        raise SystemExit(f"lt2_classic_drift: {level}: {len(cues)} cues, the game takes {CUES_MOST}")
    return sorted(cues, key=lambda c: c[0]), main


def level_plan(level):
    """a level's (or an objects' run's) cameras, cues and shots, as record and its recordings' keys take them: cams
    [(bsp, x, y, z, yaw, pitch)], (bsp,) alone for the player's own view"""
    scenes = level_cams(level)
    cams = [tuple([s["bsp"], *(s["camera"] or ())]) for _, s in scenes]
    if LEVELS.get(level, {}).get("objects"):
        cues, main = objects_plan(level, scenes)
    else:
        cues, main, _ = plan(level, cams)
    return cams, cues, main


def map_of(level):
    """the level a run plays (an objects' run's is its "map")"""
    return LEVELS.get(level, {}).get("map", level)


def env_common(level, cues, shots):
    level = map_of(level)
    return ["HALO_SKIP_CINEMATICS=1", "HALO_NETWORK_TEST_START=2", "HALO_HIDE_HUD=1", "HALO_SPARTAN_LINK_HINT=true",
            rt2_clips.MCC_IMPORT, f"HALO_NETWORK_TEST=campaign:levels\\{level}\\{level}",
            f"HALO_FRAME_TIME={FRAME:.10f}",
            "HALO_NETWORK_TEST_CUES=" + "|".join(f"{t:g} {line}" for t, line in cues),
            "HALO_SCREENSHOT_AT=" + ",".join(f"{t:g}" for t in shots) + ",quit"]


def variant_env(variant, home, bake_folder=None):
    bake = [f"HALO_LT2_BAKE_CACHE={bake_folder or f'{home}/{REMOTE}/bake'}", "HALO_LT2_BAKE_MS=60", LT2_CLOCK]
    if variant == "classic":
        return ["HALO_RAY_TRACED_LIGHTING=0"] + rt2_clips.true_classic_env()
    if variant == "lt2":
        return ["HALO_RAY_TRACED_LIGHTING=1", "HALO_RT_EXPOSURE_DEBUG=1"] + bake
    if variant == "raw":
        return ["HALO_RAY_TRACED_LIGHTING=1", "HALO_SCREENSHOT_HALVES=1", f"HALO_LT2_VIEW=cycle:{CYCLE}"] + bake
    if variant == "survey":
        return ["HALO_RAY_TRACED_LIGHTING=0"] + rt2_clips.true_classic_env()
    raise ValueError(variant)


def play(host, label, build, env, seconds, size=SIZE):
    who = rt2_clips.owner_playing(host)
    if who:
        raise SystemExit(f"lt2_classic_drift: {host}'s owner is playing ({who}); not starting")
    say(f"lt2_classic_drift: playing {label}")
    command = [sys.executable, str(RIG), f"@{host}", "run", label, "--build", build, "--shared", "--size", size,
               "--seconds", f"{seconds:g}", "--", *env]
    result = subprocess.run(command, text=True, capture_output=True)
    if result.returncode:
        say(f"lt2_classic_drift: {label}: exit {result.returncode}\n" + (result.stdout + result.stderr)[-1500:])
    return result.returncode


def level_cams(level):
    return [(name, scene) for name, scene in SCENES.items() if scene["level"] == level]


def shoot(args):
    home = rig_home(args.host)
    out = Path(args.out).expanduser()
    levels = args.levels.split(",") if args.levels else sorted({s["level"] for s in SCENES.values()})
    if args.scenes:
        # (a scene's level is played whole, every camera of it, so that each shot is at the moment it always is: a
        # classic run's frames from before (--classic-from) are then the same game moment)
        levels = sorted({SCENES[name]["level"] for name in args.scenes.split(",")})
    if args.scenes or args.levels:
        objects = [level for level in levels if LEVELS.get(level, {}).get("objects")]
        if objects:
            raise SystemExit(f"lt2_classic_drift: {', '.join(objects)}: the objects' runs are the replay mode's alone "
                             "(record, measure --build)")
    else:
        levels = [level for level in levels if not LEVELS.get(level, {}).get("objects")]
    classic_from = Path(args.classic_from).expanduser() if args.classic_from else None
    ssh(args.host, f"mkdir -p ~/{REMOTE}/bake")

    def one_level(level):
        scenes = level_cams(level)
        cams = [tuple([s["bsp"], *s["camera"]]) for _, s in scenes]
        cues, main, views = plan(level, cams)
        played = ("lt2", "raw") if classic_from else ("classic", "lt2", "raw")
        labels = {v: f"drift-{level}-{v}" for v in played}
        if args.warm:
            # (a level whose bakes take longer than its timeline gives them (a50's bsp 2, 1137 lamps; c10's bsp 0,
            # 448: the bake takes at most 8 ms of GPU a frame, xgpu_vulkan_lt2_bake.c's LT2_BAKE_BUDGET_MOST_MS,
            # whatever HALO_LT2_BAKE_MS asks): an lt2 run first that holds each BSP --warm seconds, its bakes
            # written to the cache, which the measured runs read whole)
            warm = f"drift-{level}-warm"
            firsts = [cam for k, cam in enumerate(cams) if k == 0 or cams[k - 1][0] != cam[0]]
            warm_cues, warm_main, _ = plan(level, firsts, bake_wait=args.warm, hold=1.0, shot=0.5)
            # (the BSP and the camera asked for again every 10 s: a50's scripts take the view elsewhere from 62 s)
            again = []
            for second, line in warm_cues:
                if line.startswith("switch_bsp") or line.startswith("debug_camera_set"):
                    again += [(second + k * 10.0, line) for k in range(1, int(args.warm // 10))]
            warm_cues = sorted(warm_cues + [c for c in again if c[0] < warm_main[-1] - 1.5], key=lambda c: c[0])
            play(args.host, warm, args.build, env_common(level, warm_cues, warm_main[-1:]) +
                 variant_env("lt2", home), args.warm_seconds)
            ssh(args.host, f"grep -a 'lt2 bake: whole\\|texels written' ~/goat-rig/runs/{warm}/game/halo.log; "
                           f"rm -rf ~/goat-rig/runs/{warm}", check=False)
        # (classic and lt2 at once; the raw run after lt2, whose bake it reads)
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            jobs = [pool.submit(play, args.host, labels[v], args.build,
                                env_common(level, cues, main) + variant_env(v, home), args.seconds)
                    for v in ("classic", "lt2") if v in labels]
            [job.result() for job in jobs]
        play(args.host, labels["raw"], args.build, env_common(level, cues, views) + variant_env("raw", home),
             args.seconds)
        local = out / "raw" / level
        subprocess.run(["rm", "-rf", str(local)], check=True)
        local.mkdir(parents=True, exist_ok=True)
        if classic_from:
            # (classic's frames from an earlier run of the same plan: what lt2 changes does not change them)
            source = classic_from / "raw" / level
            if json.loads((source / "plan.json").read_text())["main"] != main:
                raise SystemExit(f"lt2_classic_drift: {source}: its shots are not at this plan's moments")
            subprocess.run(["cp", "-R", str(source / "classic"), str(local / "classic")], check=True)
        for variant, label in labels.items():
            (local / variant).mkdir(exist_ok=True)
            subprocess.run(f"ssh -o BatchMode=yes {target(args.host)} 'cd ~/goat-rig/runs/{label}/game && "
                           f"tar cf - shots halo.log' | tar xf - -C {shlex.quote(str(local / variant))}",
                           shell=True, check=True)
        (local / "plan.json").write_text(json.dumps({"scenes": [n for n, _ in scenes], "cams": cams, "cues": cues,
                                                     "main": main, "views": views, "build": args.build}, indent=1))
        ssh(args.host, "rm -rf " + " ".join(f"~/goat-rig/runs/{label}" for label in labels.values()))
        return level

    with concurrent.futures.ThreadPoolExecutor(max_workers=args.parallel) as pool:
        for level in pool.map(one_level, levels):
            say(f"lt2_classic_drift: {level} shot")


def survey(args):
    """classic pictures of both sides of each of a level's thresholds (and --extra cameras), to pick the scenes"""
    cams = []
    if not args.no_doors:
        for p in doors(args.level, args.host, args.most_radius):
            if args.bsps and p["bsp"] not in [int(b) for b in args.bsps.split(",")]:
                continue
            cams += door_cameras(p)
    for item in filter(None, (args.extra or "").split(";")):
        b, x, y, z, yaw, pitch = item.split()
        cams.append((int(b), float(x), float(y), float(z), float(yaw), float(pitch)))
    cams.sort(key=lambda c: c[0])
    cues, main, _ = plan(args.level, cams, bake_wait=1.5, hold=1.5, shot=1.2)
    label = f"drift-survey-{args.level}"
    play(args.host, label, args.build, env_common(args.level, cues, main) + variant_env("survey", None),
         args.seconds, size="640x360")
    out = Path(args.out).expanduser() / f"survey-{args.level}"
    out.mkdir(parents=True, exist_ok=True)
    subprocess.run(f"ssh -o BatchMode=yes {target(args.host)} 'cd ~/goat-rig/runs/{label}/game && tar cf - shots' | "
                   f"tar xf - -C {shlex.quote(str(out))}", shell=True, check=True)
    (out / "cams.json").write_text(json.dumps([{"shot": f"at{k}.png", "cam": c} for k, c in enumerate(cams)],
                                              indent=1))
    ssh(args.host, f"rm -rf ~/goat-rig/runs/{label}")
    sheet(out, cams)
    print(out)


def sheet(out, cams):
    from PIL import Image, ImageDraw
    tiles = []
    for k, cam in enumerate(cams):
        path = out / "shots" / f"at{k}.png"
        if not path.exists():
            continue
        tile = Image.open(path).convert("RGB")
        ImageDraw.Draw(tile).text((6, 6), f"{k}: bsp{cam[0]} {cam[1:]}", fill=(255, 255, 0))
        tiles.append(tile)
    if not tiles:
        return
    w, h = tiles[0].size
    columns = 4
    page = Image.new("RGB", (w * columns, h * math.ceil(len(tiles) / columns)))
    for k, tile in enumerate(tiles):
        page.paste(tile, ((k % columns) * w, (k // columns) * h))
    page.save(out / "sheet.jpg", quality=85)


# ---------- measuring (on this computer: numpy and PIL)

def srgb_linear(v):
    import numpy as np
    v = np.maximum(v, 0.0)
    return np.where(v <= 0.04045, v / 12.92, ((v + 0.055) / 1.055) ** 2.4)


def srgb_encoded(light):
    import numpy as np
    light = np.maximum(light, 0.0)
    return np.where(light <= 0.0031308, light * 12.92, 1.055 * np.power(light, 1 / 2.4) - 0.055)


def png_light(path):
    import numpy as np
    from PIL import Image
    return srgb_linear(np.asarray(Image.open(path).convert("RGB"), np.float64) / 255.0)


def halves_light(path):
    """a debug.screenshot_halves file: the frame's values (sRGB-encoded, unbounded) as linear light"""
    import numpy as np
    data = Path(path).read_bytes()
    if data[:8] != b"H1HALF16":
        raise ValueError(f"{path}: no H1HALF16 header")
    width, height = struct.unpack_from("<II", data, 8)
    values = np.frombuffer(data, np.float16, width * height * 4, 16).reshape(height, width, 4)[..., :3]
    return srgb_linear(values.astype(np.float64))


def neutral(light):
    """Khronos PBR Neutral as xgpu_hdr.c's hdr_neutral has it (no Fresnel floor: no toe, compression from 0.8)"""
    import numpy as np
    start, desaturation = 0.8, 0.15
    d = 1.0 - start
    peak = light.max(axis=-1, keepdims=True)
    new_peak = 1.0 - d * d / (peak + d - start)
    scaled = light * np.where(peak > 0, new_peak / np.maximum(peak, 1e-12), 0.0)
    g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0)
    mapped = scaled * (1 - g) + new_peak * g
    return np.where(peak < start, light, mapped)


def luminance(light):
    return light[..., 0] * 0.2126 + light[..., 1] * 0.7152 + light[..., 2] * 0.0722


def oklab(light):
    import numpy as np
    m1 = np.array([[0.4122214708, 0.5363325363, 0.0514459929], [0.2119034982, 0.6806995451, 0.1073969566],
                   [0.0883024619, 0.2817188376, 0.6299787005]])
    m2 = np.array([[0.2104542553, 0.7936177850, -0.0040720468], [1.9779984951, -2.4285922050, 0.4505937099],
                   [0.0259040371, 0.7827717662, -0.8086757660]])
    lms = np.cbrt(np.maximum(light, 0.0) @ m1.T)
    return lms @ m2.T


EPS = 1e-4  # (linear luminance added before a log: about 1/4 of the first 8-bit sRGB step)


def region_numbers(c, v, mask):
    """one region's numbers, the variant v against classic c (both linear RGB), over the pixels in mask"""
    import numpy as np
    if mask.sum() < 50:
        return None
    yc, yv = luminance(c)[mask], luminance(v)[mask]
    lc, lv = np.log2(yc + EPS), np.log2(yv + EPS)
    labc, labv = oklab(c[mask]), oklab(v[mask])
    chroma_c = np.hypot(labc[:, 1], labc[:, 2]).mean()
    chroma_v = np.hypot(labv[:, 1], labv[:, 2]).mean()
    hue_c = math.degrees(math.atan2(labc[:, 2].mean(), labc[:, 1].mean()))
    hue_v = math.degrees(math.atan2(labv[:, 2].mean(), labv[:, 1].mean()))
    hue = (hue_v - hue_c + 180) % 360 - 180

    def code(y):
        return float(255 * srgb_encoded(np.array(y)))
    return {"stops": round(float((lv - lc).mean()), 3), "rms": round(float(np.sqrt(((lv - lc) ** 2).mean())), 3),
            "contrast": round(float(lv.std() - lc.std()), 3),
            "chroma": round(float(chroma_v / chroma_c) if chroma_c > 1e-4 else 1.0, 3),
            "hue": round(float(hue), 1) if min(chroma_c, chroma_v) > 0.01 else None,
            "black": [round(code(np.percentile(yc, 0.5)), 1), round(code(np.percentile(yv, 0.5)), 1)],
            "p5": [round(code(np.percentile(yc, 5)), 1), round(code(np.percentile(yv, 5)), 1)],
            "p95": [round(code(np.percentile(yc, 95)), 1), round(code(np.percentile(yv, 95)), 1)],
            "pixels": int(mask.sum())}


def match_spread(shown, light):
    """how far a shot's light is from a picture of the lt2 run, up to one exposure: the median absolute deviation
    of the log2 ratio of their luminances over the pixels both show in the mid-tones (below the tone map's
    shoulder); about 0.01 for the none view (the same light, a frame a few seconds on), 0.05 to 1 for the lanes'"""
    import numpy as np
    ys, yl = luminance(shown), luminance(light)
    mask = (ys > 0.005) & (ys < 0.6) & (yl > 0.002)
    if mask.sum() < 1000:
        return 9.0
    r = np.log2(ys[mask] / yl[mask])
    return float(np.median(np.abs(r - np.median(r))))


def view_phase(folder, planned):
    """each raw shot's view: HALO_LT2_VIEW=cycle:CYCLE steps one view every CYCLE frames from lt2's first frame and
    the shots are at known seconds of the scenario's clock, a frame each 1/60 s (debug.frame_time), so one unknown,
    the cycle's phase at the run's first shot (CYCLE x 8 frames), names every shot. It is the phase whose none views
    match the lt2 run's pictures best (match_spread), summed over the run's cameras. Returns {camera index: {view:
    shot path}} and the evidence"""
    count, first = len(planned["scenes"]), planned["views"][0]
    spreads = []
    for j in range(count):
        shown = png_light(folder / "lt2" / "shots" / f"at{j}.png")
        spreads.append([match_spread(shown, halves_light(folder / "raw" / "shots" / f"at{j * len(VIEWS) + k}.rgba16f"))
                        for k in range(len(VIEWS))])

    def views_at(phase, j):
        frames = [round(60 * (planned["views"][j * len(VIEWS) + k] - first)) for k in range(len(VIEWS))]
        return [((f + phase) // CYCLE) % len(VIEWS) for f in frames]
    totals = []
    for phase in range(CYCLE * len(VIEWS)):
        named = [views_at(phase, j) for j in range(count)]
        totals.append(sum(spreads[j][named[j].index(0)] if 0 in named[j] else 9.0 for j in range(count)))
    phase = min(range(len(totals)), key=lambda p: totals[p])
    # (the next phase that names another shot the none view of some camera)
    chosen = [views_at(phase, j).index(0) for j in range(count)]
    rivals = [totals[p] for p in range(len(totals))
              if [views_at(p, j).index(0) if 0 in views_at(p, j) else -1 for j in range(count)] != chosen]
    rival = min(rivals) if rivals else None
    out = {j: {VIEWS[v]: folder / "raw" / "shots" / f"at{j * len(VIEWS) + k}.rgba16f"
               for k, v in enumerate(views_at(phase, j))} for j in range(count)}
    say(f"lt2_classic_drift: {folder.name}: the views' phase {phase} (the none views off the lt2 pictures by "
        f"{totals[phase]:.3f} summed, the best other naming's {rival})")
    # (decided by 0.03 at least: the none view matches to about 0.01 a camera, the nearest lane view by 0.04 or more
    # in one camera of the run at least)
    if rival is not None and not totals[phase] + 0.03 <= rival:
        raise SystemExit(f"lt2_classic_drift: {folder}: the views' order is not clear ({spreads})")
    return out, {"phase": phase, "spread": round(totals[phase], 4), "rival": rival,
                 "cameras": [[round(x, 3) for x in row] for row in spreads]}


def bakes_whole(log, bsps):
    """the ticks (1/30 s) at which an lt2 run's log says a bake became whole or was read whole from the cache, one
    a BSP the run visits: [] when fewer than its BSPs (the shots of the BSPs after it would show a bake under way)"""
    import re
    tick, found = 0, []
    for line in Path(log).read_text(errors="replace").splitlines():
        m = re.search(r"network test: tick (\d+)", line)
        if m:
            tick = int(m.group(1))
        elif "lt2 bake: whole" in line or ("lt2 bake:" in line and "texels read from" in line):
            found.append(tick)
    return found if len(found) >= bsps else []


def measure_level(folder):
    planned = json.loads((folder / "plan.json").read_text())
    bsps = []
    for cam in planned["cams"]:
        if not bsps or bsps[-1] != cam[0]:
            bsps.append(cam[0])
    for run in ("lt2", "raw"):
        ticks = bakes_whole(folder / run / "halo.log", len(bsps))
        say(f"lt2_classic_drift: {folder.name} {run}: bakes whole at ticks {ticks or 'NOT ALL'}"
            f" (first shots at {planned['main'][0] * 30:.0f})")
    results = {}
    phases, evidence = view_phase(folder, planned)
    for index, name in enumerate(planned["scenes"]):
        classic_png = folder / "classic" / "shots" / f"at{index}.png"
        lt2_png = folder / "lt2" / "shots" / f"at{index}.png"
        raw = [folder / "raw" / "shots" / f"at{index * len(VIEWS) + k}.rgba16f" for k in range(len(VIEWS))]
        if not classic_png.exists() or not lt2_png.exists() or not all(p.exists() for p in raw):
            results[name] = {"missing": True}
            continue
        results[name] = scene_numbers(name, classic_png, lt2_png, phases[index], folder.parent.parent,
                                      {"phase": evidence["phase"], "spreads": evidence["cameras"][index],
                                       "none": str(phases[index]["none"].name)})
    return results


def scene_numbers(name, classic_png, lt2_png, view_paths, out, views_check, ui_png=None, classes_png=None,
                  objects_json=None):
    """a scene's numbers and pictures: classic's and lt2's pictures (PNG files) and lt2's views at exposure 1 with no
    tone map ({view: a debug.screenshot_halves file}: none, vis and TERMS' at least); the side-by-sides into out. With
    classes_png (the replay mode's: ui_masks' classes_<j>.png) each object class's pixels are a region too (the
    weapons with the first-person view's; "objects" all of them, "structure" the rest less them) and each class's
    crop (classic | lt2 | lt2 at exposure 1 | the difference) is <name>_<class>.png"""
    import numpy as np
    from PIL import Image
    scene = SCENES.get(name, {})
    c, l2 = png_light(classic_png), png_light(lt2_png)
    views = {view: halves_light(path) for view, path in view_paths.items()}
    light = views["none"]
    e1 = neutral(light)
    h, w = luminance(c).shape
    # the overlay (the PRACTICE mark): pixels classic and lt2 draw alike, not black; and with ui_png (the replay
    # mode's) every pixel the frame's interface drew last, the tutorial hints' translucent text among them
    overlay = (np.abs(c - l2).max(axis=-1) < 1e-6) & (luminance(c) > 0.002)
    if ui_png is not None and Path(ui_png).exists():
        overlay |= np.asarray(Image.open(ui_png).convert("L")) > 127
    # the sky: pixels every lane's view draws alike, the vis view's hashed hues too (lt2 lights none of them and
    # finds no triangle there; a surface no lane lights still shows its triangle's hue in the vis view), not black
    terms = [views[t] for t in ("vis",) + TERMS]
    spread = np.max([np.abs(t - terms[0]).max(axis=-1) for t in terms[1:]], axis=0)
    sky = (spread < 1e-3 * np.maximum(luminance(terms[0]), 1e-3) + 1e-5) & (luminance(light) > 0.002) & ~overlay
    valid = ~overlay
    regions = {"frame": valid, "sky": sky & valid, "rest": ~sky & valid}
    classes = None
    if classes_png is not None and Path(classes_png).exists():
        classes = np.asarray(Image.open(classes_png))
        for cls, values in CLASS_REGIONS.items():
            regions[cls] = np.isin(classes, values) & valid
        regions["objects"] = (classes > 0) & valid
        regions["structure"] = ~sky & (classes == 0) & valid
    for row in range(3):
        for col in range(4):
            cell = np.zeros((h, w), bool)
            cell[row * h // 3:(row + 1) * h // 3, col * w // 4:(col + 1) * w // 4] = True
            regions[f"r{row}c{col}"] = cell & valid
    variants = {"lt2": l2, "lt2_e1": e1, "lt2_raw": light}
    numbers = {}
    for region, mask in regions.items():
        numbers[region] = {v: region_numbers(c, img, mask) for v, img in variants.items()}
        if numbers[region]["lt2"] is None:
            continue
        # (each lane's share of the lanes' light: the still, direct and reflect views' luminance over their sum;
        # the movers view is a share itself at the structure's pixels, not light, so it is left out. At an object's
        # it is the object's still light (lt2_final's movers' rgb), and the still view the structure's, not the
        # object's: there the movers view stands in the still's place)
        diffuse = "movers" if region in CLASS_REGIONS or region == "objects" else "still"
        parts = {t: float(luminance(views[t])[mask].mean()) for t in (diffuse, "direct", "reflect")}
        total = sum(parts.values())
        numbers[region]["terms"] = {t: round(v / total, 3) if total > 1e-6 else None for t, v in parts.items()}
        # (the reflections' part of the picture: none's light less the picture without them, over none's)
        if "noreflect" in views:
            whole = float(luminance(views["none"])[mask].mean())
            numbers[region]["reflection_part"] = round(
                1.0 - float(luminance(views["noreflect"])[mask].mean()) / whole, 3) if whole > 1e-6 else None
    # the exposure the lt2 run showed: lt2 over lt2 at exposure 1 where both are mid-tones (no shoulder)
    y2, ye = luminance(l2), luminance(e1)
    mid = valid & ~sky & (ye > 0.01) & (ye < 0.5) & (y2 > 0.01) & (y2 < 0.5)
    exposure = float(np.median(np.log2(y2[mid] / ye[mid]))) if mid.sum() > 100 else None
    shoulder = float((light.max(axis=-1)[valid] >= 0.8).mean())
    result = {"scene": scene, "regions": numbers, "exposure_stops": exposure, "views_check": views_check,
              "past_shoulder": round(shoulder, 4), "classic_clipped":
              round(float((c.max(axis=-1)[valid] >= 0.99).mean()), 4)}
    if objects_json is not None and Path(objects_json).exists():
        result["objects"] = json.loads(Path(objects_json).read_text())
    # the side-by-side: classic | lt2 | lt2 at exposure 1 | the difference in stops (lt2 against classic)
    stops = np.log2(luminance(l2) + EPS) - np.log2(luminance(c) + EPS)
    t = np.clip(stops / 3.0, -1, 1)
    diff = np.stack([np.where(t > 0, t, 0), np.zeros_like(t), np.where(t < 0, -t, 0)], -1)
    diff = diff * 0.85 + 0.15 * np.minimum(luminance(c), 1)[..., None]
    diff[overlay] = 0.0
    tiles = [Image.open(classic_png).convert("RGB"), Image.open(lt2_png).convert("RGB"),
             Image.fromarray((255 * np.clip(srgb_encoded(e1), 0, 1)).astype(np.uint8)),
             Image.fromarray((255 * np.clip(diff, 0, 1)).astype(np.uint8))]
    captions = ["classic", "lt2 (default)", "lt2, exposure 1", "lt2 / classic: red brighter, blue darker (3 stops full)"]
    side = Image.new("RGB", (w * 4, h + 28))
    from PIL import ImageDraw
    draw = ImageDraw.Draw(side)
    for k, tile in enumerate(tiles):
        side.paste(tile, (k * w, 28))
        draw.text((k * w + 8, 8), captions[k], fill=(255, 255, 255))
    frame = numbers["frame"]["lt2"]
    draw.text((8, h + 4 - 20), f"{name}: lt2 {frame['stops']:+.2f} stops", fill=(255, 255, 0))
    side.save(out / f"{name}.png")
    if classes is not None:
        class_crops(name, out, tiles, diff, regions, numbers)
    terms_side = Image.new("RGB", (w * 4, h))
    for k, term in enumerate(TERMS):
        terms_side.paste(Image.fromarray((255 * np.clip(srgb_encoded(views[term]), 0, 1)).astype(np.uint8)),
                         (k * w, 0))
    terms_side.save(out / f"{name}_terms.jpg", quality=88)
    return result


def class_crops(name, out, tiles, diff, regions, numbers, pad=24, least=280):
    """each object class's crop, <name>_<class>.png: the box about its largest object (its pixels' largest connected
    run, pad more; where scipy is not there, about all its pixels), classic | lt2 | lt2 at exposure 1 | the difference
    in stops (outside the class dimmed), enlarged to least pixels high at least"""
    import numpy as np
    from PIL import Image, ImageDraw
    try:
        from scipy import ndimage
    except ImportError:
        ndimage = None
    for cls in CLASS_REGIONS:
        mask = regions[cls]
        if numbers.get(cls, {}).get("lt2") is None:
            continue
        largest = mask
        if ndimage is not None:
            # (a figure's parts a few pixels apart, its rifle across its arm, joined first)
            runs, count = ndimage.label(ndimage.binary_dilation(mask, iterations=4))
            if count > 1:
                sizes = np.bincount(runs[mask], minlength=count + 1)
                largest = mask & (runs == int(np.argmax(sizes[1:]) + 1))
        rows, cols = np.nonzero(largest)
        h, w = mask.shape
        y0, y1 = max(int(rows.min()) - pad, 0), min(int(rows.max()) + pad + 1, h)
        x0, x1 = max(int(cols.min()) - pad, 0), min(int(cols.max()) + pad + 1, w)
        shown = diff.copy()
        shown[~mask] *= 0.25
        parts = [t.crop((x0, y0, x1, y1)) for t in tiles[:3]] + \
            [Image.fromarray((255 * np.clip(shown, 0, 1)).astype(np.uint8)).crop((x0, y0, x1, y1))]
        scale = max(1, -(-least // (y1 - y0)))
        cw, ch = (x1 - x0) * scale, (y1 - y0) * scale
        sheet = Image.new("RGB", (cw * 4, ch + 22))
        draw = ImageDraw.Draw(sheet)
        for k, part in enumerate(parts):
            sheet.paste(part.resize((cw, ch), Image.NEAREST), (k * cw, 22))
        n = numbers[cls]
        draw.text((6, 5), f"{name} {cls}: lt2 {n['lt2']['stops']:+.2f}, at exposure 1 {n['lt2_raw']['stops']:+.2f} "
                  f"stops (classic | lt2 | lt2 exposure 1 | difference, x{scale})", fill=(255, 255, 0))
        sheet.save(out / f"{name}_{cls}.png")


# ---------- the replay mode: each level recorded once, lt2 drawn again by any build's replay

def chosen_scenes(args):
    """the scenes a command takes: --quick's, --levels' or every one"""
    if getattr(args, "quick", False) or getattr(args, "objects", False):
        return (list(QUICK) if getattr(args, "quick", False) else []) + \
            (list(OBJECT_SCENES) if getattr(args, "objects", False) else [])
    if getattr(args, "scenes", None):
        return args.scenes.split(",")
    if getattr(args, "levels", None):
        levels = args.levels.split(",")
        return [n for n, s in SCENES.items() if s["level"] in levels]
    return list(SCENES)


def build_replay(host, ref, game=False):
    """the replay built on the rig (goat-rig build <ref> linux_replay), and the game first with game; the ref its
    build is found by (a short sha's 10 digits)"""
    for extra in ([[]] if game else []) + [["linux_replay"]]:
        result = subprocess.run([sys.executable, str(RIG), f"@{host}", "build", ref, *extra], capture_output=True,
                                text=True)
        if result.returncode:
            raise SystemExit(f"lt2_classic_drift: building {ref} failed:\n{(result.stdout + result.stderr)[-2000:]}")
    if 7 <= len(ref) < 10 and all(c in "0123456789abcdef" for c in ref):
        # (goat-rig names a commit's tree by its first 10 digits, sha-<10>: a shorter sha given is pinned to them)
        sha = ssh(host, f"git -C ~/goat-rig/repo.git rev-parse --verify -q {ref}^{{commit}}", check=False).strip()
        ref = sha[:10] or ref
    return ref


def tree_of(ref):
    import rt2_scorecard
    return f"goat-rig/builds/{rt2_scorecard.build_folder(ref)}"


def bake_key(host, ref):
    """the bake cache's folder for a build: its BAKE_SOURCES' git objects, hashed (with the build's own key of each
    file, lt2_bake_key: the bake's version, its kernels' code, the structure and its lights)"""
    import hashlib
    tree = tree_of(ref)
    objects = ssh(host, f"cd ~/{tree} && git ls-tree HEAD -- " + " ".join(BAKE_SOURCES))
    return hashlib.sha256(objects.encode()).hexdigest()[:16]


def service(host, ref, recording, env=(), slot=0):
    """the build's replay serving a recording on the rig (under goat-rig's shared GPU lock), with a pipeline cache of
    its own (slot: one a replay at once, each saving its own file), so that only a build's first replay compiles its
    pipelines"""
    import rt2_scorecard
    cache = f"{REPLAY_REMOTE}/pipelines/{rt2_scorecard.build_folder(ref)}-{slot}.bin"
    # (omarchy: the Radeon, the GPU its games draw with; an offscreen replay would otherwise take the RTX 3090,
    # discrete first, which the machine's other work holds: tools/rig/f8-moment's replay_gpu)
    gpu = ["VK_DRIVER_FILES=/usr/share/vulkan/icd.d/radeon_icd.json"] if host == "omarchy" else []
    return rt2_scorecard.Service(host, rt2_scorecard.replay_path(ref), recording,
                                 [*gpu, f"HALO_VULKAN_PIPELINE_CACHE={cache}", *env], "shared")


def service_log(svc):
    svc.errors.seek(0)
    return svc.errors.read().decode(errors="replace")


def recording_keys(host, ref, levels):
    """the keys a build's recordings of levels are kept under (rec/<level>@<key>): its game side's hash, as
    tools/rt2_bench.py keys its recordings (rt2_bench_hosts.game_key: every file but the replay side's and the known
    non-render areas', so a change of what the game sends the renderer, #1743's vertex flags say, re-keys them and a
    stale recording is never replayed), and the level's staging here (its cameras, cues and shots, the variants'
    settings): {level: key}"""
    import hashlib
    import rt2_bench_hosts
    # (the build's worktree by goat-rig's name for it, rt2_bench_hosts.tree_of's: a commit's sha-<10 digits>, a short
    # sha pinned to them by build_replay)
    line = ssh(host, rt2_bench_hosts.key_command(host, ref)).strip()
    if not line:
        raise SystemExit(f"lt2_classic_drift: {ref} is not built on {host}")
    keys = {}
    for level in levels:
        cams, cues, main = level_plan(level)
        staging = json.dumps([cams, cues, main, SIZE, rt2_clips.true_classic_env(), variant_env("lt2", "~", "bake"),
                              env_common(level, [], [])], sort_keys=True, default=str)
        keys[level] = line.split()[1] + hashlib.sha256(staging.encode()).hexdigest()[:6]
    return keys


def record(args):
    """each level's classic and lt2 runs recorded (HALO_RENDER_RECORD, HALO_RENDER_MARKS) with the game's own
    pictures at the shots; the recordings' frames of the shots found (the replay's target_reads)"""
    home = rig_home(args.host)
    names = chosen_scenes(args)
    levels = sorted({SCENES[n]["level"] for n in names})
    args.build = build_replay(args.host, args.build, game=True)
    key = bake_key(args.host, args.build)
    bake = f"{home}/{REPLAY_REMOTE}/bake/{key}"
    sha = ssh(args.host, f"git -C ~/{tree_of(args.build)} rev-parse --short=10 HEAD").strip()
    rkeys = recording_keys(args.host, args.build, levels)
    ssh(args.host, f"mkdir -p {bake} ~/{REPLAY_REMOTE}/pipelines")
    say(f"lt2_classic_drift: recording {args.build} ({sha}), its recordings' keys {rkeys}")
    if args.masks_only:
        # (the interface's masks made again for recordings there already)
        for level in levels:
            folder = f"{REPLAY_REMOTE}/rec/{level}@{rkeys[level]}"
            ui_masks(args.host, args.build, folder, json.loads(ssh(args.host, f"cat ~/{folder}/plan.json"))
                     ["frames"]["classic"])
        return

    def one_level(level):
        # (every scene of the level recorded, whichever were asked for: the recording serves the full measure too)
        scenes = level_cams(level)
        cams, cues, main = level_plan(level)
        rkey = rkeys[level]
        folder = f"{REPLAY_REMOTE}/rec/{level}@{rkey}"
        ssh(args.host, f"rm -rf ~/{folder} && mkdir -p ~/{folder}")
        labels = {v: f"drift-rec-{level}-{v}" for v in ("classic", "lt2")}
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            jobs = [pool.submit(play, args.host, labels[v], args.build,
                                env_common(level, cues, main) + variant_env(v, home, bake) +
                                [f"HALO_RENDER_RECORD={home}/{folder}/{v}.hrpl", "HALO_RENDER_MARKS=1"],
                                args.seconds) for v in ("classic", "lt2")]
            codes = [job.result() for job in jobs]
        for v, label in labels.items():
            ssh(args.host, f"mkdir -p ~/{folder}/{v} && cd ~/goat-rig/runs/{label}/game && cp -r shots halo.log "
                           f"~/{folder}/{v}/ && rm -rf ~/goat-rig/runs/{label}", check=False)
        if any(codes):
            raise SystemExit(f"lt2_classic_drift: {level}'s recording runs failed ({codes})")
        frames = {}
        for v in ("classic", "lt2"):
            svc = service(args.host, args.build, f"{folder}/{v}.hrpl")
            try:
                info = svc.ask({"cmd": "info"})
            finally:
                svc.close()
            reads = info.get("target_reads")
            if reads is None:
                raise SystemExit(f"lt2_classic_drift: {args.build}'s replay names no target_reads (a build before "
                                 "the replay mode's hooks)")
            if len(reads) != len(main):
                raise SystemExit(f"lt2_classic_drift: {level} {v}: {len(reads)} frames read back, {len(main)} "
                                 f"shots planned ({reads})")
            frames[v] = reads
        ui_masks(args.host, args.build, folder, frames["classic"])
        size = ssh(args.host, f"du -sh ~/{folder} | cut -f1").strip()
        # (whether the game's own lt2 pictures show whole bakes: each BSP's whole, or read whole, before its first
        # shot; only then is the replay's frame the game's picture (measure's views_check "game"). A level whose bakes
        # were not in the cache yet bakes as it plays: record it again after a measure has baked it)
        log = ssh(args.host, f"cat ~/{folder}/lt2/halo.log", check=False)
        whole = game_bakes_whole(log, cams, main)
        planned = {"scenes": [n for n, _ in scenes], "cams": cams, "cues": cues, "main": main, "frames": frames,
                   "build": args.build, "sha": sha, "bake": key, "recording_key": rkey, "game_bakes_whole": whole,
                   "recorded": time.strftime("%Y-%m-%d %H:%M")}
        ssh(args.host, f"cat > ~/{folder}/plan.json <<'EOF'\n{json.dumps(planned, indent=1)}\nEOF\n")
        say(f"lt2_classic_drift: {level} recorded ({size}): shots at frames {frames}; the game's bakes whole at its "
            f"shots: {whole}")
        return level

    started = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.parallel) as pool:
        list(pool.map(one_level, levels))
    say(f"lt2_classic_drift: recorded {', '.join(levels)} in {time.monotonic() - started:.0f} s")


# the draws of the interface (the replay's marks' kinds): the text, the HUD, the letterbox, debug drawing
UI_KINDS = ("hud", "text", "menu_widget", "cinematic_letterbox", "debug")
# the objects' classes (classes_<j>.png's values, 1 up): a draw's owner's object tag by its folder (the stock tags':
# characters\ the bipeds, the player's too; vehicles\; weapons\), the first-person view's draws (the weapon and the
# arms) apart, every other object (scenery, machines, equipment) the last
CLASSES = ("biped", "vehicle", "weapon", "first_person", "object")
# the classes' regions (their values in classes_<j>.png): the weapons with the first-person view's, which is also a
# region of its own
CLASS_REGIONS = {"biped": (1,), "vehicle": (2,), "weapon": (3, 4), "first_person": (4,), "object": (5,)}


def draw_class(draw):
    """a draw's object class (CLASSES' number, 1 up), 0 for a draw no object owns"""
    kind = draw.get("kind")
    if kind == "first_person":
        return 4
    if kind != "world_object":
        return 0
    path = ((draw.get("tags") or {}).get("object") or "").lower()
    for k, folder in enumerate(("characters\\", "vehicles\\", "weapons\\")):
        if path.startswith(folder):
            return k + 1
    return 5


def ui_masks(host, ref, folder, frames):
    """each shot's interface (the PRACTICE mark, a tutorial hint's translucent text) as a mask, ui_<j>.png in the
    recording's folder: the pixels whose last draw was the interface's, from the classic recording's ID buffer and
    its draws' marks (HALO_RENDER_MARKS); classic and lt2 draw the same interface. And its objects' classes, from the
    same: classes_<j>.png, each pixel its topmost draw's class (draw_class), and objects_<j>.json, each class's owners
    and their pixels"""
    import base64
    import io
    import zlib
    import numpy as np
    from PIL import Image
    svc = service(host, ref, f"{folder}/classic.hrpl")

    def put(name, data):
        subprocess.run(["ssh", "-o", "BatchMode=yes", target(host), f"cat > ~/{folder}/{name}"], input=data,
                       check=True)
    try:
        for j, n in enumerate(frames):
            reply = svc.ask({"cmd": "frame", "n": n, "ids": True, "inline": True, "compress": True})
            draws = svc.ask({"cmd": "draws", "n": n})["draws"]
            ui = np.array(sorted(d["i"] + 1 for d in draws if d.get("kind") in UI_KINDS), np.uint32)
            data = (zlib.decompress(base64.b64decode(reply["ids_zlib_base64"])) if "ids_zlib_base64" in reply
                    else base64.b64decode(reply["ids_base64"]))
            ids = np.frombuffer(data, np.uint32)[:reply["width"] * reply["height"]].reshape(reply["height"],
                                                                                          reply["width"])
            mask = np.isin(ids, ui) & (ids > 0)
            picture = io.BytesIO()
            Image.fromarray((mask * 255).astype(np.uint8)).save(picture, "PNG")
            put(f"ui_{j}.png", picture.getvalue())
            # (the ID buffer holds a draw's number plus one: each number's class, and each owner's pixels)
            table = np.zeros(len(draws) + 2, np.uint8)
            for d in draws:
                table[d["i"] + 1] = draw_class(d)
            classes = table[np.minimum(ids, len(draws) + 1)]
            counts = np.bincount(ids.ravel(), minlength=len(draws) + 2)
            owners = {}
            for d in draws:
                k = int(table[d["i"] + 1])
                if k and counts[d["i"] + 1]:
                    by = owners.setdefault(CLASSES[k - 1], {})
                    label = d.get("label") or "?"
                    by[label] = by.get(label, 0) + int(counts[d["i"] + 1])
            picture = io.BytesIO()
            Image.fromarray(classes).save(picture, "PNG")
            put(f"classes_{j}.png", picture.getvalue())
            put(f"objects_{j}.json", json.dumps(owners, indent=1).encode())
            say(f"lt2_classic_drift: {folder}: shot {j}'s interface, {mask.mean():.2%} of the frame; its objects "
                + ", ".join(f"{c} {(classes == k + 1).mean():.2%}" for k, c in enumerate(CLASSES)))
    finally:
        svc.close()


def game_bakes_whole(log, cams, main):
    """from an lt2 run's log: for each shot, whether every BSP the run had reached by then had its bake whole (made
    or read) before the shot's tick"""
    import re
    tick, wholes = 0, []
    for line in log.splitlines():
        m = re.search(r"network test: tick (\d+)", line)
        if m:
            tick = int(m.group(1))
        elif "lt2 bake: whole" in line or ("lt2 bake:" in line and "texels read from" in line):
            wholes.append(tick)
    out, bsps = [], []
    for cam, second in zip(cams, main):
        if not bsps or bsps[-1] != cam[0]:
            bsps.append(cam[0])
        out.append(len([t for t in wholes if t <= second * 30]) >= len(bsps))
    return out


def warm_frames(level, planned, j):
    """the frames played whole before camera j's shot: from its BSP's switch (an objects' run's: OBJECT_WARM)"""
    if LEVELS.get(level, {}).get("objects"):
        return OBJECT_WARM
    return round((planned["main"][j] - bsp_start(level, planned, j)) / FRAME)


def bsp_start(level, planned, j):
    """the scenario's second at which camera j's BSP was switched to (its first camera's cue less the bake's wait)"""
    cams, main = planned["cams"], planned["main"]
    k = j
    while k > 0 and cams[k - 1][0] == cams[j][0]:
        k -= 1
    wait = LEVELS.get(level, {}).get("bake_wait", BAKE_WAIT)
    return main[k] - SHOT - wait + 0.5


def bake_level(args, level, home, key, folder):
    """a level's plan, and its bakes in the build's cache: where the cache has none of the level yet (no <level>.whole
    marker), each camera's frame held, the world still, until the bake is whole and settled and written (rt_frames'
    until_baked: the lamps there are those of its shot, the BSP's first ones may still change), so that no measured
    frame waits for a bake"""
    planned = json.loads(ssh(args.host, f"cat ~/{folder}/plan.json"))
    planned["folder"] = folder
    recording = f"{folder}/lt2.hrpl"
    bake = f"{home}/{REPLAY_REMOTE}/bake/{key}"
    env = [f"HALO_LT2_BAKE_CACHE={bake}", "HALO_LT2_BAKE_MS=60", LT2_CLOCK]
    frames = planned["frames"]["lt2"]
    status = {}
    marker = f"{bake}/{Path(folder).name}.whole"  # (<level>@<recording key>: its cameras)
    if ssh(args.host, f"test -e {marker} && echo yes || true").strip() != "yes":
        started = time.monotonic()
        svc = service(args.host, args.build, recording, env)
        try:
            for j, cam in enumerate(planned["cams"]):
                # (played from the BSP's switch, as the measure plays it, then held)
                reply = svc.ask({"cmd": "rt_frames", "n": frames[j], "hold": args.bake_plays, "last": 1,
                                 "warm": warm_frames(level, planned, j),
                                 "until_baked": True})
                if "baked" not in reply:
                    raise SystemExit(f"lt2_classic_drift: {args.build}'s replay has no until_baked (a build before "
                                     "the replay mode's hooks)")
                if not reply["baked"]:
                    # (a10's bsp 6 in the replay: its lattice never made there, so the bake held is bsp 1's, begun
                    # again for the sky and never settled; its numbers then say so, views_check's "game" too)
                    status.setdefault("unsettled", []).append(planned["scenes"][j])
                    say(f"lt2_classic_drift: {level} bsp {cam[0]} camera {j}: the bake not settled in "
                        f"{args.bake_plays} plays (--bake-plays): measured as it is")
                else:
                    say(f"lt2_classic_drift: {level} bsp {cam[0]} camera {j}: whole at the hold's play "
                        f"{reply['baked_at']}")
        finally:
            (Path(args.out).expanduser() / f"bake-{level}.log").write_text(service_log(svc))
            svc.close()
        ssh(args.host, f"touch {marker}")
        status["baked"] = round(time.monotonic() - started)
        say(f"lt2_classic_drift: {level}: baked in {status['baked']} s")
    return planned, status


def replay_scene(args, level, planned, name, home, key, work, slot):
    """a scene drawn by the build's replay from its level's lt2 recording in one play: its frame as players see it
    (every frame from its BSP's switch played whole, so its exposure adapted as in the game's), then held, the world
    still, with each raw view in turn (HALO_TONE_MAP_SKIP and HALO_LT2_VIEW switched without the lighting's restart,
    SWITCH_EVERY plays each, for the temporal upscaler's history to settle) and its half floats kept: <name>/lt2.png
    and <name>/<view>.rgba16f in the work folder. Returns what the play said of the bake"""
    folder = planned["folder"]
    frames = planned["frames"]["lt2"]
    j = planned["scenes"].index(name)
    n = frames[j]
    whole = warm_frames(level, planned, j)
    out = f"{home}/{work}/{level}/{name}"
    env = [f"HALO_LT2_BAKE_CACHE={home}/{REPLAY_REMOTE}/bake/{key}", "HALO_LT2_BAKE_MS=60", LT2_CLOCK, *args.env]
    svc = service(args.host, args.build, f"{folder}/lt2.hrpl", env, slot)
    try:
        ssh(args.host, f"rm -rf {out} && mkdir -p {out}")
        svc.ask({"cmd": "rt_set", "env": "-HALO_TONE_MAP_SKIP -HALO_LT2_VIEW"})
        reply = svc.ask({"cmd": "rt_frames", "n": n, "warm": whole, "hold": 1 + SWITCH_EVERY * len(RAW_VIEWS),
                         "switch_every": SWITCH_EVERY, "switch_env": "|".join(
                             "HALO_TONE_MAP_SKIP=1 " + VIEW_ENV.get(view, f"HALO_LT2_VIEW={view}")
                             for view in RAW_VIEWS),
                         "halves": True, "last": 1, "dir": out})
    finally:
        (Path(args.out).expanduser() / f"replay-{name}.log").write_text(service_log(svc))
        svc.close()
    pictures = {p["k"]: p for p in reply.get("pictures", [])}
    if "png" not in pictures.get(1, {}):
        raise SystemExit(f"lt2_classic_drift: {name}: the replay gave no picture of its frame ({str(reply)[:600]})")
    moves = [f"mv {pictures[1]['png']} {out}/lt2.png"]
    for i, view in enumerate(RAW_VIEWS):
        halves = pictures.get(1 + SWITCH_EVERY * (i + 1), {}).get("halves")
        if not halves:
            raise SystemExit(f"lt2_classic_drift: {name} {view}: no half floats (a replay without the replay mode's "
                             "hooks, or display.hdr off?)")
        moves.append(f"mv {halves} {out}/{view}.rgba16f")
    ssh(args.host, " && ".join(moves) + f" && rm -f {out}/rt_*")
    return {"frame": n, "whole": whole, "baked": reply.get("baked"), "ms": reply.get("ms")}


def measure_replay(args):
    """lt2's frames drawn again by --build's replay from the kept recordings, classic's kept pictures, measured as
    measure does; results.json, table.md and the pictures into --out"""
    started = time.monotonic()
    bad = [e for e in args.env if "=" not in e or not e.split("=", 1)[0].isidentifier() or any(c.isspace() for c in e)]
    if bad:
        raise SystemExit(f"lt2_classic_drift: --env takes VAR=VALUE, no spaces: {bad}")
    out = Path(args.out).expanduser()
    out.mkdir(parents=True, exist_ok=True)
    names = chosen_scenes(args)
    home = rig_home(args.host)
    if args.env:
        say(f"lt2_classic_drift: the replays' environment overridden: {' '.join(args.env)}")
    args.build = build_replay(args.host, args.build)
    key = bake_key(args.host, args.build)
    import rt2_scorecard
    # (a folder of this measure's own: two measures of one build at once, by two people, each emptied the other's
    # at its start, its half floats gone under it)
    work = f"{REPLAY_REMOTE}/measure/{rt2_scorecard.build_folder(args.build)}-{os.getpid()}-{int(time.time())}"
    ssh(args.host, f"rm -rf ~/{work} && mkdir -p ~/{work} {home}/{REPLAY_REMOTE}/bake/{key} "
                   f"~/{REPLAY_REMOTE}/pipelines")
    say(f"lt2_classic_drift: {args.build} built, its bake cache {key} ({time.monotonic() - started:.0f} s)")
    by_level = {}
    for name in names:
        by_level.setdefault(SCENES[name]["level"], []).append(name)
    # (the recordings of the build's own game side: rec/<level>@<key>; another's only when asked, --recorded)
    if args.recorded:
        rkeys = {level: args.recorded for level in by_level}
        say(f"lt2_classic_drift: the recordings of key {args.recorded} (--recorded), whatever {args.build}'s game "
            "side is")
    else:
        rkeys = recording_keys(args.host, args.build, by_level)
    folders = {level: f"{REPLAY_REMOTE}/rec/{level}@{rkeys[level]}" for level in by_level}
    missing = [level for level, folder in folders.items()
               if ssh(args.host, f"test -e ~/{folder}/plan.json && echo yes || true").strip() != "yes"]
    if missing:
        there = ssh(args.host, f"ls ~/{REPLAY_REMOTE}/rec 2>/dev/null || true").split()
        raise SystemExit(f"lt2_classic_drift: no recording of {', '.join(missing)} for {args.build}'s game side "
                         f"(keys {rkeys}; there are {there}): record --build {args.build} first (the game sends the "
                         "renderer something else than the recordings' build did)")
    plans, states = {}, {}
    for level in sorted(by_level):
        plans[level], states[level] = bake_level(args, level, home, key, folders[level])
        # (the objects' classes, for a recording made before them: from its classic recording, once)
        if ssh(args.host, f"test -e ~/{folders[level]}/classes_0.png && echo yes || true").strip() != "yes":
            ui_masks(args.host, args.build, folders[level], plans[level]["frames"]["classic"])
    say(f"lt2_classic_drift: the bakes ready ({time.monotonic() - started:.0f} s)")
    # (the kept classic pictures and the game's own lt2 ones first: small)
    local = out / "replay"
    subprocess.run(["rm", "-rf", str(local)], check=True)
    local.mkdir(parents=True)
    subprocess.run(f"ssh -o BatchMode=yes {target(args.host)} 'cd ~/{REPLAY_REMOTE}/rec && tar cf - "
                   + " ".join(f"--transform s,^{level}@{rkeys[level]},{level}, {level}@{rkeys[level]}/classic/shots "
                              f"{level}@{rkeys[level]}/lt2/shots {level}@{rkeys[level]}/plan.json "
                              f"$(command ls -d {level}@{rkeys[level]}/ui_*.png {level}@{rkeys[level]}/classes_*.png "
                              f"{level}@{rkeys[level]}/objects_*.json 2>/dev/null)" for level in by_level)
                   + f"' | tar xf - -C {shlex.quote(str(local))}", shell=True, check=True)

    def measured(name, play):
        """a scene's pictures fetched and measured as its play ends (its half floats then let go, unless
        --keep-halves: 44 MB a scene)"""
        level = SCENES[name]["level"]
        planned = plans[level]
        j = planned["scenes"].index(name)
        subprocess.run(f"ssh -o BatchMode=yes {target(args.host)} 'cd ~/{work} && tar cf - {level}/{name} | "
                       f"zstd -q -1' | zstd -dq | tar xf - -C {shlex.quote(str(local))}", shell=True, check=True)
        found = {view: local / level / name / f"{view}.rgba16f" for view in RAW_VIEWS}
        lt2_png = local / level / name / "lt2.png"
        classic_png = local / level / "classic" / "shots" / f"at{j}.png"
        if not lt2_png.exists() or not classic_png.exists() or not all(p.exists() for p in found.values()):
            return {"missing": True}
        check = {"replay": args.build, "recorded": planned["build"], "recorded_sha": planned.get("sha"),
                 "recording_key": rkeys[level], "frame": planned["frames"]["lt2"][j], "play": play,
                 "bake": states[level], "env": args.env}
        # (the replay's lt2 against the game's own picture of the same frame: equal when the replay is the recording's
        # build and the bake the game showed was the cache's)
        game_png = local / level / "lt2" / "shots" / f"at{j}.png"
        if game_png.exists():
            check["game"] = picture_match(game_png, lt2_png)
            whole = planned.get("game_bakes_whole")
            check["game"]["game_bake_whole"] = whole[j] if whole else None
            if not check["game"]["game_bake_whole"]:
                say(f"lt2_classic_drift: {name}: the game's bake was not whole at its shot (the recording run baked "
                    "it as it played): its own picture is no reference for the replay's; record the level again now "
                    "that the measure has baked it")
        result = scene_numbers(name, classic_png, lt2_png, found, out, check, local / level / f"ui_{j}.png",
                               local / level / f"classes_{j}.png", local / level / f"objects_{j}.json")
        if not args.keep_halves:
            for path in found.values():
                path.unlink()
        say(f"lt2_classic_drift: {name}: the replay's lt2 against the game's picture: {check.get('game')}")
        return result

    # (one play a scene, args.services at once: goat-rig's picture slots; each measured here as it ends)
    results = {}
    with concurrent.futures.ThreadPoolExecutor(max_workers=args.services) as pool:
        jobs = {pool.submit(replay_scene, args, SCENES[name]["level"], plans[SCENES[name]["level"]], name, home,
                            key, work, k % args.services): name for k, name in enumerate(names)}
        for job in concurrent.futures.as_completed(jobs):
            name = jobs[job]
            play = job.result()
            say(f"lt2_classic_drift: {name} replayed ({play}, {time.monotonic() - started:.0f} s)")
            if play["baked"] is False:
                say(f"lt2_classic_drift: {name}: the bake was under way at its frame (its numbers show a bake "
                    "being made)")
            results[name] = measured(name, play)
    results = {name: results[name] for name in names}
    (out / "results.json").write_text(json.dumps(results, indent=1))
    table = table_md(results)
    (out / "table.md").write_text(table)
    print(table)
    ssh(args.host, f"rm -rf ~/{work}", check=False)
    say(f"lt2_classic_drift: measured {len(names)} scenes in {time.monotonic() - started:.0f} s")


def picture_match(a, b):
    """two pictures' difference: the share of pixels that differ, the most a channel differs (8-bit), and the mean
    luminance's ratio in stops"""
    import numpy as np
    from PIL import Image
    x = np.asarray(Image.open(a).convert("RGB"), np.int16)
    y = np.asarray(Image.open(b).convert("RGB"), np.int16)
    if x.shape != y.shape:
        return {"size": [list(x.shape), list(y.shape)]}
    d = np.abs(x - y).max(axis=-1)
    ya, yb = luminance(srgb_linear(x / 255.0)).mean(), luminance(srgb_linear(y / 255.0)).mean()
    return {"differ": round(float((d > 0).mean()), 5), "most": int(d.max()),
            "stops": round(float(np.log2((yb + EPS) / (ya + EPS))), 4)}


def measure(args):
    if getattr(args, "build", None):
        return measure_replay(args)
    out = Path(args.out).expanduser()
    results = {}
    for folder in sorted((out / "raw").iterdir()):
        if (folder / "plan.json").exists():
            results.update(measure_level(folder))
    if getattr(args, "scenes", None):
        results = {name: r for name, r in results.items() if name in args.scenes.split(",")}
    (out / "results.json").write_text(json.dumps(results, indent=1))
    table = table_md(results)
    (out / "table.md").write_text(table)
    print(table)


def table_md(results):
    """the table of each scene's surfaces (the frame less the sky and the overlay): lt2 against classic in stops
    and what makes it (exposure: lt2 over lt2 at exposure 1; tone map: at exposure 1 over the raw light; bake: the
    raw light over classic, which with the three adds up to lt2's), its contrast, chroma, hue and levels, the lanes'
    shares of the raw light; then the sky's, and each scene's 4x3 grid of lt2's and the raw light's stops"""
    lines = ["| Scene | Place | lt2 (stops) | exposure | tone map | bake | bake rms | contrast | chroma | hue | "
             "black c/l2 | p5 c/l2 | p95 c/l2 | still/direct/reflect | reflections' part |", "|" + "---|" * 15]
    grids = []
    for name, r in results.items():
        if r.get("missing"):
            lines.append(f"| {name} | (missing) |" + " |" * 12)
            continue
        f = r["regions"]["rest"] if r["regions"]["rest"]["lt2"] else r["regions"]["frame"]
        l2, e1, raw = f["lt2"], f["lt2_e1"], f["lt2_raw"]
        hue = "" if l2["hue"] is None else f"{l2['hue']:+.0f}"
        terms = f.get("terms") or {}
        share = "/".join(f"{100 * (terms.get(t) or 0):.0f}" for t in ("still", "direct", "reflect"))
        lines.append(f"| {name} | {r['scene'].get('place', '')} | {l2['stops']:+.2f} | "
                     f"{l2['stops'] - e1['stops']:+.2f} | {e1['stops'] - raw['stops']:+.2f} | {raw['stops']:+.2f} | "
                     f"{raw['rms']:.2f} | "
                     f"{l2['contrast']:+.2f} | x{l2['chroma']:.2f} | {hue} | "
                     f"{l2['black'][0]:.0f}/{l2['black'][1]:.0f} | {l2['p5'][0]:.0f}/{l2['p5'][1]:.0f} | "
                     f"{l2['p95'][0]:.0f}/{l2['p95'][1]:.0f} | {share} | {part_of(f)} |")
        sky = r["regions"]["sky"]["lt2"]
        grid = [f"{name} (lt2 | raw, stops; unlit by lt2 {sky['stops']:+.2f} over {sky['pixels']} px)" if sky else
                f"{name} (lt2 | raw, stops; nothing unlit by lt2)"]
        for row in range(3):
            cells = [r["regions"][f"r{row}c{col}"] for col in range(4)]
            grid.append("  " + " ".join(f"{c['lt2']['stops']:+5.2f}" if c["lt2"] else "   - " for c in cells) +
                        "  |  " + " ".join(f"{c['lt2_raw']['stops']:+5.2f}" if c["lt2_raw"] else "   - "
                                           for c in cells))
        grids.append("\n".join(grid))
    return "\n".join(lines) + "\n\n" + objects_md(results) + "```\n" + "\n\n".join(grids) + "\n```\n"


def objects_md(results):
    """the objects' table: each scene's object classes (the replay mode's ID buffer), their pixels, lt2 against
    classic and what makes it, as the surfaces' table has them, with the objects together and the structure (the
    surfaces less the objects) beside them"""
    lines = ["| Scene | Class | pixels | lt2 (stops) | exposure | bake | bake rms | contrast | chroma | hue | "
             "p95 c/l2 | still (movers)/direct/reflect | reflections' part |", "|" + "---|" * 13]
    for name, r in results.items():
        regions = r.get("regions") or {}
        for cls in (*CLASS_REGIONS, "objects", "structure"):
            f = regions.get(cls)
            if not f or not f.get("lt2"):
                continue
            l2, e1, raw = f["lt2"], f["lt2_e1"], f["lt2_raw"]
            hue = "" if l2["hue"] is None else f"{l2['hue']:+.0f}"
            terms = f.get("terms") or {}
            diffuse = "movers" if "movers" in terms else "still"
            share = "/".join(f"{100 * (terms.get(t) or 0):.0f}" for t in (diffuse, "direct", "reflect"))
            lines.append(f"| {name} | {cls} | {l2['pixels']} | {l2['stops']:+.2f} | "
                         f"{l2['stops'] - e1['stops']:+.2f} | {raw['stops']:+.2f} | {raw['rms']:.2f} | "
                         f"{l2['contrast']:+.2f} | x{l2['chroma']:.2f} | {hue} | "
                         f"{l2['p95'][0]:.0f}/{l2['p95'][1]:.0f} | {share} | {part_of(f)} |")
    return "\n".join(lines) + "\n\n" if len(lines) > 2 else ""


def part_of(region):
    """a region's reflections' part of the picture, in percent (the noreflect view's), or blank"""
    part = region.get("reflection_part")
    return "" if part is None else f"{100 * part:.0f}%"


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rig-doors", help=argparse.SUPPRESS)
    sub = parser.add_subparsers(dest="command")
    p = sub.add_parser("doors")
    p.add_argument("level")
    p.add_argument("--host", default=HOST)
    p.add_argument("--most-radius", type=float, default=6.0)
    for name in ("shoot", "all"):
        p = sub.add_parser(name)
        p.add_argument("--build", required=True)
        p.add_argument("--out", required=True)
        p.add_argument("--levels")
        p.add_argument("--host", default=HOST)
        p.add_argument("--seconds", type=float, default=115)
        p.add_argument("--parallel", type=int, default=1, help="levels at once (each plays two runs at once)")
        p.add_argument("--warm", type=float, default=0, help="first an lt2 run that holds each BSP this many "
                       "seconds, for bakes the timeline does not finish (a50, c10: 75)")
        p.add_argument("--warm-seconds", type=float, default=300, help="the warm run's limit in real seconds")
        p.add_argument("--scenes", help="only these scenes' levels played (each whole) and these scenes measured")
        p.add_argument("--classic-from", help="no classic run: its frames copied from an earlier --out of the "
                       "same plans (what lt2 changes does not change them)")
    p = sub.add_parser("record")
    p.add_argument("--build", required=True)
    p.add_argument("--levels")
    p.add_argument("--quick", action="store_true", help="only the levels of " + ", ".join(QUICK))
    p.add_argument("--objects", action="store_true", help="the objects' runs (" + ", ".join(OBJECT_SCENES) + ")")
    p.add_argument("--scenes", help="only these scenes' levels (each recorded whole)")
    p.add_argument("--host", default=HOST)
    p.add_argument("--seconds", type=float, default=115)
    p.add_argument("--parallel", type=int, default=1, help="levels at once (each records two runs at once)")
    p.add_argument("--masks-only", action="store_true", help="only the interface's masks (ui_<j>.png) made again "
                   "for the recordings there")
    p = sub.add_parser("measure")
    p.add_argument("--out", required=True)
    p.add_argument("--scenes", help="only these scenes measured")
    p.add_argument("--build", help="the replay mode: this build's replay draws lt2 from the recordings (record)")
    p.add_argument("--levels")
    p.add_argument("--quick", action="store_true", help="only " + ", ".join(QUICK))
    p.add_argument("--objects", action="store_true", help="the objects' scenes (" + ", ".join(OBJECT_SCENES) +
                   "), with --quick's if given too")
    p.add_argument("--host", default=HOST)
    p.add_argument("--services", type=int, default=3, help="replays at once (goat-rig's 3 picture slots)")
    p.add_argument("--bake-plays", type=int, default=3000, help="a camera's hold, at most, when its bake is not "
                   "cached")
    p.add_argument("--keep-halves", action="store_true", help="keep the raw views' half floats (out/replay)")
    p.add_argument("--env", action="append", default=[], metavar="VAR=VALUE", help="the replay mode: a variable for "
                   "every replay of lt2 (repeatable; results.json's views_check records it), e.g. "
                   "HALO_LT2_REFLECT_ANCHOR=0 or a debug view")
    p.add_argument("--recorded", help="the recordings of this key (rec/<level>@<key>) whatever the build's game "
                   "side is: a deliberate check across game sides, said in its output")
    p = sub.add_parser("survey")
    p.add_argument("level")
    p.add_argument("--build", required=True)
    p.add_argument("--out", required=True)
    p.add_argument("--host", default=HOST)
    p.add_argument("--bsps", help="only these BSPs' thresholds")
    p.add_argument("--extra", help="more cameras: \"bsp x y z yaw pitch;...\"")
    p.add_argument("--no-doors", action="store_true")
    p.add_argument("--most-radius", type=float, default=6.0)
    p.add_argument("--seconds", type=float, default=115)
    args = parser.parse_args()
    if args.rig_doors:
        return rig_doors(args.rig_doors)
    if args.command == "doors":
        for p in doors(args.level, args.host, args.most_radius):
            print(json.dumps(p), "->", door_cameras(p))
    elif args.command == "survey":
        survey(args)
    elif args.command == "shoot":
        shoot(args)
    elif args.command == "record":
        record(args)
    elif args.command == "measure":
        measure(args)
    elif args.command == "all":
        shoot(args)
        measure(args)
    else:
        parser.print_help()
    return 0


if __name__ == "__main__":
    sys.exit(main())
