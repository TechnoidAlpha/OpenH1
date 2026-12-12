# Path tracing lab

Use the same render stream to compare two Vulkan replay executables. A demo
is useful for recording a particular view. Two live runs can diverge, so record
once and keep the recording for every build in a comparison.

## Run the suite

Use a Vulkan GPU with Ray Reconstruction available. Build each revision with
`--release --dlss` and `ninja linux_replay`. Keep the matching SDL and DLSS
libraries next to each executable. The Python driver needs NumPy and Pillow.

```sh
python tools/pt_lab.py --streams build/pt-lab/streams \
    --before /path/to/base/halo_replay --after build/linux_x86_64/halo_replay \
    --out build/pt-run
xdg-open build/pt-run/index.html
```

The default [suite](../tools/pt_lab.json) expects `b30.hrpl`, `bloodgulch.hrpl`
and `c40.hrpl`. Use `--scene b30` to run one entry. Each new capture needs a
fresh output directory. To regenerate the report with the existing PNGs and logs,
run `python tools/pt_lab.py --out build/pt-run --report-only` with the same
suite and scene selection. The report opens directly from disk. Keep the
`preview` and `raw` directories alongside it. Keep all captures and retail
recordings outside source control.

## Choose the inputs

To record a new scene, set `HALO_RENDER_RECORD` to an absolute .hrpl path,
`HALO_RENDER_MARKS=1`, and use [the path tracer](lt2.md#experimental-source-lit-path).
The example suite uses 3840×2160 output, 1920×1080 render input, full lighting
resolution, HDR, automatic samples, one bounce, DLSS RR, no dynamic resolution
and no frame generation. Render dimensions are part of the recording. To
measure a 1440p input, record a new stream at `HALO_RENDER_SCALE=0.6666667`
and update the expected input dimensions.

Copy the JSON to use different recordings and pass `--suite path/to/file.json`.
The key is the recording basename. Set `timing` to the first frame, frame count
and repeat count. Choose `pose` for the held camera, `warm` for the discarded
held draws, `held` for the number of measured repeats, and `start` and `motion`
for a separate sequence of consecutive frames after 45 warmup frames. Check
the actual pictures when choosing frame numbers. Loading times can change the
number of frames before gameplay. Region bounds are output pixels in left,
top, right, bottom order, excluding the right and bottom edges.

## Read the results

- The timing pass uses unpaced replay without screenshot readbacks. The driver
  checks frame order, GPU times and the renderer logs. Repeat the comparison
  with reversed build order before attributing small gains to a particular pass.
- The flash detector compares one pixel against the brighter of two neighbors
  in time. Selecting a peak opens a native 384×216 crop at that shot. Scrub in
  either direction to distinguish transient noise from edges moving across the pixel.
  Held frames are more useful for comparing noise on a stationary surface.
- The raw reference uses the candidate's separate reference path with eight
  preceding frames and `plays` groups of 16 samples. Choose a multiple of
  eight for independent batch estimates. The supplied cases use 256 samples
  per pixel. Remove `plays` to skip the reference. Check the per-lobe tile
  uncertainty before judging small differences. A shared error in the lighting
  or geometry can affect both the playable renderer and the reference.
- `results.json` includes per-frame GPU milliseconds, input hashes, stability
  at multiple thresholds and lags, reference errors and the coordinates of peak
  excursions. Display luma errors include reconstruction and tone mapping.
  [pt_compare.py](../tools/pt_compare.py) can also measure consecutive reference
  poses to separate real motion from changes in lighting error.
