# goat-rig: the test machines' shared kit

Build and run the game on **omarchy.fabric** (32 cores, has the MCC maps) and **5900x.fabric** (24 cores) without
cloning, building from zero or writing run scripts. Everything lives in `~/goat-rig` on each machine.

From a Mac checkout, `tools/rig/goat-rig @omarchy <command>` (or `@5900x`) runs the command on that machine over
ssh. The 5900X's fish shell never sees the arguments, so quote them as you would for bash. On the machine itself,
run `~/goat-rig/bin/goat-rig <command>`. The ssh target is `<name>.fabric` unless `~/.config/goat-rig/hosts` on the
Mac gives a `<name> <user@host>` line for it.

```sh
tools/rig/goat-rig @omarchy build my-branch          # prints the binary's path
tools/rig/goat-rig @omarchy run look --build my-branch --shots at:12 -- HALO_NETWORK_TEST=local:bloodgulch:slayer
tools/rig/goat-rig fetch omarchy:look ~/Desktop/look  # pictures, video, logs back to the Mac
```

Linux builds on an NVIDIA rig (the 5900X) and every Windows build are configured `--dlss`, and whatever targets a
build asks for, the DLSS module and its runtimes are built beside the binaries (and copied into bosgame's VM).

## Recipes

**1. One game, one picture** (12 s into the game; `at:12+4` keeps 5 frames):
```sh
goat-rig run shot --build my-branch --seconds 40 --shots at:12 -- \
  HALO_NETWORK_TEST=local:bloodgulch:slayer HALO_NETWORK_TEST_START=2
```

**2. Host and join, two instances** (Slayer; `bot:N` plays each one):
```sh
goat-rig run join --pair host:my-branch client:my-branch --seconds 70 --shots every:1200 -- \
  HALO_NETWORK_TEST=host:bloodgulch:slayer HALO_NETWORK_TEST_START=15 HALO_NETWORK_TEST_NAME=Hosty HALO_TEST_INPUT=bot:1 -- \
  HALO_NETWORK_TEST=join HALO_NETWORK_TEST_NAME=Joiny HALO_TEST_INPUT=bot:2
```
The settings after the first `--` are the host's, after the second the client's (`--env VAR=…` sets one for all).

**3. Split screen with player 2's input** (`p2 ` in `script:`, `p2:` in `menu:`): player 2 walks, then pauses.
```sh
goat-rig run split-pause --seconds 30 --shots at:10 -- HALO_NETWORK_TEST=local:bloodgulch:slayer \
  HALO_NETWORK_TEST_PLAYERS=2 HALO_NETWORK_TEST_START=2 "HALO_TEST_INPUT=script:5-7 p2 move=0,1; 8 p2 start"
```

**4. Co-op campaign, intro skipped** (a10). Both players vote to skip the intro with A, at 35 s and 39 s
on the menus' clock. The host's debug.txt then logs `co-op: skipping the cutscene (2 of 2 voted)`. The cue runs
a console line at a game second, counted from when the host's player has a unit.
```sh
V="menu:$(printf 'wait %.0s' $(seq 35))a wait wait wait a $(printf 'wait %.0s' $(seq 70))"
goat-rig run coop --pair host:my-branch client:my-branch --seconds 110 --shots every:900 -- \
  'HALO_NETWORK_TEST=host:levels\a10\a10:coop' HALO_NETWORK_TEST_START=12 \
  'HALO_NETWORK_TEST_CUES=40 player_enable_input 1' "HALO_TEST_INPUT=$V" -- HALO_NETWORK_TEST=join "HALO_TEST_INPUT=$V"
```
After the skip, the host stays in the cryo pod and the client spectates it ("You join them when they're on
foot"), even with the cue. The cross-play check let the intro play out and gave input back with
`'HALO_NETWORK_TEST_CUES=128 player_enable_input 1'` and `HALO_NETWORK_TEST_CUE_PLAYERS=1`.
Friends, invites and party follow need `--online` (a local MQTT broker and STUN inside the run's network). Use
`{run:<instance>}` for another instance's folder: `"HALO_FRIENDS=3 add @{run:client}/friends.txt"`.

**5. Fast headless determinism**:
```sh
goat-rig exec my-branch -- python3 tools/scorecard/identity.py --repeat                       # must pass
goat-rig exec my-branch -- python3 tools/scorecard/identity.py --repeat --mutation unseeded   # must fail
goat-rig run soak --fast --map bloodgulch --seconds 20 -- HALO_TEST_INPUT=bot:1   # about 200x real time
```
`--fast` draws nothing and runs at a fixed step, so it holds no GPU lock and several runs can go at once. Only a
game of one machine (`--map`) runs faster than real time. A `local:` or networked game runs at real time.

**6. Video at 60 fps** (each frame is 1/60 s of game time; `HALO_SCREENSHOT_FROM/UNTIL` pick the seconds):
```sh
goat-rig run clip --seconds 25 --video 60 -- HALO_NETWORK_TEST=local:bloodgulch:slayer HALO_NETWORK_TEST_START=2 \
  HALO_SCREENSHOT_FROM=8 HALO_SCREENSHOT_UNTIL=12 "HALO_TEST_INPUT=script:6-14 move=0,1; 8-12 look=0.3,0"
```

`video.framemd5` beside it holds each frame's MD5 as the game drew it (before the lossy encoding), so two runs'
frames compare exactly; `tools/rt2_clips.py --repeat` does that for the ray tracing's standard moments.

**7. OpenCE 359 as one side** (omarchy only; the build must have cross-play):
```sh
goat-rig run xplay --pair host:opence client:my-branch --seconds 75 --shots every:1500 -- \
  HALO_NETWORK_TEST=host:bloodgulch:slayer HALO_NETWORK_TEST_START=15 -- HALO_NETWORK_TEST=join
```
OpenCE always uses port 5150, so a pair with it runs only inside the run's private network, which never reaches
the real one.

**8. MCC maps** (omarchy only; never copy `~/goat-rig/mcc-maps` off omarchy). `--mcc host` gives the first
instance the maps and the others only `_shared` (to test the download). `--mcc all` gives every instance the maps.
```sh
goat-rig run mcc --mcc host --seconds 70 --shots at:25 -- \
  'HALO_NETWORK_TEST=host:mcc_maps\3021510694\mp_plains:slayer' HALO_NETWORK_TEST_START=10
```

**9. menu: the main menu as a player sees it** (its 3D scene, the ring and the sky, drawn; nothing pressed):
```sh
goat-rig run menu --build my-branch --menu 20 --shots at:12
```
`--menu [SECONDS]` (20 by default) is one game with no network test, which every other recipe jumps past the
menu with, so the menu's own scene is drawn and prepared. The summary then says whether only the ui map loaded
and stayed up. Any renderer or menu change gets one `--menu` run as part of its proof.

**10. Stress test with a co-op partner** (5900X, 4K): the host runs the stress test (a30, `benchmark.c`) and
waits for the client, which joins as its co-op partner without drawing anything (null renderer, tiny window). The
host keeps the partner updated over loopback and draws their Spartan link feed.
```sh
goat-rig run stress-pair --pair host:my-branch client:my-branch --size 3840x2160 --seconds 230 -- \
  HALO_STRESS_TEST=uncapped HALO_STRESS_TEST_PARTNER=1 -- \
  HALO_NETWORK_TEST=join HALO_NULL_RENDERER=1 HALO_WINDOW_SIZE=320x180 HALO_MAX_FPS=60 HALO_SKIP_CINEMATICS=1
```
The host's `halo.log` has `the partner brought beside the host`, `stress test:` lines with `2 players` and the feeds
drawn so far, and the `benchmark:` line with the fps and the game thread's time. Without the partner flag (one
instance, `HALO_STRESS_TEST=uncapped`) it is the solo stress test.

## bosgame: Windows and the RTX 3090

**bosgame** is the Windows test machine: a Windows 11 VM (`halo-win`) with an RTX 3090 passed through, so NVIDIA's
Windows driver and ray queries (`display.shadows ray_traced`, `display.ambient_occlusion ray_traced`) get tested
there. `goat-rig @bosgame build <branch>` cross-compiles the Windows build on omarchy (`goat-rig build --windows`:
clang and lld against the MSVC toolchain in `~/goat-rig/xwin`, the shared ccache, its own worktree
`builds/<branch>.win`; about 20 s from nothing, seconds when cached). `goat-rig @bosgame run <label> --build <branch>
[--seconds S] [--shots at:12+1] [--map M] [--bots N] [--menu] [--release] -- VAR=value ...` builds it, copies it to
bosgame and puts it in the VM (only when it differs from the one there), plays one local Slayer game through
`winvm run` (muted, loopback, port 25150, broadcast 127.255.255.255, no updates or services; the window shows on the
VM's own screen only), then keeps `halo.log`, `debug.txt`, the pictures (PNG), `result.json` and `summary.txt`
(frame and GPU times, stalls, the `vulkan: GPU` and ray-tracing lines) in omarchy's `~/goat-rig/runs/<label>/bosgame`;
`goat-rig fetch bosgame:<label> <dest>` brings them to the Mac. One run at a time (`~/goat-rig/bosgame.lock` on
bosgame, around winvm's own lock). A VM that is off is started by winvm and left running afterwards: `winvm stop`
would hand the 3090 to the host, and giving it back to the VM takes a reboot. `goat-rig @bosgame status` shows the VM.
Setup: `tools/rig/install.sh omarchy --windows` (once; omarchy reaches `bosgame.fabric` directly).
```sh
tools/rig/goat-rig @bosgame run rt --build my-branch --seconds 30 --shots at:12+1 -- \
  HALO_SHADOWS=ray_traced HALO_AMBIENT_OCCLUSION=ray_traced
```

**11. The ray tracing's standard clips** (omarchy; `tools/rt2_clips.py`, run from a Mac checkout): the same staged
moments played live in each build, side by side, with the menu setting only and the MCC import linked.
```sh
python3 tools/rt2_clips.py --list                                   # the moments
python3 tools/rt2_clips.py --build my-branch --out ~/Desktop/clips  # classic | my-branch with the setting on
python3 tools/rt2_clips.py --build my-branch --base master --moments c20_flashlight --out DIR   # master | my-branch
python3 tools/rt2_clips.py --build my-branch --repeat               # played twice, the raw frames compared
```
Each moment is a campaign start with cues and a scripted controller on the scenario's clock, the fixed seed and a
fixed frame time, so no recording goes stale. Staging notes: `debug_camera_set "<x y z yaw pitch roll fov> <seconds>"`
moves the script's camera over the seconds; the flashlight goes on with
`unit_set_desired_flashlight_state (unit (list_get (players) 0)) 1` (the script's `flashlight` button toggles it
every tick it is held); a skipped cutscene (b30's Pelican ride, to about 29 s) is played fast and undrawn, so cues
in it land late and no frame is drawn there; console paths are relative to the run's data folder; `debug_scenario_places "<file>"` lists each actor's `<encounter>/<squad>` for `ai_place`. With `debug.frame_time` the game waits for each pipeline and times its score popups and particles' randomness by the frames, so a classic run plays the same frames every time.

### Iterating on lt2 with several agents

Start with one interaction a player can repeat. For flashlight bounce, walk up to the wall in
`c20_flashlight`, turn along it and watch the surface outside the beam. Pick a patch visible from
the lit wall, a patch screened from it and a frame with the lamp off. Record which patch should
change, in which direction, and what result would make you discard the idea. A field report can
take the place of a standard clip when its demo is available (see **From an F8 to a fix** below).

| Who | Work in parallel | Hand back |
| --- | --- | --- |
| Coordinator | Pin the baseline commit, choose the moment, controls and a second scene before tuning. Give each candidate its own worktree. | The recording or staging recipe, frame numbers, regions and expected changes. |
| Scene agent | Reproduce the interaction on the baseline twice. Inspect the game log and the shots. | Proof the intended light and lt2 were active during gameplay, the bake state, before clips and the variation between repeats. |
| Renderer agent | Trace the term from game data to the final pixel. Change one cause. | A reversible candidate, the light term it changes, and a way to isolate that term. |
| Evaluation agent | Run the controls on the baseline, then evaluate the candidate using the same inputs. | Raw linear-light measurements at fixed exposure, normal-exposure clips, the result on the second scene, and frame cost. |

For a rig with the game data, this starts the flashlight baseline and the later gameplay comparison.
Use commit IDs for both builds. `--repeat` compares raw game frames before video encoding.

```sh
python3 tools/rt2_clips.py --host 5900x --build "$baseline" --moments c20_flashlight --repeat --out build/lt2-iterations/flashlight/repeat
python3 tools/rt2_clips.py --host 5900x --base "$baseline" --build "$candidate" --moments c20_flashlight,c10_swampflash --out build/lt2-iterations/flashlight/compare
```

Use a held recording to inspect a surface and a moving clip to catch flicker, leaks and lingering
light. Use the game's log to confirm the selected GPU and lighting path. A nonzero light-list entry
proves the source exists; check the beam or its isolated direct contribution at the chosen frame.
For a kernel change, verify the baseline replay against the game before comparing kernels.
When a change affects what the guest sends, record the game again. The reference traces the lights
and materials it receives; a wrong source color can be common to both images.

Two experiments already have starting points:

- On the machine holding a recorded flashlight scene, use the replay built with this diagnostic:
  `python3 tools/lt2_reference.py flashlight-bounce "$recording" --replay "$replay" --frame "$frame" --out "$out"`.
  It accumulates only the tagged flashlight's first diffuse bounce, before the receiver's albedo.
  A frame with the flashlight off should give zero. Look for a nonzero patch outside the direct beam
  in the light-on frame. Increase the number of samples with `--plays` to check a faint signal.
- In `a50_floodlight`, inspect the wall at the center of the fixed camera. The five samples at
  41, 43, 45, 47 and 49 seconds show the intended clear, blocked, clear, offset and clear states.
  Verify the cyborg's position, that the camera can still see the wall in each sample, and that the
  clears agree. This staged fixture tests the mechanism in the a50 playtest report (#1796).

Picture jobs can share the rig. Measure performance with exclusive GPU access (a `goat-rig run`
without `--shared`). Interleave baseline and candidate runs on each GPU, record internal and
output resolution, and report whole-frame p50/p90 alongside the changed pass. Time cold map
preparation separately if the candidate changes the bake.

Keep each round's commands, commits, settings, GPU/driver, bake state, frame numbers, region
measurements, logs and clip paths together under `build/lt2-iterations/`. End the round with
**keep**, **revise**, **discard**, or **unverified**, and the observation that decided it. If a
difference falls inside the baseline's own variation, take more evidence or leave it unverified.
A failed prediction supplies the next hypothesis. Re-test combined changes together before
promoting them. The maintainer's choice between two technically sound looks belongs with the clips.

**12. The lighting workbench** (`tools/rt2_bench.py`, ray-traced lighting): a `tools/rt2_clips.py` moment
recorded once (`HALO_RENDER_RECORD`, the menu setting, the MCC import, 1/60 s frames), then the light pass's GLSL
and `HALO_LT_*` settings tried on it by the replay, no game, with lossless pictures and numbers:
```sh
python3 tools/rt2_bench.py record --moment a50_shields --build local/my-branch --at 46   # refused if one exists (see below)
python3 tools/rt2_bench.py verify --moment a50_shields --build local/my-branch           # must PASS: the game's frames, bit for bit
python3 tools/rt2_bench.py run --moment a50_shields --build local/my-branch --watch \
  --region 600,300,80,80 --settings my.env                                              # edit lt/*.frag or my.env, save: numbers
python3 tools/rt2_bench.py run ... --hold 60          # the moment's frame held: noise (temporal std over the last 20)
python3 tools/rt2_bench.py run ... --checkpoint 120   # the new code's reach before the measured frames (default 60)
python3 tools/rt2_bench.py run ... --exact            # each try a fresh replay, every frame whole (~35 s)
```
One replay serves every try, across separate `run` commands: the first `run` of a recording and replay build on a
rig starts a kept replay there (`tools/rt2_bench_keep.py`, detached; ended by 5 idle minutes, a run waiting for the GPU, the owner playing, a
rebuild, to keep at most 3, or by hand: `python3 tools/rt2_bench_keep.py release --host 5900x [--build REF]
[--name REC]`; it starts only with room on the GPU, about 1 GB a million pixels and 1.2 GB besides), which plays the moment once exactly and keeps the light pass's whole state a
checkpoint (`--checkpoint` frames) before the measured frames; each try (this run's or a later one's) reloads the
changed kernels (compiled on the Mac, sent to the rig) and settings, puts that state back and plays the rest whole,
the last picture to `build/rt2_bench/v<N>.png`. Each run says `warm: from the kept checkpoint` or `cold (why)`
(a50 on omarchy: cold 56 s, warm 6-10 s, the 90 frames drawn; a kept replay holds the GPU lock shared and one of its 3 picture slots for as long as its replay lives, idle too, since its memory stays on the GPU; idle, it gives them up at once to a measuring run or a picture run waiting for a slot). Unchanged code gives the full replay's frames bit for bit (`verify` checks it);
`verify --change VAR=value` shows how far a try strays by the frames since the checkpoint. How the light list is built
(`port/linux/game/lt_lights_build.c`: the kinds, the k's, the spot conversion, the suns' and the sky's constants,
the object lamps' choice) is tried with `--unit` on a recording made by a build with the list's inputs
(`LT_INPUTS`): the working tree's file compiled on the rig in about a second and loaded by the replay, the list
built again from the recorded inputs (`verify --unit`: every list the recorded one with unchanged code; a50, an
edit to numbers 2.6 s). What feeds the inputs (`lt_lights.c`'s gather, `lt_emitters.c`, `world_rt.c`'s lamps,
`dynamic_lights.c`) needs a new recording; the backend's C (`xgpu_vulkan_lt*.c`) a replay rebuilt
(`goat-rig build <ref> linux_replay`). The
replay's own requests are `rt_set`, `rt_reload`, `rt_frames` and `rt_view` (docs/replay_protocol.md).

Triage first: before changing anything, ask the bench which kind of problem it is. (The workbench's triage, view and
terms were the old light pass's and went with it (`docs/lt2.md`); its reference job is lt2's now
(`HALO_LT2_REFERENCE`), as `tools/lt2_reference.py`'s. The recipe below is the old pass's, kept for the record.)
```sh
python3 tools/rt2_bench.py record --moment a50_shields --build local/my-branch --at 46 --setting-off  # refused if one exists
python3 tools/rt2_bench.py triage --moment a50_shields --build local/my-branch --classic auto \
  --region 560,400,200,80          # per region: ESTIMATOR (realtime vs reference: bias, motion, noise), the terms,
                                   # the DENOISER's history cut, DATA/LOOK (reference vs classic), FIRST LOOK AT
python3 tools/rt2_bench.py view cut_share,history,cut,grad_change --region ...   # the denoiser's decisions (9 s)
python3 tools/rt2_bench.py reference --region ...  # the converged picture, error/bias pictures and numbers
python3 tools/rt2_bench.py terms --region ...      # sun, sky, lights, flashlight, solved lamps, object lamps, bounce
```
An ESTIMATOR answer (realtime off the reference by more than its noise) is the shortcuts': `view` says what the
denoiser cut, `run --set HALO_LT_REUSE=0` / `HALO_LT_INDIRECT=nocache` which shortcut moves it. A DATA/LOOK answer
(the reference itself off the classic look) is the lights' data: `terms` says whose light it is (a lamp too dim, a
light missing). The reference is the same kernels on the same held frame with the shortcuts off (no ReSTIR reuse,
the bounce traced, no denoiser: its input sample accumulated, 2000 plays after 200, converged when the mean's error
from 8 batches is under 1%); what stays is the data and the models (the sky, the materials, the lamps' power, one
bounce from the hits' direct light, the bounce at half resolution, the first-person and forward receivers' paths).
Everything stays on the rig; the 5900X (after the owner check) accumulates fastest. view, reference, terms and triage ask the recording's kept replay too (the one `run` keeps, started cold where there is none): each job from its checkpoint (`CHECKPOINT_FRAMES` or up to 240 more before the frame, played whole), one job after another, the job's settings given by `rt_reload`; no replay of a job's own but on bosgame or a classic recording (no light pass to keep), said loudly. Each summary names the denoiser. On a recording made with DLSS Ray Reconstruction, reference, terms and triage measure the light before any denoiser (our denoiser's views, which RR has none of): they draw it with ours by design and say so ("denoiser: ours (by design: ...)"), in a kept replay of their own; run, verify and view judge the denoised picture and require RR (`rt2_bench_hosts.JOB_MEASURES`).
Each result (every accumulation, the denoiser's numbers, the presented pictures' numbers) is kept beside the
recording (`<recording>/cache/<key>`) under a key of everything it depends on: the recording's bytes, the replay's
binary (the backend's C and the built-in kernels' SPIR-V; only the commit label and the linker's build id left
out), the files a setting points to (`HALO_LT_SHADER_DIR`'s kernels, `HALO_LT_UNIT`), the GPU and its driver, the
settings and the request. So a triage again with nothing changed draws nothing, and a changed kernel, setting,
rebuild or recording draws only what it changes; `--no-cache` draws everything. The whole rig's cache stays under
20 GB (`RT2_BENCH_CACHE_GB`), the least recently used dropped first, and nothing is kept with under 60 GB free.
`--kernels` gives view, reference, terms and triage the working tree's kernels, as `run` has them.

**Shared recordings, one per moment and game side** (`tools/rt2_bench_hosts.py`): a recording holds what the game
sent the renderer, so it stays valid for every build whose render side is the same. Recordings live in
`~/goat-rig/rt2-bench/shared/<moment>[-classic][-at<s>]@<key>` on each rig, `<key>` a hash of the build's whole
game side less the areas known not to touch the render stream (`NOT_RENDER_SIDE`: the replay side, port/linux/vulkan,
xgpu_spirv.c, port/tools/replay, lt_lights_build.c; bots and AI, menus and their assets, audio, networking, saves,
tools, docs), plus the moment's staging. A change there keeps every recording valid; anything else re-keys, an
unlisted new file included (port_config.c too: it mixes render defaults in).
`record` REFUSES when a valid recording of the moment exists on any rig and says which (`--force-new REASON` records
a new generation anyway, the reason logged on the rig and a row added to `~/dev/rt2-recordings.md`); `--name NAME`
becomes a link to the shared one. `run`, `view`, `reference`, `terms`, `triage` and `verify` find it by `--moment`
(`--at S` picks one to another second) and copy it from another Linux rig when that beats waiting; when this game
side has none yet they record it first (the moment's own staging, to its end).

**Recordings never go stale** (`tools/rt2_bench_remake.py`): when the replay build refuses a recording as another
stream version (a change like #1451's), these commands remake it from its source on that rig and go on: a play-test's
from its demo and span (`demo_to_recording.py`'s meta.json: the demo, the tick, the seek and stop, the player's
config.toml) into `<stem>-r<key>` (and `-classic`; the build's game-side key, never the stream version: `--remake` makes one for a new game side though the replay reads the old), the old one kept for replays of its version; a moment's as
this game side's shared recording. A demo the game itself refuses (another build's or platform's) cannot be
remade: that moment needs a fresh F8. Anything that starts `halo_replay` on a rig recording by hand (the Inspector)
asks first: `python3 tools/rt2_bench_remake.py --host 5900x --build master --recording <its path>` prints the path
to use.
Each record collects its rig's old shared recordings to a budget (least recently used first, none used within the
hour; 60 GB free kept on the 5900X and omarchy).

**`--host auto`**, the default but for `record` (omarchy): every rig probed at once (its `halo_replay`s, its GPU's
load, a measuring run's lock, its owner's game: the 5900X only when its owner is not playing, checked again before
every replay; the VM with no game in it) and the try sent to the least busy below its cap (`CAPS`), a rig with the
recording first. `--host 5900x|omarchy|bosgame` still picks one.

**Copies** (`tools/rt2_bench_copy.py`): `rt2_bench.py copy --name <recording> --from 5900x --to bosgame|omarchy
[--pair]` copies a recording's folder (moment.hrpl, meta.json, manifest.json, config.toml, the game log, the demo;
not the rig's pipeline cache) to another rig, bosgame's into the VM through omarchy, never through the Mac; with
`--pair` its classic one too. Every file's size and SHA-256 and the header are checked on arrival, and the key it
was made by is kept in the copy's `copy.json` and checked; anything different is refused and removed, and a
different recording already under that name is never overwritten. Any command whose host lacks its recording
(`--host bosgame`, or the host `--host auto` chose) copies it first the same way and says so. A copy is then
checked like any recording: against the build's game side for the platform it was recorded on (a Linux
recording in the VM against the build's Linux key), and the replay still refuses a stream version it does not
read. Each copy gets a row in `~/dev/rt2-recordings.md`'s copies.

`--host bosgame` runs the same commands on the Windows VM's RTX 3090: the Windows build and `windows_replay`
cross-compiled on omarchy, the recording made by `goat-rig @bosgame run` (its own data folder in the VM, the maps and
the MCC import linked; the import copied from omarchy's once), the replay (`halo_replay.exe`) run in the VM, its
recordings in the VM's `~/goat-rig/rt2-bench`. The VM is reached through omarchy and bosgame's host
(`RT2_BOSGAME_ROUTE` changes the hops), where the replay holds bosgame's and winvm's locks shared; its scripts run
in Git Bash there. Nothing starts while a game runs in the VM. `reference`, `terms` and `triage` work out their
numbers with the VM's Python 3.12 and numpy, their pictures brought back as a tar stream through the hops.

## agent-link: messages to the player

`tools/rig/agent-link` (run from a Mac checkout) lets an agent ask the person playing a question and read the
answer, and see each F8 report the moment it is saved. It is a developer's tool: the game takes part only with
`debug.agent_link = true` in its config.toml (or `HALO_AGENT_LINK=1`), never in player menus, and only through two
files in its data root's `agent/` folder (`port/linux/src/agent_link.c`). No socket, no port.
```sh
tools/rig/agent-link @5900x say "Is the flicker back?" --choices yes,no --wait 300   # prints the id, then the answer
tools/rig/agent-link @5900x watch                    # each answer and F8 report as a JSON line (for Monitor)
tools/rig/agent-link @omarchy where --run my-label   # which game it would use
```
The message shows as chat lines of "Claude" in any game (in the menus on the console's lines too), staying up
until it is answered. The player answers with **F5, F6, F7** (the first, second, third choice), or **T** and a typed
reply (Enter sends, Esc drops it); in a network game T is the match's chat, so the reply is a chat line starting
`@claude` (it goes to the outbox, not the players). A line goes to `agent/outbox.jsonl` for each answer,
`{"id":"q1","reply":"yes","via":"key","choice":0,"time":...}` (`"via":"chat"` typed; `"id":null` for an `@claude`
line with no message waiting), for each F8 report, `{"event":"f8","report":<zip>,"demo":<the demo being
recorded>,"map":...,"ticks":...,"note":...}`, and `{"event":"start",...}` as the game starts. The script finds the
game through `/tmp/openh1-agent-link-<user>/<pid>`, which each game with the link on writes (Linux and macOS): the
owner's install (`~/Applications/OpenH1*`) first, else the only one; `--run <label>` picks a goat-rig run's,
`--data <folder>` a folder by hand. It says which it used. A message sent before the game started is not shown.
In a goat-rig run, pass `HALO_AGENT_LINK=1` after `--`.

### Live tuning of the ray-traced lighting

The same link tunes the lighting while the game is played, through the same inbox (the game sends each command to
its renderer in the render stream, which applies it at the frame's end, so the next frame is drawn with it whole:
`port/linux/vulkan/xgpu_vulkan_dev.c`). A step costs about a frame: nothing it does waits for a compiler:
```sh
tools/rig/agent-link @5900x set HALO_LT2_VIEW=vis -HALO_LT2_SCALE     # set or unset HALO_LT_* / HALO_LT2_* settings
tools/rig/agent-link @5900x ab --a "HALO_LT2_VOLUME_G=0" --b "HALO_LT2_VOLUME_G=0.3" --labels flat,forward
tools/rig/agent-link @5900x spv                       # the kernels compiled here, copied to the Beta's folder there
tools/rig/agent-link @5900x reload                    # the running game's kernels made again from that folder
tools/rig/agent-link @5900x reload --built-in         # the build's own kernels again
```
- **set** writes `{"cmd":"set","env":"..."}`: each `NAME=value` set and each `-NAME` unset in the game's process
  (only `HALO_LT_*` and `HALO_LT2_*` names), then the settings' generation raised, so the old pass, lt2's frame and
  its lanes read them again from the next frame (`HALO_LT2_VIEW`'s views among them). Nothing else is let go of or
  made again (the game's light lists stay, no pipeline is built). It prints the outbox's `{"event":"cmd",...}` line
  once the game took it, or fails after `--wait` seconds (10).
- **ab** writes a message with a set of settings for each choice (`"sets"`): F5, F6 and F7 each apply one set and
  the message stays, so the player flips between them live (each flip a line in the outbox, `"applied":true`); a
  typed reply (T) ends it. `--labels` names the choices (A, B, C by default), `--text` the message.
- **spv** compiles every light-pass kernel here (`tools/vulkan_lt_shaders.py --spv`, the plain forms) and copies
  them into `--folder` on the host (default `~/Applications/OpenH1-Beta/lt-spv`).
- **reload** writes `{"cmd":"reload","dir":<folder>}`: the kernels read again from `<folder>/<source>.spv` (each
  file missing: the build's own). Only the kernels whose words changed are made again: lt2's and the compose's
  pipelines are compiled apart while the ones before keep drawing, and taken at a frame's start once all are made
  (a line in the log says so, with how long they took); the old pass's only where it is the one drawn (not under
  lt2). The game's log says in one line which kernels came from files and which failed to load (their built-in
  kernels kept); a kernel whose pipeline will not build keeps the one before.

The edit loop: change a kernel in `port/linux/vulkan/lt`, `spv`, `reload`, look. Needs a restart: settings read once as a map loads (lt2's bake folder, its materials table's file), the auto
exposure's kernels (not reloaded), and on RADV a reload reads the plain kernels in the RADV forms' place (the same
file names). With `debug.agent_link` off nothing of this runs: the game sends no command.

### From an F8 to a fix: f8-moment

The lanes' default for a kernel-only fix (GLSL in `port/linux/vulkan/lt`): no game built or run per try.
```sh
tools/rig/f8-moment make 5900x:Applications/OpenH1-Beta/reports/<stamp>.zip   # the moment, classic | lt2
tools/rig/f8-moment try build/moments/f8-<stamp> [--kernels <tree>] [--label sun-fix]
```
- **make** fetches the report, finds the session's demo beside it (the newest in the Beta's `demos/` holding the
  report's tick; one still being recorded is copied as it is, cut at its last whole block), copies the player's lt2
  bake beside it on the rig (`~/goat-rig/moments/lt2-bake`, only what is missing), and records the moment twice, both
  at once, with `tools/demo_to_recording.py`: from about 2 s before the report's tick to 1 s after, with marks, at
  the player's display settings (its settings.txt), classic (ray-traced lighting off) and lt2 (`HALO_LT2=1` and the
  player's bake), on the 5900x where its owner is not playing (the report, demo and bake are there), else omarchy
  (whose replays draw with its Radeon, not the 3090 beside it). The build is the report's own: its report.md's
  commit, else its install's `share/openh1/BUILD_COMMIT` (tools/linux_package.py writes it), else rt2/lt2 with a
  warning: the bake's key hashes its kernels' code, so only the player's build reads the player's bake (another
  bakes anew in the seconds recorded). Then the report's frame drawn from each recording by the replay:
  `build/moments/<name>/classic.png`, `lt2.png`, `classic_lt2.png`, with the report and `moment.json` (the rig's
  recordings, the frames, the build's commit). The recordings stay on the rig. 1920x1080 by default; `--size full`
  records at the report's own, for an issue of single pixels. `--demo`, `--tick`, `--build`, `--host` override;
  `--bake-from none` draws without the player's bake.
- **try** compiles a tree's kernels here (`tools/vulkan_lt_shaders.py --spv`, the RADV forms on a RADV rig), sends
  only those whose words differ from the build's own (so the bake's key, which hashes its kernels' code, stays the
  recording's and its file is read, not baked again), and draws the lt2 recording's frame with them
  (`HALO_LT_SHADER_DIR`): `tries/<n>-<label>.png` and `tries/<n>-<label>-compare.png` (classic | lt2 before | after).
  `--set VAR=value` adds a setting to the replay. Each step's seconds are printed.

A load-time pass is made again when its own kernels are reloaded (a live `reload`, the replay's `rt_reload`): the
movers' probes (`lt2_probes_fill.comp`), the bake (its six `lt2_bake*.comp`; begun again with its key over the new
code), the reflections' scales (`lt2_reflect_measure`, `_scales`, `_cube_mean`, `_cube_records`), the sky map
(`sky.frag`), the effects' atlas (`lt2_effects_atlas.comp`). Each keeps the stamp its kernels had
(`xgpu_vulkan_lt2_kernels_stamp`); a reload of other kernels leaves it.

## What it does for you

- **build** `<branch|sha|pr/N|local branch>` fetches `~/goat-rig/repo.git` (a bare clone of GitHub's
  OpenH1/goath1) and checks the commit out in `~/goat-rig/builds/<branch>`. It configures with the shared ccache
  (`--compiler-launcher ~/goat-rig/bin/rig-ccache`, 30 GB) and builds `halo` and `openh1.assets` under nice, with
  all cores but 2 and at most 2 builds per machine (a waiter takes whichever slot frees first). A build whose log
  has not grown for 10 minutes (a hung link: lld-link's PDB type merge once looped for 32 minutes on one object's
  cyclic CodeView types) is killed with its process group and says "timed out"; its slot is let go. A build never changes a tree
  under a run that plays from it (lane A's reference died, exit 5, when its tree was rebuilt mid-run): a run holds
  its trees for its whole length, and a build that would change one (another commit checked out, or ninja with work
  to do) waits for that tree's runs to end, while no new run of it starts; a build with nothing to do waits for
  none. A replay launched by rt2_bench, demo_to_recording, lt2_reference or f8-moment (rt2_scorecard's
  remote_script) holds its tree the same way (a kept replay, which outlives its commands, does not). A tree's game
  and its replay are built together, whichever was asked for, once both have been: neither is left at another
  commit than the tree's (a replay of a stale build refuses to start, exit 5). A new worktree copies `build/*/third_party` from another, so
  configure downloads nothing again. Never edit inside `builds/`: each build resets the worktree to its commit.
  For a branch that must stay off GitHub, push it to the mirror:
  `git push <user@omarchy>:goat-rig/repo.git HEAD:refs/heads/local/<name>`, then `goat-rig build local/<name>`.
  `--clean` runs `ninja -t clean` first, `--release` adds configure.py's `--release`, and extra targets go after the
  ref.
- **run** starts 1 to 4 instances (`--players N`, or `--pair`), each in `~/goat-rig/runs/<label>/<instance>` with
  its own home, data, saves and config. Each is hidden and muted, with no clipboard, updates, Discord, UPnP,
  masters, public brokers or STUN. The instances share a private network (`unshare -rn`: only its loopback). Each
  has its own address, 127.0.0.200, .201 and so on (never 127.0.0.1, which the game takes as this computer only),
  and all share port 25150. The broadcast is 127.255.255.255 plus the peers. Map share and seed caps are lifted
  (20480 KB/s), and the random seed is fixed. A run that draws holds the machine's GPU lock
  (`~/goat-rig/locks/gpu.lock`; older scripts link their lock to it). A run for pictures, not timings, takes `--shared`: up to 3 such runs draw at once, holding the lock shared, while a measuring run (without it) still has the GPU alone. It never starts while the machine owner's
  own game (`~/Applications/OpenH1/bin/openh1`) runs, and stops if that game starts. Afterwards it keeps `halo.log`, `debug.txt`, the pictures (as PNG),
  `video.mp4` and `summary.txt` (exit codes, failed asserts, peak RSS) and deletes the rest unless you pass
  `--keep`. The summary (printed too) also gives the known failure signs from each game's log: `FAIL menus: not
  added` (the port's menus refused), the count of `pipeline missed map preparation` and of `a pipeline the map's
  preparation did not make`, each map's preparation (`shipped record`, `own record` or `walked`), and stalls over
  100 ms that are not loads.
- **Settings after `--`:** `VAR=value`; `-VAR` unsets; `@data/<file>=<text>` writes a file into the data folder
  (`@data/init.txt=…`); `@link/<path>=<target>` and `@copy/<path>=<source>` link or copy into it.
- **exec** `<branch> -- <command>` runs a tree's own tool in its worktree, niced, inside a private network.
- **fetch**, **clean** `[--older-than DAYS] [--builds]`, **status** (locks, disk, cache).
- **The GPU pin.** `~/goat-rig/gpu` (written by install.sh) names the GPU every game and replay on the rig draws
  with, as `HALO_GPU` (a part of its name): goat-rig run puts it in each game's settings, and every replay launched
  over ssh (rt2_scorecard's remote_script: rt2_bench, its kept replays, lt2_reference, demo_to_recording; f8-moment)
  exports it; a job's own `HALO_GPU` still wins. omarchy's is `8060S`, its integrated Radeon: stay OFF its RTX 3090
  eGPU, which runs other work (a model server, ~23 GB) and is bosgame's passthrough card. The replay log's `vulkan:
  GPU ... chosen` line says which one drew.

Install or update the kit from a checkout: `tools/rig/install.sh omarchy` (or `5900x`). It needs no root. It
pins ccache 4.14.2's static release, checked against its SHA-256.
