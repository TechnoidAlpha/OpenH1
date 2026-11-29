/*
MENU_READOUT.C

A setting's readout without menu-engine types: formatting, typed values, bounded
steps, and digit-cell layout. tools/harness/tests/test_menu_readout.py tests
this unit directly.
*/

#include "menu_readout.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static int menu_readout_space(char c)
{
	return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static double menu_readout_round(double value)
{
	return value < 0.0 ? ceil(value - 0.5) : floor(value + 0.5);
}

static double menu_readout_power10(int count)
{
	double result;
	result = 1.0;
	while (count-- > 0)
		result *= 10.0;
	return result;
}

static int menu_readout_equal(double a, double b, int decimals)
{
	double tolerance;
	tolerance = 0.5 / menu_readout_power10(decimals < 0 ? 0 : decimals);
	return fabs(a - b) <= tolerance + 0.000000000001;
}

static void menu_readout_put(char *out, unsigned long size, unsigned long *at, char const *text)
{
	unsigned long left, count;
	unsigned char c;
	/* (*at is size once a part was cut short: nothing after it is written) */
	if (!out || !size || *at >= size)
		return;
	left = size - 1 - *at;
	while (*text)
	{
		c = (unsigned char)*text;
		count = c < 128 ? 1 : (c >= 240 ? 4 : (c >= 224 ? 3 : (c >= 192 ? 2 : 1)));
		if (count > left)
		{
			out[*at] = '\0';
			*at = size;
			return;
		}
		while (count--)
			out[(*at)++] = *text++;
		left = size - 1 - *at;
	}
	out[*at] = '\0';
}

static void menu_readout_start(char *out, unsigned long size, unsigned long *at)
{
	*at = 0;
	if (out && size)
		out[0] = '\0';
}

int menu_readout_decimals(double step, int whole)
{
	int decimals;
	double rounded;
	if (whole || step <= 0.0)
		return 0;
	for (decimals = 0; decimals < MENU_READOUT_MOST_DECIMALS; decimals++)
	{
		rounded = menu_readout_round(step * menu_readout_power10(decimals));
		if (fabs(step - rounded / menu_readout_power10(decimals)) <= 0.000000001)
			return decimals;
	}
	return MENU_READOUT_MOST_DECIMALS;
}

static struct menu_readout_word const *menu_readout_word(struct menu_readout_spec const *spec, double value)
{
	int index, decimals;
	if (!spec || !spec->words)
		return NULL;
	decimals = spec->decimals;
	if (decimals < 0)
		decimals = 0;
	if (decimals > MENU_READOUT_MOST_DECIMALS)
		decimals = MENU_READOUT_MOST_DECIMALS;
	for (index = 0; index < spec->word_count; index++)
		if (menu_readout_equal(value, spec->words[index].value, decimals))
			return spec->words + index;
	return NULL;
}

int menu_readout_format(struct menu_readout_spec const *spec, double value, char *shown, unsigned long shown_size,
	char *spoken, unsigned long spoken_size)
{
	char number[64];
	char const *unit;
	struct menu_readout_word const *word;
	unsigned long shown_at, spoken_at;
	int decimals;
	double multiplier;
	menu_readout_start(shown, shown_size, &shown_at);
	menu_readout_start(spoken, spoken_size, &spoken_at);
	if (!spec)
		return 0;
	decimals = spec->decimals;
	if (decimals < 0) decimals = 0;
	if (decimals > MENU_READOUT_MOST_DECIMALS) decimals = MENU_READOUT_MOST_DECIMALS;
	word = menu_readout_word(spec, value);
	if (word)
	{
		menu_readout_put(shown, shown_size, &shown_at, word->word ? word->word : "");
		menu_readout_put(spoken, spoken_size, &spoken_at, word->spoken ? word->spoken : (word->word ? word->word : ""));
		return shown && shown_size && shown[0] != '\0';
	}
	multiplier = menu_readout_power10(decimals);
	value = menu_readout_round(value * multiplier) / multiplier;
	if (value == 0.0)
		value = 0.0;
	sprintf(number, "%.*f", decimals, value);
	menu_readout_put(shown, shown_size, &shown_at, number);
	menu_readout_put(spoken, spoken_size, &spoken_at, number);
	unit = spec->unit;
	if (unit && *unit)
	{
		if (unit[0] == '%')
		{
			menu_readout_put(shown, shown_size, &shown_at, unit);
			menu_readout_put(spoken, spoken_size, &spoken_at, " percent");
		}
		else if ((unsigned char)unit[0] == 194 && (unsigned char)unit[1] == 176)
		{
			menu_readout_put(shown, shown_size, &shown_at, unit);
			menu_readout_put(spoken, spoken_size, &spoken_at, " degrees");
		}
		else
		{
			menu_readout_put(shown, shown_size, &shown_at, "\302\240");
			menu_readout_put(shown, shown_size, &shown_at, unit);
			menu_readout_put(spoken, spoken_size, &spoken_at, " ");
			menu_readout_put(spoken, spoken_size, &spoken_at, unit);
		}
	}
	return shown && shown_size && shown[0] != '\0';
}

struct menu_readout_parser { char const *at; int depth; };

static void menu_readout_skip(struct menu_readout_parser *parser)
{
	while (menu_readout_space(*parser->at)) parser->at++;
}

static int menu_readout_number(struct menu_readout_parser *parser, double *value)
{
	int sign, digits, dot;
	double number, place;
	menu_readout_skip(parser);
	sign = 1;
	if (*parser->at == '+' || *parser->at == '-') { if (*parser->at == '-') sign = -1; parser->at++; }
	digits = dot = 0; number = 0.0; place = 0.1;
	while ((*parser->at >= '0' && *parser->at <= '9') || (*parser->at == '.' && !dot))
	{
		if (*parser->at == '.') dot = 1;
		else { digits = 1; if (dot) { number += (*parser->at - '0') * place; place *= 0.1; } else number = number * 10.0 + (*parser->at - '0'); }
		parser->at++;
	}
	if (!digits) return 0;
	*value = number * sign;
	return 1;
}

static int menu_readout_expression(struct menu_readout_parser *parser, double *value);

static int menu_readout_factor(struct menu_readout_parser *parser, double *value)
{
	int sign;
	menu_readout_skip(parser);
	sign = 1;
	while (*parser->at == '+' || *parser->at == '-') { if (*parser->at == '-') sign = -sign; parser->at++; menu_readout_skip(parser); }
	if (*parser->at == '(')
	{
		if (parser->depth >= 32) return 0;
		parser->at++; parser->depth++;
		if (!menu_readout_expression(parser, value)) return 0;
		menu_readout_skip(parser);
		if (*parser->at != ')') return 0;
		parser->at++; parser->depth--;
	}
	else if (!menu_readout_number(parser, value)) return 0;
	*value *= sign;
	return *value == *value && *value != HUGE_VAL && *value != -HUGE_VAL;
}

static int menu_readout_term(struct menu_readout_parser *parser, double *value)
{
	char op;
	double other;
	if (!menu_readout_factor(parser, value)) return 0;
	for (;;)
	{
		menu_readout_skip(parser); op = *parser->at;
		if (op != '*' && op != '/') break;
		parser->at++;
		if (!menu_readout_factor(parser, &other) || (op == '/' && other == 0.0)) return 0;
		*value = op == '*' ? *value * other : *value / other;
		if (*value != *value || *value == HUGE_VAL || *value == -HUGE_VAL) return 0;
	}
	return 1;
}

static int menu_readout_expression(struct menu_readout_parser *parser, double *value)
{
	char op;
	double other;
	if (!menu_readout_term(parser, value)) return 0;
	for (;;)
	{
		menu_readout_skip(parser); op = *parser->at;
		if (op != '+' && op != '-') break;
		parser->at++;
		if (!menu_readout_term(parser, &other)) return 0;
		*value = op == '+' ? *value + other : *value - other;
		if (*value != *value || *value == HUGE_VAL || *value == -HUGE_VAL) return 0;
	}
	return 1;
}

static int menu_readout_same_word(char const *a, char const *b)
{
	char ca, cb;
	if (!a || !b) return 0;
	for (;;)
	{
		ca = *a++; cb = *b++;
		if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 'a' - 'A');
		if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 'a' - 'A');
		if (ca != cb) return 0;
		if (!ca) return 1;
	}
}

