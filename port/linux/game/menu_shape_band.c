/*
MENU_SHAPE_BAND.C

A shape's quadrilateral cut to a band and faded in from its ends
(menu_shape_band.h): a table of scroll="pixel"'s plates and controls, a row
scrolled part past its rows window's edge (menu_shapes.c's
menu_shape_rounded_box_band).
*/

#include "menu_shape_band.h"

/* a colour along from one to another (0 to 1), each of its bytes */
static unsigned long menu_shape_band_between(unsigned long from, unsigned long to, float along)
{
	unsigned long result = 0;
	int shift;

	for (shift = 0; shift < 32; shift += 8)
	{
		float a = (float)((from >> shift) & 0xFFUL), b = (float)((to >> shift) & 0xFFUL);

		result |= (unsigned long)(a + (b - a) * along + 0.5f) << shift;
	}
	return result;
}

/* a colour's alpha by along (0 to 1) */
static unsigned long menu_shape_band_faded(unsigned long color, float along)
{
	unsigned long alpha;

	if (along < 0.0f)
		along = 0.0f;
	if (along > 1.0f)
		along = 1.0f;
	alpha = (unsigned long)((float)((color >> 24) & 0xFFUL) * along + 0.5f);
	return (color & 0x00FFFFFFUL) | (alpha > 0xFFUL ? 0xFFUL : alpha) << 24;
}

/* a convex polygon's corners kept on one side of the line y = edge (below
it, y at least edge, for keep_below; else above), the corners where its
sides cross the line added, their colours between; how many there are now */
static short menu_shape_band_side(float const *x, float const *y, unsigned long const *color, short count,
	float edge, int keep_below, float *out_x, float *out_y, unsigned long *out_color)
{
	short index, made = 0;

	for (index = 0; index < count; index++)
	{
		short next = (short)((index + 1) % count);
		int in = keep_below ? y[index] >= edge : y[index] <= edge;
		int next_in = keep_below ? y[next] >= edge : y[next] <= edge;

		if (in && made < MENU_SHAPE_BAND_CORNERS)
		{
			out_x[made] = x[index];
			out_y[made] = y[index];
			out_color[made++] = color[index];
		}
		if (in != next_in && made < MENU_SHAPE_BAND_CORNERS)
		{
			float along = (edge - y[index]) / (y[next] - y[index]);

			out_x[made] = x[index] + (x[next] - x[index]) * along;
			out_y[made] = edge;
			out_color[made++] = menu_shape_band_between(color[index], color[next], along);
		}
	}
	return made;
}

/* a polygon cut by a line, in place (menu_shape_band_side) */
static short menu_shape_band_cut(float *x, float *y, unsigned long *color, short count, float edge, int keep_below)
{
	float cx[MENU_SHAPE_BAND_CORNERS], cy[MENU_SHAPE_BAND_CORNERS];
	unsigned long ccolor[MENU_SHAPE_BAND_CORNERS];
	short index, made;

	if (count < 3)
		return 0;
	made = menu_shape_band_side(x, y, color, count, edge, keep_below, cx, cy, ccolor);
	for (index = 0; index < made; index++)
	{
		x[index] = cx[index];
		y[index] = cy[index];
		color[index] = ccolor[index];
	}
	return made;
}

short menu_shape_band_split(struct menu_shape_band const *band, float const *x, float const *y,
	unsigned long const *color, short count, float px[3][MENU_SHAPE_BAND_CORNERS],
	float py[3][MENU_SHAPE_BAND_CORNERS], unsigned long pc[3][MENU_SHAPE_BAND_CORNERS], short made[3])
{
	float low = band->low, high = band->high;
	float fade_low = band->fade_low > 0.0f ? band->fade_low : 0.0f;
	float fade_high = band->fade_high > 0.0f ? band->fade_high : 0.0f;
	short piece, index, pieces = 0;

	if (high <= low || count < 3 || count > 4)
		return 0;
	/* (fades longer than the band shared out along it) */
	if (fade_low + fade_high > high - low)
	{
		float part = (high - low) / (fade_low + fade_high);

		fade_low *= part;
		fade_high *= part;
	}
	for (piece = 0; piece < 3; piece++)
	{
		float from = piece == 0 ? low : piece == 1 ? low + fade_low : high - fade_high;
		float to = piece == 0 ? low + fade_low : piece == 1 ? high - fade_high : high;
		short n = count;

		if (to <= from)
			continue;
		for (index = 0; index < count; index++)
		{
			px[pieces][index] = x[index];
			py[pieces][index] = y[index];
			pc[pieces][index] = color[index];
		}
		n = menu_shape_band_cut(px[pieces], py[pieces], pc[pieces], n, from, 1);
		n = menu_shape_band_cut(px[pieces], py[pieces], pc[pieces], n, to, 0);
		if (n < 3)
			continue;
		for (index = 0; index < n && piece != 1; index++)
			pc[pieces][index] = menu_shape_band_faded(pc[pieces][index], piece == 0 ?
				(py[pieces][index] - low) / fade_low : (high - py[pieces][index]) / fade_high);
		made[pieces++] = n;
	}
	return pieces;
}
