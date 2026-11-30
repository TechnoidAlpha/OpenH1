/*
MENU_SHAPE_BAND.H

A shape cut to a band across the screen and faded in from its ends (a table
of scroll="pixel"'s rows window, port/linux/game/menu_screen_tall.inc): the
convex pieces left of one of the shapes' quadrilaterals. No engine types:
tools/harness/tests/test_menu_shape_band.py tests it as it is.
*/

#ifndef MENU_SHAPE_BAND_H
#define MENU_SHAPE_BAND_H

/* a piece's corners at most: a quadrilateral cut by four lines */
#define MENU_SHAPE_BAND_CORNERS 8

/* the band, down the screen: from low to high (in the display's pixels),
the shape faded in from nothing over fade_low below low and fade_high above
high (0: cut there, not faded) */
struct menu_shape_band
{
	float low, high;
	float fade_low, fade_high;
};

/* a convex polygon's corners (count, at most 4), their colours 0xAARRGGBB,
cut to the band: up to three pieces (the low end's fade, the middle and the
high end's), each its corners, their colours, alpha by how far into the band
they are; how many pieces (a piece of fewer than 3 corners left out) */
short menu_shape_band_split(struct menu_shape_band const *band, float const *x, float const *y,
	unsigned long const *color, short count, float px[3][MENU_SHAPE_BAND_CORNERS],
	float py[3][MENU_SHAPE_BAND_CORNERS], unsigned long pc[3][MENU_SHAPE_BAND_CORNERS], short made[3]);

#endif