int menu_readout_typed(char const *text, struct menu_readout_spec const *spec, double soft_least, double soft_most,
	double hard_least, double hard_most, double *value)
{
	struct menu_readout_parser parser;
	char word[128];
	unsigned long length;
	int index, decimals;
	double parsed, multiplier;
	if (!text || !spec || !value) return MENU_READOUT_INVALID;
	while (menu_readout_space(*text)) text++;
	if (!*text) return MENU_READOUT_EMPTY;
	length = 0;
	while (text[length] && !menu_readout_space(text[length]) && length + 1 < sizeof(word)) { word[length] = text[length]; length++; }
	word[length] = '\0';
	if (text[length]) { while (menu_readout_space(text[length])) length++; if (text[length]) word[0] = '\0'; }
	for (index = 0; index < spec->word_count; index++) if (menu_readout_same_word(word, spec->words[index].word)) { *value = spec->words[index].value; return MENU_READOUT_OK; }
	parser.at = text; parser.depth = 0;
	if (!menu_readout_expression(&parser, &parsed)) return MENU_READOUT_INVALID;
	menu_readout_skip(&parser);
	if (*parser.at)
	{
		if (*parser.at == '%' && parser.at[1] == '\0') parser.at++;
		else if (spec->unit && *spec->unit && !strncmp(parser.at, spec->unit, strlen(spec->unit)) && parser.at[strlen(spec->unit)] == '\0') parser.at += strlen(spec->unit);
		else return MENU_READOUT_INVALID;
	}
	menu_readout_skip(&parser);
	if (*parser.at) return MENU_READOUT_INVALID;
	decimals = spec->decimals <= 0 ? 0 : MENU_READOUT_MOST_DECIMALS;
	multiplier = menu_readout_power10(decimals);
	parsed = menu_readout_round(parsed * multiplier) / multiplier;
	if (parsed < hard_least || parsed > hard_most)
	{
		*value = parsed < hard_least ? hard_least : hard_most;
		return MENU_READOUT_CORRECTED;
	}
	*value = parsed;
	return parsed < soft_least || parsed > soft_most ? MENU_READOUT_PAST_SOFT : MENU_READOUT_OK;
}

