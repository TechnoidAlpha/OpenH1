# The replay service's protocol

`halo_replay <recording> --serve` replays a render recording
(`HALO_RENDER_RECORD`: `port/android/host/host_render_record.h`) and answers
requests about its frames: their pictures, which draw made each pixel, what
each draw was and what each draw costs the GPU and the CPU. A client (a review tool, a script, an agent) starts it as
a child process and talks to it in JSON lines. This document is what a client
may rely on; the code is `port/tools/replay/host_render_replay.c`, shared by
Metal's replay (`port/macos/tools/halo_replay.m`, `ninja macos_replay`) and
Vulkan's (`port/linux/vulkan/tools/halo_replay.c`, `ninja linux_replay`;
`ninja windows_replay` builds it for Windows, `build/windows/halo_replay.exe`,
with the Windows host's renderer, and CI keeps it as the `halo-windows-replay`
artifact).

Recordings and the pictures the service draws hold the game's art: keep them
on your own machines.

## Transport

- One request a line on standard input, one reply a line on standard output,
  in order. The log is on standard error. A client sends one request at a
  time and waits for its reply; it may run more than one service on the same
  recording (one for the frames, one for thumbnails, say).
- The service runs locally or over ssh (`ssh <host> halo_replay <recording>
  --serve`, the recording copied there first). Over ssh, ask for inline
  replies (`"inline": true`) and compressed ones (`"compress": true`); ssh's
  own compression helps little on top.
- A failed request is `{"ok": false, "error": "<words>"}`; the service carries
  on. If the replayed stream itself stops (`"the stream stopped"`), the
  service exits after replying.
- `{"cmd": "quit"}` ends it (as does closing its standard input).

## Versions

`info`'s `"protocol"` is the protocol's version, `HOST_RENDER_REPLAY_PROTOCOL`
in `host_render_replay.h`: **3**. `"protocols"` lists every version the
service serves: a version 3 service serves version 1's and 2's clients
unchanged (version 2 added `cost` and `info`'s `protocols`, `capabilities`
and `cost_methods`; version 3 added `hold` and the `hold` and `linear`
capabilities; nothing earlier changed). `cost`'s `"cpu"` and `info`'s
`call_kinds` were added to version 2 later: a service has them if its
`capabilities` has `"cpu_cost"`, and `reload` to version 3 later: a service
has it if its `capabilities` has `"reload"`. The version is raised when a
request or a reply changes so that a client of the old version would misread
it; added fields do not raise it, and a client ignores fields it does not
know. A service without `"protocol"` speaks version 1, and one without
`"protocols"` serves only its `"protocol"`. A client takes a service when
one of the versions it speaks is in `"protocols"` (else `"protocol"`), and
otherwise refuses it and says so.

## Requests

### info

```json
{"cmd": "info"}
{"ok": true, "protocol": 3, "protocols": [1, 2, 3], "frames": 1676, "width": 2560, "height": 1440,
 "backend": "metal", "build": "85ccc010a", "marks": true, "records": 4196312,
 "capabilities": ["frame", "draws", "thumbs", "hold", "linear", "ids", "pick", "cost", "cpu_cost"], "cost_methods": ["subtract"]}
```

