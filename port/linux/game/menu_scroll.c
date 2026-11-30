/*
MENU_SCROLL.C

A table's scroll, focus and value input (<table scroll="pixel">,
port/linux/game/menu_screen_tall.inc, and the row sources that use it): the
rows scrolled by the menu unit, eased to where the wheel or the focus put
them; the focus stepped no further than the first and last rows that take
it (never round); the highlight the pointer's row while the pointer moved
last, the wheel moving the view alone; a held direction's repeats; a
slider's bar dragged and double-clicked; a typed number read. No engine
types: tools/harness/tests/test_menu_scroll.py tests it as it is.

Only what this machine draws: nothing is sent.
*/

#include "menu_scroll.h"

#include <math.h>
#include <string.h>

static float menu_scroll_clamp(float value, float least, float most)
{
	if (value < least)
		return least;
	if (value > most)
		return most;
	return value;
}

static int menu_scroll_can_take(struct menu_scroll const *s, short row)
{
	return !s->takes || s->takes(s->takes_data, row);
}

static void menu_scroll_focus_hover(struct menu_scroll *s)
{
	if (s->pointer_active && s->hover != MENU_SCROLL_NONE && menu_scroll_can_take(s, s->hover))
	{
		/* (a row it came onto, from either side: entered once, until it
		leaves) */
		if (s->hover != s->hover_was)
			s->entered = s->hover;
		s->chosen = s->hover;
	}
	s->hover_was = s->pointer_active ? s->hover : MENU_SCROLL_NONE;
}

void menu_scroll_init(struct menu_scroll *s, short count, float step, float view)
{
	memset(s, 0, sizeof(*s));
	s->count = count < 0 ? 0 : count;
	s->step = step > 0.0f ? step : 1.0f;
	s->view = view > 0.0f ? view : 0.0f;
	s->content = s->count * s->step;
	s->chosen = MENU_SCROLL_NONE;
	s->hover = MENU_SCROLL_NONE;
	s->entered = MENU_SCROLL_NONE;
	s->hover_was = MENU_SCROLL_NONE;
}

float menu_scroll_most(struct menu_scroll const *s)
{
	float most = s->content - s->view;
	return most > 0.0f ? most : 0.0f;
}

void menu_scroll_to(struct menu_scroll *s, float target)
{
	s->target = menu_scroll_clamp(target, 0.0f, menu_scroll_most(s));
}

void menu_scroll_resize(struct menu_scroll *s, short count, float view)
{
	s->count = count < 0 ? 0 : count;
	s->view = view > 0.0f ? view : 0.0f;
	s->content = s->count * s->step;
	s->offset = menu_scroll_clamp(s->offset, 0.0f, menu_scroll_most(s));
	menu_scroll_to(s, s->target);
	if (s->chosen >= s->count)
		s->chosen = MENU_SCROLL_NONE;
}

void menu_scroll_wheel(struct menu_scroll *s, float notches, float rows_per_notch)
{
	menu_scroll_to(s, s->target + notches * rows_per_notch * s->step);
}

void menu_scroll_tick(struct menu_scroll *s, long elapsed_ms, int reduced_motion)
{
	float amount;
	if (reduced_motion)
	{
		s->offset = s->target;
		return;
	}
	if (elapsed_ms <= 0)
		return;
	amount = 1.0f - (float)exp(-(double)elapsed_ms / (double)MENU_SCROLL_EASE_MS);
	s->offset += (s->target - s->offset) * amount;
	if ((float)fabs((double)(s->target - s->offset)) < 0.01f)
		s->offset = s->target;
}

void menu_scroll_reveal(struct menu_scroll *s, short row)
{
	float top, bottom;
	if (row < 0 || row >= s->count)
		return;
	top = row * s->step;
	bottom = top + s->step;
	if (top < s->target)
		menu_scroll_to(s, top);
	else if (bottom > s->target + s->view)
		menu_scroll_to(s, bottom - s->view);
}

short menu_scroll_step(struct menu_scroll *s, short delta, menu_scroll_takes takes, void *data)
{
	short row, direction, remaining;
	s->takes = takes;
	s->takes_data = data;
	if (!s->count || !delta)
		return s->chosen;
	direction = delta < 0 ? -1 : 1;
	row = s->chosen;
	if (row == MENU_SCROLL_NONE)
		row = direction > 0 ? 0 : (short)(s->count - 1);
	else
		row = (short)(row + direction);
	remaining = delta < 0 ? (short)-delta : delta;
	while (remaining > 0)
	{
		while (row >= 0 && row < s->count && !menu_scroll_can_take(s, row))
			row = (short)(row + direction);
		if (row < 0 || row >= s->count)
		{
			row = direction > 0 ? (short)(s->count - 1) : 0;
			while (row >= 0 && row < s->count && !menu_scroll_can_take(s, row))
				row = (short)(row - direction);
			break;
		}
		remaining--;
		if (remaining)
			row = (short)(row + direction);
	}
	if (row >= 0 && row < s->count && menu_scroll_can_take(s, row))
	{
		s->chosen = row;
		menu_scroll_reveal(s, row);
	}
	return s->chosen;
}

short menu_scroll_row_at(struct menu_scroll const *s, float y)
{
	short row;
	if (y < 0.0f || y >= s->view || s->step <= 0.0f)
		return MENU_SCROLL_NONE;
	row = (short)floor((double)((y + s->offset) / s->step));
	return row >= 0 && row < s->count ? row : MENU_SCROLL_NONE;
}

