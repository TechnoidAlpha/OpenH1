# Menu particle galaxy

`particles.zlib` is optional. It is a zlib stream whose uncompressed bytes
start with little-endian `GALX`, version 1, row count and flags (zero), then
that many rows of eight IEEE binary16 values:

`x y z sigma | red green blue dust_A_times_hd`

Rows are in the fitted galaxy's disc units. `tools/galaxy_particles.py`
reads and writes the file. The guest embeds it as it embeds the text MSDF
atlas; when it is absent, the original `ui.map` bitmap remains in use.

Provenance: our own work. The rows are the parameters of a 3D particle model fitted
by optimization to the look of ui.map's galaxy strip (spiral disc, arms, bulge, bar,
haze, stars and knots, with a dust term), plus 1,500 star clusters traced from it as
positions, sizes and colors. No pixels of the original bitmap are stored. The look
is tuned for a soft shoulder tone map (knee 0.75): bar energy x0.7 and a warm tint on
the bulge and bar. Made with an offline fit (its scripts are not in this repository) and
`tools/galaxy_particles.py`, which reads and writes the file.

Then each row's color and size were fitted, at the menu's view, to the look of the
strip's core, gas and dust lanes (traced work, like the clusters; positions unchanged,
so it still turns in 3D). 169 small stars traced from the strip were added at the
nearest row's depth. Made with the same offline fit: 359,003 rows.