`frames`: the recording's frames, numbered from 0. `width`, `height`: the
last frame's back buffer (a frame's own size is in its `frame` reply).
`backend`: `"metal"` or `"vulkan"`. `build`: the replay's git commit, which a
client can key a cache of pictures on (with `backend`). `marks`: the
recording has MARK records (`debug.render_marks`, below). `records`: the
stream's records. `capabilities`: what this service does (`hold` and
`linear`: the hold below and its EXR pictures; `ids` and `pick`
need the backend's ID buffer, `cost` its GPU timing; `cpu_cost`: `cost`
takes `"cpu"`). `cost_methods`: the methods `cost` can measure draws with
(below), the default last. `call_kinds` (where the backend counts its calls
of the driver, Vulkan's): the kinds `cost`'s `"cpu"` counts them by.
`lt_unit` (a service started with `HALO_LT_UNIT`, below): the light-list unit's counts so far.

### frame

```json
{"cmd": "frame", "n": 120, "png": "/abs/120.png", "ids": "/abs/120.ids"}
{"ok": true, "n": 120, "ms": 54.2, "width": 2560, "height": 1440}
```

Frame `n` is played exactly (the frames before it first; seeking back plays
from the start again, the frames more than eight before the one asked for
without their GPU work) and its picture is the back buffer it presents.

- `"png": <path>`: the picture written there as a PNG (stored, not
  deflated: fast to write).
- `"image": "qoi"`: the picture as a [QOI](https://qoiformat.org) file
  (lossless RGB, smaller than PNG on the game's frames and a few times faster
  to make), written to `"qoi"` (or `"png"`) when given.
- `"ids": <path>` writes the ID buffer there; `"ids": true` asks for it
  inline. Without `ids` the frame is played once, for its picture alone,
  which is faster.
- `"inline": true`: no files; the reply carries `"png_base64"` (or
  `"qoi_base64"`) and, with `ids`, `"ids_base64"`.
- `"compress": true` (with `inline`): the PNG is deflated, and the ID buffer
  comes as `"ids_zlib_base64"`, a zlib stream, in place of `"ids_base64"`. A
  client accepts either. A 1440p frame's reply with its ID buffer is about
  11 MB instead of 34.

`ms` is the time the play took. `width` and `height` are the frame's picture.

### The ID buffer

`width` x `height` little-endian `uint32`, row-major from the top-left: each
pixel's topmost draw that changed it, as the draw's number in its frame plus
one (0: no draw). A draw is a `DRAW`, `DRAW_INDICES`, `DRAW_INDEXED` or
`DRAW_IMMEDIATE` record of the frame, counted from 0 in the order they were
recorded: the `"i"` of `draws` and `pick`. A draw counts where it changed the
pixel's value: an alpha-tested leaf's pixels, not its quad's cut-out corners.
It covers the draws into the target the frame presents. On a backend without
one, `frame` with `ids` and `pick` answer an error.

### draws

```json
{"cmd": "draws", "n": 120}
{"ok": true, "n": 120, "frame": {"n": 120, "present": 3, ...the view, below}, "draws": [<draw>, ...]}
```

Every draw of the frame, in order. `frame.present` is the frame's present
record's number.

### pick

```json
{"cmd": "pick", "n": 120, "x": 640, "y": 360}
{"ok": true, "n": 120, "x": 640, "y": 360, "stack": [<draw>, ...]}
```

The draws that changed the pixel, topmost first, up to 8
(`HOST_RENDER_REPLAY_ID_DEPTH`). It plays the frame with its ID buffer if the
frame last played was another; a pick on the frame last asked for with
`ids` is immediate.

### thumbs

```json
{"cmd": "thumbs", "every": 30, "width": 160, "dir": "/abs/thumbs"}
{"ok": true, "thumbs": [{"n": 0, "png": "/abs/thumbs/thumb_0.png"}, {"n": 30, "png": "..."}, ...]}
```

Small pictures for a timeline: every `every`th frame (default 30), or the
frames of `"frames": [n, ...]`, scaled to `width` pixels across (default 160).
Written to `dir` as `thumb_<n>.png` (`thumb_<n>.qoi` and `"qoi"` with `"image":
"qoi"`); with `"inline": true` or no `dir`, each is `{"n", "png_base64"}` (or
`"qoi_base64"`), deflated with `"compress": true`. A frame that cannot be
played is left out.

### hold

```json
{"cmd": "hold", "n": 2210, "frames": 120, "shots": [1, 30, 120], "dir": "/abs/hold", "linear": true}
{"ok": true, "n": 2210, "frames": 120, "reset": false, "reprojection": "identity", "linear_source": "display",
 "shots": [{"k": 1, "png": "/abs/hold/hold_2210_1.png", "exr": "/abs/hold/hold_2210_1.exr"}, ...],
 "width": 1920, "height": 1080, "ms": 4120.3}
```

Frame `n` held: the world frozen at it while the temporal passes run on, the
still camera to measure their noise and convergence with (shimmer,
swelling). Play 1 is the frame played exactly, as `frame` plays it; plays 2
to `frames` (default 120) are the frame played again where it is, after
itself, each record as recorded but:

- the reprojection is the identity: MOTION's RESOLVE matrix the identity (a
  pixel was where it is), the pre-pass's previous camera and corners its
  own, and the previous frame's constants (CONSTANTS past register 192) left
  out, so that the current ones stand for them;
- the frame's number advances by one a play: the pre-pass's `history[1]`,
  which every ray-traced pass turns its noise by (the occlusion's rays, the
  lights' shadows, the bounce's pixel a tile). No pass seeds its noise from
  a clock;
- the jitter stays the frame's (it is in its projection).

With `"reset": true` play 1 is held too, its histories begun again (the
pre-pass's `history[0]` 0, MOTION's frame-before flag 0, the temporal
technique's reset): frame 1 against 120 is then convergence from nothing.

- `"shots"`: the plays whose pictures are kept (default 1, 30 and 120), as
  `dir/hold_<n>_<k>.png` (`.qoi` with `"image": "qoi"`); with `"inline":
  true` or no `dir`, each is `{"k", "png_base64"}` (or `"qoi_base64"`).
- `"linear": true`: each shot also as an OpenEXR file (`.exr`, or
  `"exr_base64"` inline): scanline, uncompressed, half-float B, G and R,
  linear light. `linear_source` says what it is the linear light of:
  `"display"`, the presented picture's sRGB decoded (the back buffer is an
  SDR picture; a backend that reads its linear target before the tone map
  would say `"scene"`).

A frame asked for after a hold is played from the start again, exactly.

With `"keep_held": true` (where `capabilities` has `"keep_held"`), if frame
`n` is already resident in the backend, `hold` skips rewinding to frame 0 and
re-renders frame `n` in place with `reset` forced (`~40 ms` warm on an RTX
4090).

### reload

A debug request, for trying a kernel's change on a held frame without
building the game again or recording it again:

```json
{"cmd": "reload", "dir": "/abs/spv-b", "keep_held": true}
{"ok": true, "keep_held": true, "dir": "/abs/spv-b"}
```

From the next frame played, the backend's own kernels are read again from
the folder's SPIR-V files, `<source>.spv` (Vulkan's light-transport pass:
`e1.vert.spv`, `e1.frag.spv`, from `port/linux/vulkan/lt/`), the built-in
ones where a file is not there; that pass's history begins again. Without
`"dir"`, the folder already read (or `HALO_LT_SHADER_DIR`, which also turns
the files on from the start) is read again. Passing `"keep_held": true`
(supported on `reload`, `rt_set`, and `rt_reload`) keeps the active frame's
scene, light lists, and BLASes resident so only changed SPIR-V pipelines
rebuild (`~150–200 ms` total with a subsequent `keep_held` `hold`). A change
is seen with a `hold` after it (`"reset": true`, and a shot after the first,
which is the frame as recorded). Flipping between two versions is a reload of
each folder: a kernel already made is not compiled again.
`tools/rt2_scorecard.py shader` compiles the GLSL, copies it and asks for
this. Only where `capabilities` has `"reload"`.

