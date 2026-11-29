#ifndef MENU_SCROLL_H
#define MENU_SCROLL_H

#define MENU_SCROLL_NONE ((short)-1)
#define MENU_SCROLL_EASE_MS 60
#define MENU_SCROLL_POINTER_SLOP 4.0f
#define MENU_SCROLL_THUMB_LEAST 16.0f
#define MENU_REPEAT_DELAY_MS 400
#define MENU_REPEAT_RATE_MS 70
#define MENU_SLIDER_GRAB 1
#define MENU_SLIDER_DOUBLE 2
#define MENU_SLIDER_DOUBLE_MS 500
#define MENU_SLIDER_DOUBLE_SLOP 4.0f

typedef int (*menu_scroll_takes)(void *data, short row);

struct menu_scroll
{
	float offset;
	float target;
	float content;
	float view;
	float step;
	short count;
	short chosen;
	short hover;
	/* the row the pointer last came onto and took (MENU_SCROLL_NONE:
	none since its reader cleared it; never a heading or a dimmed row), and
	the row it was over before (NONE: off the rows, or the device took over) */
	short entered, hover_was;
	int pointer_active;
	float pointer_x, pointer_y, device_x, device_y;
	/* (the pointer's motion has no callback of its own: the table's last one, kept) */
	menu_scroll_takes takes;
	void *takes_data;
};

struct menu_repeat { long down_at, last_at; int held; };
struct menu_slider_drag { int dragging; float x0, width; long last_press_ms; float last_press_x, last_press_y; };

void menu_scroll_init(struct menu_scroll *s, short count, float step, float view);
void menu_scroll_resize(struct menu_scroll *s, short count, float view);
float menu_scroll_most(struct menu_scroll const *s);
void menu_scroll_wheel(struct menu_scroll *s, float notches, float rows_per_notch);
void menu_scroll_to(struct menu_scroll *s, float target);
void menu_scroll_tick(struct menu_scroll *s, long elapsed_ms, int reduced_motion);
short menu_scroll_step(struct menu_scroll *s, short delta, menu_scroll_takes takes, void *data);
void menu_scroll_reveal(struct menu_scroll *s, short row);
short menu_scroll_row_at(struct menu_scroll const *s, float y);
short menu_scroll_first(struct menu_scroll const *s);
float menu_scroll_shift(struct menu_scroll const *s);
void menu_scroll_pointer(struct menu_scroll *s, float x, float y, int moved_by_device);
void menu_scroll_device(struct menu_scroll *s);
void menu_scroll_after_scroll(struct menu_scroll *s, menu_scroll_takes takes, void *data);
void menu_scroll_thumb(struct menu_scroll const *s, float track, float *top, float *height);
void menu_scroll_thumb_drag(struct menu_scroll *s, float track, float grab_top, float pointer_delta);
int menu_repeat_fire(struct menu_repeat *r, int down, long now_ms);
int menu_slider_press(struct menu_slider_drag *d, float x, float y, float x0, float width, long now_ms);
short menu_slider_thousandths(struct menu_slider_drag const *d, float x);
void menu_slider_release(struct menu_slider_drag *d);
int menu_typed_number(char const *text, double least, double most, double *value);

#endif
