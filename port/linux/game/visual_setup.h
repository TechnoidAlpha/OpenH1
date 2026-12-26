/*
VISUAL_SETUP.H

First-run "Choose Your Graphics" modal screen
(port/assets/menus/screens/visual_setup.xml), opened once over the main menu
when display.setup_completed is false.
*/

#ifndef __VISUAL_SETUP_H
#define __VISUAL_SETUP_H

struct widget_instance;
struct event_record;

/* each frame (main.c): opens the first-run modal once over the main menu
when appropriate */
void visual_setup_frame(int main_menu_loaded);

/* the screen's bindings ("visual_setup.*") and actions ("visual_setup select_pt",
"visual_setup select_classic", "visual_setup select", "visual_setup skip") */
int visual_setup_value(char const *name, char *value, unsigned long size);
int visual_setup_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted);

#endif