### rt_mesh_swap

Hot-swaps matching ray-traced meshes in place on an already-loaded replay
frame without rewinding to frame 0 or rebuilding unrelated BLASes (where
`capabilities` has `"rt_mesh_swap"`):

```json
{"cmd": "rt_mesh_swap", "tag": "weapons/assault rifle/assault rifle", "env": "HALO_MA5B_GEN2_VARIANT=enhanced"}
{"ok": true, "swapped": 2, "n": 140, "ms": 48.2, "set": ["HALO_MA5B_GEN2_VARIANT=enhanced"]}
```

Requires `"tag"` (folded Halo tag path, matched by FNV-1a hash against
`xgpu_world_rt_mesh.pad[2]`) or `"id"` (mesh ID), plus an optional `"env"`
string (same syntax as `rt_set`). Re-uploads only the matching live mesh
records from the recording up to the currently held frame, flushes pending
multi-node upgrades, and keeps the rest of the scene resident for a
`keep_held` `hold`.

### rt_set, rt_reload, rt_frames: the lighting workbench

Debug requests for the ray-traced lighting's workbench (`tools/rt2_bench.py`), where `capabilities` has
`"rt_set"` and `"rt_frames"`: a recording's frames drawn again with the ray-traced lighting's (lt2's) kernels or
settings changed, without the game, and measured.

```json
{"cmd": "rt_set", "env": "HALO_LT2_SUNS_FULL=1 -HALO_LT2_VIEW"}
{"ok": true, "set": ["HALO_LT2_SUNS_FULL=1", "-HALO_LT2_VIEW"], "dir": null}
{"cmd": "rt_reload", "dir": "/abs/spv", "env": "HALO_LT2_VIEW=direct"}
{"ok": true, "set": ["HALO_LT2_VIEW=direct"], "dir": "/abs/spv"}
```

`rt_set` sets the service's own environment (`VAR=value`; `-VAR` unsets it; separated by spaces), and lt2 reads its
`HALO_LT2_*` settings again (`xgpu_vulkan_lt_settings_generation`, `xgpu_vulkan_lt2_settings_fresh`: those it reads
once and keeps; a setting read only when the backend starts is not reached). `rt_reload` is that and
`reload` at once: the kernels read again from `dir`'s SPIR-V, or the build's own where `dir` is left out or `""`
(the reply's `dir` then `null`). Either begins the lighting's state again and lets go
of every picture kept, so the next frame is played from the recording's start. (`reload` itself now lets go of the
pictures kept too.)

A play from the recording's start begins the lighting's frame-to-frame state again, as at the stream's start (a
reload's `xgpu_vulkan_lt_restart_generation`): the game's light lists (the lighting is off until the first comes),
the stream's dynamic lights' cells, block and world, the pre-pass's guides and the ray-traced scene's texture slots.
lt2's bake is made again as the frames play (its disk cache, `HALO_LT2_BAKE_CACHE`, read where it holds the level),
and its exposure adapts again from the start.

```json
{"cmd": "rt_frames", "n": 1331, "count": 30, "warm": 60, "last": 20, "regions": [600, 300, 64, 64], "inline": true}
{"ok": true, "n": 1331, "mode": "frames", "plays": 30, "warm": 60,
 "pictures": [{"k": 30, "frame": 1360, "png_base64": "..."}],
 "stats": {"plays": [11, 30], "measured": 20, "mean": 0.0412, "rgb": [0.05, 0.04, 0.06],
           "regions": [{"box": [600, 300, 64, 64], "pixels": 4096, "mean": 0.12, "std": 0.004, "relative_std": 0.033}],
           "temporal_std": {"p50": 0.0003, "p99": 0.004, "relative_p50": 0.01, "relative_p99": 0.09}},
 "width": 1280, "height": 720, "ms": 2210.4}
```

Frames `n` to `n + count - 1` played exactly as recorded (the camera, the objects and the lights moving as they
did), always from the recording's start: the `warm` frames before `n` played whole (default 8; `-1`: every frame,
the game's sequence exactly, so the temporal passes' histories are the game's) and the rest without their GPU work,
as `frame`'s seek. With `"hold": H` instead, frame `n` played exactly and then held (as `hold` holds it, without its
reset unless `"reset": true`) for H plays in all. The last play's picture is kept (and every `"every"`th), as
`dir/rt_<n>_<k>.png` (`.qoi` with `"image": "qoi"`) or inline (`"compress"`).