short menu_scroll_first(struct menu_scroll const *s)
{
	return s->step > 0.0f ? (short)floor((double)(s->offset / s->step)) : 0;
}

float menu_scroll_shift(struct menu_scroll const *s)
{
	return s->offset - menu_scroll_first(s) * s->step;
}

void menu_scroll_pointer(struct menu_scroll *s, float x, float y, int moved_by_device)
{
	float dx, dy;
	s->pointer_x = x;
	s->pointer_y = y;
	if (moved_by_device)
		return;
	if (!s->pointer_active)
	{
		dx = x - s->device_x;
		dy = y - s->device_y;
		if (dx * dx + dy * dy < MENU_SCROLL_POINTER_SLOP * MENU_SCROLL_POINTER_SLOP)
			return;
		s->pointer_active = 1;
	}
	s->hover = menu_scroll_row_at(s, y);
	menu_scroll_focus_hover(s);
}

void menu_scroll_device(struct menu_scroll *s)
{
	s->pointer_active = 0;
	s->device_x = s->pointer_x;
	s->device_y = s->pointer_y;
}

void menu_scroll_after_scroll(struct menu_scroll *s, menu_scroll_takes takes, void *data)
{
	s->takes = takes;
	s->takes_data = data;
	if (s->pointer_active)
	{
		s->hover = menu_scroll_row_at(s, s->pointer_y);
		menu_scroll_focus_hover(s);
	}
	else
		s->hover_was = MENU_SCROLL_NONE;
}

void menu_scroll_thumb(struct menu_scroll const *s, float track, float *top, float *height)
{
	float most, h;
	if (track < 0.0f)
		track = 0.0f;
	most = menu_scroll_most(s);
	h = s->content > 0.0f ? track * s->view / s->content : track;
	if (h < MENU_SCROLL_THUMB_LEAST)
		h = MENU_SCROLL_THUMB_LEAST;
	if (h > track)
		h = track;
	*height = h;
	*top = most > 0.0f && track > h ? s->offset / most * (track - h) : 0.0f;
}

void menu_scroll_thumb_drag(struct menu_scroll *s, float track, float grab_top, float pointer_delta)
{
	float top, height, range;
	menu_scroll_thumb(s, track, &top, &height);
	range = track - height;
	if (range <= 0.0f)
	{
		s->offset = 0.0f;
		s->target = 0.0f;
		return;
	}
	top = menu_scroll_clamp(grab_top + pointer_delta, 0.0f, range);
	s->offset = top / range * menu_scroll_most(s);
	s->target = s->offset;
}

int menu_repeat_fire(struct menu_repeat *r, int down, long now_ms)
{
	if (!down)
	{
		r->held = 0;
		return 0;
	}
	if (!r->held)
	{
		r->held = 1;
		r->down_at = now_ms;
		r->last_at = now_ms;
		return 1;
	}
	if (now_ms - r->down_at >= MENU_REPEAT_DELAY_MS && now_ms - r->last_at >= MENU_REPEAT_RATE_MS)
	{
		r->last_at = now_ms;
		return 1;
	}
	return 0;
}

int menu_slider_press(struct menu_slider_drag *d, float x, float y, float x0, float width, long now_ms)
{
	float dx, dy;
	dx = x - d->last_press_x;
	dy = y - d->last_press_y;
	if (d->width > 0.0f && now_ms - d->last_press_ms >= 0 && now_ms - d->last_press_ms <= MENU_SLIDER_DOUBLE_MS &&
		dx * dx + dy * dy <= MENU_SLIDER_DOUBLE_SLOP * MENU_SLIDER_DOUBLE_SLOP)
	{
		d->dragging = 0;
		d->last_press_ms = -MENU_SLIDER_DOUBLE_MS - 1;
		return MENU_SLIDER_DOUBLE;
	}
	d->dragging = 1;
	d->x0 = x0;
	d->width = width;
	d->last_press_ms = now_ms;
	d->last_press_x = x;
	d->last_press_y = y;
	return MENU_SLIDER_GRAB;
}

short menu_slider_thousandths(struct menu_slider_drag const *d, float x)
{
	float fraction;
	if (d->width <= 0.0f)
		return 0;
	fraction = menu_scroll_clamp((x - d->x0) / d->width, 0.0f, 1.0f);
	return (short)floor((double)fraction * 1000.0 + 0.5);
}

void menu_slider_release(struct menu_slider_drag *d)
{
	d->dragging = 0;
}

int menu_typed_number(char const *text, double least, double most, double *value)
{
	int sign, digits, after_dot;
	double number, place;
	char c;
	if (!text || !value)
		return 0;
	while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
		text++;
	sign = 1;
	if (*text == '+' || *text == '-')
	{
		if (*text == '-')
			sign = -1;
		text++;
	}
	number = 0.0;
	place = 0.1;
	digits = 0;
	after_dot = 0;
	while ((c = *text) != '\0')
	{
		if (c >= '0' && c <= '9')
		{
			digits = 1;
			if (after_dot)
			{
				number += (c - '0') * place;
				place *= 0.1;
			}
			else
				number = number * 10.0 + (c - '0');
			text++;
		}
		else if (c == '.' && !after_dot)
		{
			after_dot = 1;
			text++;
		}
		else
			break;
	}
	if (!digits)
		return 0;
	number *= sign;
	if (number < least)
		number = least;
	if (number > most)
		number = most;
	*value = number;
	return 1;
}
