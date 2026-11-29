/* A setting's value as a table shows it: formatting, typed values, steps and digit-cell layout. */

#ifndef MENU_READOUT_H
#define MENU_READOUT_H

/* The greatest number of decimal places a setting readout keeps. */
#define MENU_READOUT_MOST_DECIMALS 3
/* A finer adjustment is one tenth of the normal step. */
#define MENU_READOUT_FINE -1
/* A normal adjustment is one configured step. */
#define MENU_READOUT_NORMAL 0
/* A coarse adjustment is ten configured steps. */
#define MENU_READOUT_COARSE 1
/* Typed text had no non-space characters. */
#define MENU_READOUT_EMPTY 0
/* Typed text was not a permitted value. */
#define MENU_READOUT_INVALID 1
/* Typed text was accepted within the usual range. */
#define MENU_READOUT_OK 2
/* Typed text was accepted outside the usual range. */
#define MENU_READOUT_PAST_SOFT 3
/* Typed text was brought back to the hard range. */
#define MENU_READOUT_CORRECTED 4

struct menu_readout_word { double value; char const *word; char const *spoken; };
struct menu_readout_spec { int decimals; char const *unit; struct menu_readout_word const *words; int word_count; };

typedef float (*menu_readout_advance)(void *data, unsigned long codepoint);

int menu_readout_decimals(double step, int whole);
int menu_readout_format(struct menu_readout_spec const *spec, double value, char *shown, unsigned long shown_size,
	char *spoken, unsigned long spoken_size);
int menu_readout_typed(char const *text, struct menu_readout_spec const *spec, double soft_least, double soft_most,
	double hard_least, double hard_most, double *value);
int menu_readout_message(int status, struct menu_readout_spec const *spec, double hard_least, double hard_most,
	char *out, unsigned long size);
double menu_readout_step(double value, double step, double least, double most, int direction, int scale, int whole);
int menu_readout_wheel_takes(int row_focused, int cursor_on_row);
int menu_readout_keypad(double hard_least);
float menu_readout_width(char const *text, menu_readout_advance advance, void *data);
int menu_readout_place(char const *text, menu_readout_advance advance, void *data, float right, float *x, int most);
float menu_readout_widest(struct menu_readout_spec const *spec, double least, double most,
	menu_readout_advance advance, void *data);

#endif