int menu_readout_message(int status, struct menu_readout_spec const *spec, double hard_least, double hard_most,
	char *out, unsigned long size)
{
	char least[128], most[128];
	unsigned long at;
	menu_readout_start(out, size, &at);
	if (status == MENU_READOUT_INVALID) menu_readout_put(out, size, &at, "Not a number.");
	else if (status == MENU_READOUT_PAST_SOFT) menu_readout_put(out, size, &at, "Past the usual range.");
	else if (status == MENU_READOUT_CORRECTED)
	{
		menu_readout_format(spec, hard_least, least, sizeof(least), NULL, 0);
		menu_readout_format(spec, hard_most, most, sizeof(most), NULL, 0);
		menu_readout_put(out, size, &at, "Goes from "); menu_readout_put(out, size, &at, least);
		menu_readout_put(out, size, &at, " to "); menu_readout_put(out, size, &at, most); menu_readout_put(out, size, &at, ".");
	}
	return out && size && out[0] != '\0';
}

double menu_readout_step(double value, double step, double least, double most, int direction, int scale, int whole)
{
	double scaled, index, target;
	if (least > most) { target = least; least = most; most = target; }
	if (!direction || step <= 0.0) return value < least ? least : (value > most ? most : value);
	scaled = scale < 0 ? step / 10.0 : (scale > 0 ? step * 10.0 : step);
	if (whole && scaled < 1.0) scaled = 1.0;
	if (scaled <= 0.0) return value;
	index = (value - least) / scaled;
	if (direction > 0) index = floor(index + 0.0000000001) + 1.0;
	else index = ceil(index - 0.0000000001) - 1.0;
	target = least + index * scaled;
	if (target < least) target = least;
	if (target > most) target = most;
	return whole ? menu_readout_round(target) : target;
}