With the Vulkan `pt_mean` capability, `HALO_PT=1` and `HALO_PT_REFERENCE=1`, a fixed single-view hold accepts
`"pt_mean": true`. The GPU averages each pixel's diffuse and specular light separately in RGBA32F before the
usual material composition and display mapping. Seeking and warmup finish before sampling. The mean covers
the last `last` plays, or the entire hold if omitted. The reply reports `pt_mean_plays`, the number actually
composited in the last picture. Each measured play resets the display's temporal antialiasing and upscaler
history. `rt_view` can also accumulate the individual raw light samples in that request.

`stats` measures the last `last` plays (default 20), as `tools/rt2_stability.py` does: the presented picture's
sRGB decoded to linear light, Rec. 709 luminance. `mean`: the plays' and pixels' mean luminance; `rgb`: the linear
colour's means; `temporal_std`: each pixel's standard deviation over the plays, its p50 and p99, absolute and
relative to the pixel's mean (where that is above 0.002), and its percentile is that tool's (the sorted values' at
p/100 x count); `regions` (`[x, y, w, h, ...]` in pixels from the top-left): each one's mean, its pixels' deviation's
mean (`std`) and that over its mean. Over a run of moving frames the deviation is the motion's as well as the
noise's; a hold's is the noise's. No pixels are masked (the bench's moments hide the HUD).

Where `capabilities` has `"halves"` (Vulkan's): `"halves": true` (with `dir`, played frames, not a hold) also
writes each kept picture's frame as its half floats, `dir/rt_<n>_<k>.rgba16f` in `debug.screenshot_halves`' format
(the bytes `H1HALF16`, the width and height as 32-bit little-endian numbers, then each pixel's RGBA halves, the top
row first), named by each picture's `"halves"` (null where the back buffer is not half floats: `display.hdr` off).
With `HALO_TONE_MAP_SKIP=1` in the service's environment (or `rt_set`'s: it is read each frame) the view is left as
drawn, not tone mapped, as the game leaves it with `debug.screenshot_halves`: the light at exposure 1, past 1.0
kept. `"until_baked": true` ends a hold once lt2's bake is whole for the frame (made, or read from
`HALO_LT2_BAKE_CACHE`) and nothing of it is under way (no bake begun again, no boxes baked again, no file being
read): the reply's `"baked_at"`, the play it was so at; every reply has `"baked"`, whether it was so at the last
play. `"switch_env": "VAR=value ...|VAR=value ...|..."` with `"switch_every": S` (a hold): before plays 2, 2 + S,
2 + 2S, ... the next set is taken into the environment (as `rt_set`'s `env`) and lt2's settings read again, without
its state begun again; the first play and each set's last (1, 1 + S, 1 + 2S, ...) are kept. A frame held with
`HALO_LT2_VIEW` switched so gives every view of one moment from one play. `tools/lt2_classic_drift.py`'s replay mode
uses them all. `info`'s `"target_reads"` lists the frames (at most 256) in which the game read a
picture back (`READ_TARGET`: its screenshots, `debug.screenshot_at`'s among them), so that a client finds the frame
of a picture the game saved.

### rt_view: lt2's light (the reference's views)

Where `capabilities` has `"rt_view"`: `rt_frames`'s play and reply, then the backend's view of the last play's
frame, or a view summed over the plays.

```json
{"cmd": "rt_view", "accumulate": "lt2,lt2_mask", "save": "/abs/folder", "n": 1360, "hold": 700, "last": 40}
{"ok": true, ...rt_frames's..., "exact": true,
 "accumulated": [{"view": "lt2", "plays": 40, "width": 1280, "height": 720, "batches": [5, ...],
                  "f32": "/abs/folder/lt2.f32"}, ...]}
```

The backend's views (Vulkan's): `lt2`, lt2's diffuse light (rgb, E / pi: `lt2_final`'s diffuse half), and
`lt2_mask` (r the vis's kind, g the suns' visibility, b the bake held), `xgpu_vulkan_lt2.h`'s
`xgpu_vulkan_lt2_view_read`.