int menu_readout_wheel_takes(int row_focused, int cursor_on_row) { return row_focused && cursor_on_row; }
int menu_readout_keypad(double hard_least) { return hard_least >= 0.0; }

static unsigned long menu_readout_codepoint(char const **text)
{
	unsigned char const *at;
	unsigned long code;
	int more;
	at = (unsigned char const *)*text; code = *at++;
	/* (a lead byte's count of continuation bytes; a stray one stands alone) */
	more = code >= 240 ? 3 : (code >= 224 ? 2 : (code >= 192 ? 1 : 0));
	if (more)
		code &= more == 3 ? 7 : (more == 2 ? 15 : 31);
	while (more-- > 0 && (*at & 192) == 128)
	{
		code = code << 6 | (unsigned long)(*at & 63);
		at++;
	}
	*text = (char const *)at;
	return code;
}

static float menu_readout_digit_width(menu_readout_advance advance, void *data)
{
	int digit; float widest, width;
	widest = 0.0f;
	for (digit = 0; digit < 10; digit++) { width = advance ? advance(data, (unsigned long)('0' + digit)) : 0.0f; if (width > widest) widest = width; }
	return widest;
}

float menu_readout_width(char const *text, menu_readout_advance advance, void *data)
{
	unsigned long code; float width, digit;
	if (!text || !advance) return 0.0f;
	digit = menu_readout_digit_width(advance, data); width = 0.0f;
	while (*text) { code = menu_readout_codepoint(&text); width += code >= '0' && code <= '9' ? digit : advance(data, code); }
	return width;
}

int menu_readout_place(char const *text, menu_readout_advance advance, void *data, float right, float *x, int most)
{
	unsigned long code; float at, digit, width; int count;
	if (!text || !advance || most <= 0) return 0;
	at = right - menu_readout_width(text, advance, data); digit = menu_readout_digit_width(advance, data); count = 0;
	while (*text && count < most) { code = menu_readout_codepoint(&text); width = advance(data, code); if (code >= '0' && code <= '9') { if (x) x[count] = at + (digit - width) * 0.5f; at += digit; } else { if (x) x[count] = at; at += width; } count++; }
	return count;
}

float menu_readout_widest(struct menu_readout_spec const *spec, double least, double most, menu_readout_advance advance, void *data)
{
	char text[128]; double all_eights, limit; float width, candidate; int digits, index;
	struct menu_readout_spec number_spec;
	if (!spec) return 0.0f;
	menu_readout_format(spec, least, text, sizeof(text), NULL, 0); width = menu_readout_width(text, advance, data);
	menu_readout_format(spec, most, text, sizeof(text), NULL, 0); candidate = menu_readout_width(text, advance, data); if (candidate > width) width = candidate;
	limit = fabs(least) > fabs(most) ? fabs(least) : fabs(most); digits = 1; while (limit >= 10.0) { limit /= 10.0; digits++; }
	all_eights = 0.0; while (digits-- > 0) all_eights = all_eights * 10.0 + 8.0;
	number_spec = *spec; number_spec.words = NULL; number_spec.word_count = 0;
	menu_readout_format(&number_spec, all_eights, text, sizeof(text), NULL, 0); candidate = menu_readout_width(text, advance, data); if (candidate > width) width = candidate;
	for (index = 0; spec->words && index < spec->word_count; index++) { menu_readout_format(spec, spec->words[index].value, text, sizeof(text), NULL, 0); candidate = menu_readout_width(text, advance, data); if (candidate > width) width = candidate; }
	return width;
}