`"accumulate"` (views, a comma between, at most 4): each one's rgb summed over the measured plays (the last `last`)
and saved as `save/<view>.f32`, 13 float32 a pixel, rows from the top: the mean rgb, the mean luminance (Rec. 709),
the luminance's deviation over the plays, and the mean luminance of each of 8 batches of the plays in turn (the
mean's error, where the plays are correlated, is the batches' spread / sqrt(8)). No `show` with it: no view picture.

`"converge": e` (with `"tile": s`, 128) ends the plays once the first view has converged, the hold then the most
plays: from the 64th measured play, every 32nd, each square of s pixels a side has its mean luminance in each batch,
and the 90th percentile over the squares of the mean's standard error over the mean (a square darker than 2% of the
picture's mean taken as that) must be under e. Its batches then take the plays in turn (play k in batch k mod 8),
for plays that are independent, as the reference's are. The reply adds `"converged"` and `"error"`, the error
reached; each view's `"plays"` says how many were summed.

### The light-list unit: HALO_LT_UNIT

A recording made by a build with the light list's inputs (`xgpu_stream.h`'s `LT_INPUTS`, sent before each
`LT_LIGHTS` while `HALO_RENDER_RECORD` is set: what `port/linux/game/lt_lights_build.c` reads of the game) can have
its light lists built again by that code, changed, without recording again: a service started with
`HALO_LT_UNIT=<lt_lights_unit.so>` (`ninja linux_lt_unit`, or `tools/rt2_bench.py ... --unit`, which compiles the
working tree's) builds each list from the inputs before it and hands the backend that list in place of the
recorded one. The level's light sources' triangles (`lt_emitters.c`'s share each frame) are taken from the
recorded list. A list with no inputs before it (an older recording) plays as recorded. `info`'s `lt_unit`:

```json
"lt_unit": {"path": "/home/me/goat-rig/rt2-bench/unit/0123/lt_lights_unit.so", "loaded": true, "rebuilt": 1361,
            "same": 1361, "differ": 0, "first_differ": 0, "as_recorded": 0}
```

`same`: lists byte for byte the recorded one (unchanged code: every one); `first_differ`: the game's list count of
the first other. A play from the recording's start forgets the inputs kept from the play before; `rt_set` or `rt_reload` naming another `HALO_LT_UNIT` loads that one (its counts begun again).

### cost

```json
{"cmd": "cost", "n": 2760, "repeats": 7, "all": true}
{"ok": true, "n": 2760, "method": "subtract", "repeats": 7, "plays": 2310, "frame_ms": 3.285,
 "frame_spread": 0.012, "repeat_exact": true,
 "passes": [{"i": 0, "kind": "sky", "width": 2560, "height": 1440, "draws": 65, "ms": 1.207, "spread": 0.004,
             "draws_ms": 0.468, "draws_spread": 0.022, "draws_sum_ms": 1.221}, ...],
 "draws": [{"i": 62, "pass": 0, "ms": 1.092, "spread": 0.016}, ...],
 "draws_ms": 2.33, "frame_draws": 278, "note": "...", "seconds": 10.9}
```

The GPU's time on frame `n`: the frame's, each pass's and each draw's. The
frame is played exactly once (unless it was the frame last played), then
played again where it is, after itself, as many times as the measure needs
(`plays`). `repeat_exact` says whether the first play again drew exactly the
frame's picture (it should; `false` means state leaks from one play to the
next). The frame asked for after a `cost` is played from the start again,
so its picture is exact.

- `repeats` (default 5, at most 64): the plays each figure is the median of.
- `"all": true`: every draw measured; `"draws": [i, ...]`: those; neither:
  the frame and its passes alone (fast: `repeats` plays). Every draw takes
  about `repeats` x 1.13 x (draws + passes) plays: 278 draws and 7 repeats,
  2310 plays in 11 s on an M-series Mac. A client measures every draw once, cheaply, then the
  few it cares about with more repeats.
- `"method"`: one of `info`'s `cost_methods`; by default the backend's own
  if it has one (Vulkan's `timestamps`), else `subtract`.

`frame_ms`: the time the GPU was busy with the frame (its passes' times
added). Each pass, in the order it was made: `kind` (what its first draw
was, or the backend's own pass: `aside` for a small target's pass put
aside, `anti-aliasing`, `copies`...), its target's size, its `draws`, its
`ms` (its part of `frame_ms`: from its start, or the end of the passes
before it, to its end) and, with `all`, `draws_ms`, what the frame takes
less without all its draws at once, and `draws_sum_ms`, its draws' `ms`
added. Each draw: its `pass` (null: none timed it) and its `ms`. Every
figure has its `spread`: the median of the repeats' distances from their
median, x 1.4826 (a normal distribution's standard deviation). A
difference smaller than about twice the two spreads together is noise.
`draws_ms`: the draws' `ms` added; `note`: the backend's words on what its
timing cannot see.

#### The methods

**subtract** (every backend). A draw's `ms` is what the frame takes less
without it: the frame played with the draw left out (not handed to the
backend; the state it was drawn with kept), between plays of the frame
whole, 8 draws between two, the whole's time the mean of the two about it
(so that the GPU's clocks, and other programs' work on the GPU, which change
over seconds, cancel), counted from the draw's pass on (the passes made
before it that ran before it cannot change: their time would be noise). It
is what removing or fixing the draw saves: its own vertices and pixels, and
what it costs later passes (a surface that gives the anti-aliasing edges to
work on, a target sampled later). It is the method for a tiler, where a
draw's pixels are shaded when its pass ends, not when it is drawn: Apple's
GPUs sample timestamps only where a pass's stages begin and end
(`MTLCounterSamplingPointAtStageBoundary`), and a pass ended at each draw
to time it would no longer be the pass it is (each draw's loads and stores,
its hidden surfaces no longer removed). A draw's `ms` can be negative:
within its spread, noise; beyond it, the draw made later work cheaper (an
opaque surface hiding what is behind it). Draws' costs do not add up: two
draws that hide each other each cost little, together much (`draws_ms`
against `draws_sum_ms`).

**timestamps** (Vulkan). A timestamp at the bottom of the pipeline before
and after each draw: the draw's own time. The timestamp before a draw waits
for the work before it, so draws an immediate GPU would overlap run one
after another; it does not see what a draw costs later passes; the first
draw of a pass carries the pass's load or clear; times come in steps of the
device's timestamp period (`note` gives `timestampPeriod` and
`timestampValidBits`). On a tiler it says little: draws are shaded at the
pass's end.

#### The CPU's time: "cpu"

```json
{"cmd": "cost", "n": 2760, "repeats": 7, "cpu": true}
{"ok": true, ..., "cpu": {"repeats": 7, "clock_ns": 7.9, "ticks_per_ms": 3700000.0,
  "frame_ms": 2.412, "frame_spread": 0.031, "wall_ms": 2.47, "after_ms": 0.21,
  "driver_ms": 1.13, "driver_spread": 0.02, "calls": 4312, "after_driver_ms": 0.09, "watched_ms": 2.66,
  "kinds": [{"kind": "draw", "calls": 640, "ms": 0.16, "spread": 0.004}, ...],
  "records": [{"type": "set_textures", "count": 512, "ms": 0.31, "spread": 0.01, "driver_ms": 0.02}, ...],
  "passes": [{"i": 0, "draws": 65, "ms": 0.52, "spread": 0.01, "driver_ms": 0.25, "calls": 610}, ...],
  "draws": [{"i": 62, "pass": 0, "ms": 0.0081, "spread": 0.0004, "own_ms": 0.0042,
             "driver_ms": 0.0031, "driver_spread": 0.0002,
             "calls": {"bind_pipeline": 1, "bind_descriptors": 2, "push_constants": 1, "draw": 1}}, ...],
  "draws_ms": 2.19, "draws_calls": 3920}}
```

With `"cpu": true` the reply has `cpu` too: the render thread's time on the
frame, which is the backend's code and the driver's under it (where the
game's render thread spends its time: decoding the stream, recording the
command buffers, submitting them). After the GPU's plays, the frame is
played again where it is `repeats` times without the GPU's timestamps, each
record timed on the render thread (the processor's counter read after the
replay has put back the memory it reads, and again once it is played: the
replay's own work is not counted), and, where the backend counts its calls
of the driver (`call_kinds`), `repeats` times more in turn with each of those
calls timed and counted. The memory the frame's play in order found changed
counts as written again in each play, so that the backend makes again what
it made then (textures decoded, vertices copied), as the game does each
frame.

- `frame_ms`: the frame's records' time added (the median of the plays).
  `wall_ms`: from the frame's first record to its end, waits included.
  `after_ms`: the records after its last draw (the anti-aliasing, the tone
  map, the present, the frame's end and its submission).
- `driver_ms`: the time inside the driver's calls (the clock's own cost,
  `clock_ns` a read, taken off each), `calls` their number; `kinds` by kind.
  `watched_ms` is `frame_ms` with the calls watched: what the watch itself
  costs, which `frame_ms` and each draw's `ms` do not carry.
- `records`: each record type's `count` in the frame, its time and the
  driver's within it.
- `passes`: each GPU pass's (as `passes` above numbers them; `null`: the
  draws no pass timed) draws' times added, the driver's and the calls.
- `draws`: every draw: `ms`, the records after the draw before it to it (its
  state: textures, constants, pipeline, vertices) and the draw itself;
  `own_ms`, the draw record's alone; `driver_ms` and `calls`, the driver's
  among them, by kind (only the kinds it made). `draws_ms` is their sum.

The kinds (Vulkan's, `xgpu_vulkan.h`): `bind_pipeline`, `bind_descriptors`,
`update_descriptors`, `allocate_descriptors` (and the pools' resets),
`push_constants`, `bind_buffers` (vertex and index), `dynamic_state`
(viewport, scissor, depth bias, blend constants, stencil reference,
topology), `draw` (and dispatches), `clear`, `begin_commands` and
`end_commands` (a command buffer begun and ended: the secondary command
buffers' and the submissions'), `execute_commands`, `rendering` (a dynamic
rendering begun or ended), `barrier`, `copy`, `query`, `submit`, `wait`
(semaphores waited for and read), `create` (samplers, views, images,
buffers, memory, command buffers made).

The clock is the processor's counter (x86's time stamp counter, AArch64's
virtual counter: an Apple GPU Mac's ticks are 41.7 ns), converted to
milliseconds against the monotonic clock over the plays (`ticks_per_ms`).
`clock_ns` is also a gauge of the processor's clock: a frame of the render
thread's is short, and a processor that idles between plays (a laptop's
powersave governor) may not raise its clock for it. On bosgame's i5-1135G7 the
Linux replay's figures were 2.2 times longer with the processor otherwise idle
(`clock_ns` 20.7) than with another process keeping it at its full clock
(7.0): compare machines at like `clock_ns`, or scale by it, and by the
records that make no driver calls (`constants`, `set_textures`,
`vertices`), the backend's own code on each.

The CPU's figures have the GPU's caveats: measure with nothing else running,
compare builds or machines measured alike, and a difference counts only past
the spreads. Two replays of one recording on two machines, or two drivers
on one GPU, compare draw by draw (by `i`): the same records, the same calls,
the driver's time and the backend's (`ms` less `driver_ms`) apart.

#### Accuracy

Measured on an M-series Mac (Metal), Blood Gulch at 2560x1440:

- **The frame and its passes**, against `HALO_METAL_PASS_TIMES` (each
  pass's time as the game takes it, on a normal replay of the same frames):
  frames 2751-2770 measured one by one with `cost` (5 repeats) have a median
  of 3.37 and 3.51 ms in two runs, the normal replay's busy time 3.57 and
  3.58 ms: within 6%. The passes by kind: 1.233 against 1.254 ms (the first
  pass), 0.042 against 0.041 (the HUD), 0.323 against 0.308
  (anti-aliasing), 0.576 against 0.618 (the aside passes), 0.090 against
  0.090 (copies). On a frame of 133 draws the passes agreed within 2%.
- **A draw's `ms`** (subtract, 9 repeats, two runs of one frame): on a quiet
  GPU the runs differ by a median of 0.005 ms, 0.013 ms at the 90th
  percentile, and the costliest draws by 0-12% (0.334 and 0.334 ms; 0.290
  and 0.293; 0.170 and 0.191). With other programs drawing on the GPU (a
  game, another replay) the differences grow five times (0.027 and 0.072
  ms): measure on a quiet GPU, and look at `frame_spread`.
- **Sums**: where draws hide each other, the draws' `ms` add up neither to
  the frame's nor to their pass's `draws_ms` (above: a first pass of 65
  draws, `draws_ms` 0.468, `draws_sum_ms` 1.221). Where they do not, they
  agree to their spreads (the shadow maps' aside passes: 0.072 against
  0.060 ms, 0.064 against 0.075).

Vulkan (an RTX 4090, `timestampPeriod` 1 ns, 64 valid bits): the passes'
shares of the frame match `debug.pass_times`' over the same frames within a
few points (the main pass 56% and 56%, anti-aliasing 22% and 22%). In ms,
the frame played again in place runs 25-50% longer than in an unpaced
replay (the GPU idles between the plays and its clocks drop): compare
shares, or builds measured alike.

**A build against another**: the same recording replayed by each build's
replay, each measured with `cost` in turn (not at once: they would share
the GPU), the draws matched by `i` and ranked by the difference of their
`ms`, a difference counted only past both spreads.

## A draw

Every draw has:

| Field | |
| --- | --- |
| `i` | its number in the frame (the ID buffer holds `i + 1`) |
| `kind` | what it belongs to (marks); `"other"` without marks |
| `label` | its owner's label (marks), else its record and primitive (`"draw_indexed triangles"`) |
| `id` | the owner's id (an object's handle, a widget's instance, a lightmap's `index << 16 \| material`), or `null` |
| `tags` | the tag paths known of the owner: `object`, `model`, `shader`, `bitmap` (only those known; `{}` without marks) |
| `source` | a menu widget's generator source, `{"file", "text"}`, or `null` |
| `category` | the game renderer's profile category (`rasterizer.h`'s), or `null` |
| `record` | `draw`, `draw_indices`, `draw_indexed` or `draw_immediate` |
| `primitive`, `count`, `prims` | the primitive, its vertex or index count, the primitives it makes |
| `pipeline` | the pipeline's number, as a string |
| `target`, `depth_target` | the colour and depth targets drawn into |
| `textures` | each bound stage: `{"stage", "source": "texture" \| "target" \| "image", "resource", "target", "format"}` (`resource` and `format` in hexadecimal) |

A menu widget's draw also has `widget`, its tag's path. Its `source.text` is
the widget's whole source attribute (`tools/menu_sources.py`: its `locate`
finds the generator function's line), and `source.file` its first word, the
generator's file.

`kind` is one of `other`, `world_object`, `first_person`, `bsp`, `sky`,
`decal`, `effect`, `particle`, `contrail`, `lightning`, `weather`, `water`,
`hud`, `text`, `menu_widget`, `cinematic_letterbox`, `debug`,
`detail_object`, `lens_flare`, `fog`, `screen_effect`, `light_volume`,
`shadow`, `clear`. A client shows a kind it does not know as `other`.

## Marks

A recording made with `debug.render_marks` (`HALO_RENDER_MARKS=1` beside
`HALO_RENDER_RECORD`, and `HALO_METAL_UNPACED=1` on a Mac) carries the
stream's MARK records (`port/linux/game/render_marks.c`,
`port/linux/src/xgpu_stream.h`): what each run of draws belongs to, and each
view's camera. `info`'s `marks` says whether it has them. With them, the
draws' `kind`, `label`, `id`, `tags`, `widget` and `source` are filled, and
`draws`' `frame` gains the frame's view:

| Field | |
| --- | --- |
| `map` | the map's name, or `null` |
| `tick` | the game tick |
| `window` | the view's window (split screen's), `null` for the frame's start |
| `camera` | `{"position": [x, y, z], "forward": [x, y, z], "up": [x, y, z], "fov": <horizontal, radians>}` |
| `viewport` | `[x, y, width, height]` in the back buffer's pixels |
| `views` | every view of the frame, each with the fields above: the frame's start's first (`window` `null`), then one per window |

The frame's own fields are its first window's view (or the frame's start's,
if it has no window). A recording without marks plays the same; its draws are
unnamed and its frame has `n` and `present` alone.

## Notes: build/notes.jsonl

A client may leave review notes on what it shows, in the checkout's
`build/notes.jsonl` (out of git), one JSON object a line; `tools/notes.py`
lists, batches and briefs them for whoever fixes them, and marks them taken,
answered and ready for review (`python tools/notes.py --help`). They are the
menu notes' format (`tools/menu_notes.py`, `build/menu_notes.jsonl`) with an
anchor. A client rewrites the file whole (to a temporary file, then renamed
over it) and reads it again when it changes.

| Field | |
| --- | --- |
| `id` | unique, short |
| `time` | when it was written, ISO 8601 UTC (`2026-11-08T00:00:00Z`) |
| `author` | who wrote it (`reviewer`) |
| `origin` | what wrote it (the client's name) |
| `kind` | `fix`, or `question` (no code changed until the reviewer answers on its thread) |
| `scope` | `variant`: this moment; `screen`: this thing (the object or tag wherever it draws); `everywhere`: every draw like it (its kind, its shader) |
| `status` | `open`, `in_progress`, `fixed` (ready for review: `done` is its older name), `closed` (approved) |
| `note` | the words, at most 2000 characters |
| `thread` | replies, `[{"author", "text", "time"}, ...]` |
| `anchor` | the moment, below |
| `picture` | the frame with the draw outlined, a PNG, as a path relative to the checkout (`build/inspector/notes/<id>.png`) |
| `after` | once fixed: the frame drawn again (`tools/notes.py fixed` renders it into `build/inspector/after/`) |
| `commit`, `changed` | once fixed: the fix's commit, when it was marked |

The anchor:

```json
{"recording": "build/r.hrpl", "frame": 120, "pixel": [640, 360],
 "draw": {"i": 3, "kind": "world_object", "label": "warthog #2", "id": 65558,
          "tags": {"object": "vehicles\\warthog\\warthog", "shader": "..."}, "source": null,
          "textures": [...], "pipeline": "12"},
 "camera": {...}, "map": "bloodgulch", "tick": 4200, "backend": "metal", "build": "85ccc010a",
 "source_name": "Metal"}
```

`recording` is relative to the checkout when it is in it. `draw` is the
picked draw as the service gave it (any of its fields), `null` for a note on
the frame as a whole; `camera`, `map` and `tick` are the frame's view;
`backend` and `build` are `info`'s; `source_name` is the client's name for the
service it drew the frame with.

A note on a menu widget (its draw's `kind` `menu_widget`) also carries the
menu notes' `screen`, `widget` and `source`, and is a menu note: its brief and
`fixed` are `tools/menu_notes.py`'s.
