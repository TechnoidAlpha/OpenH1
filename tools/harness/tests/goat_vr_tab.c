/*
GOAT_VR_TAB.C (test)

GOAT Settings' VR tab (goat_settings.inc's goat_tab_shown, #1731 C1): shown
only while the game plays in the headset (halo_menus_platform's "vr" 1; 0
out of it, -1 a build without VR's platform), every other tab always. The
generated under_test.inc supplies the tabs' ids and goat_tab_shown;
halo_menus_platform here is a stand-in.
*/

#include "harness.h"

#include <string.h>

static int vr_answer;

static int halo_menus_platform(char const *name, unsigned long length)
{
	return length == 2 && !strncmp(name, "vr", 2) ? vr_answer : -1;
}

#include "under_test.inc"

static void others_shown(void)
{
	short tab;

	for (tab = 0; tab < GOAT_TAB_COUNT; tab++)
	{
		if (tab != GOAT_TAB_VR)
			CHECK(goat_tab_shown(tab), "the %s tab is hidden", goat_tab_ids[tab]);
	}
}

static void headset(void)
{
	CHECK(!strcmp(goat_tab_ids[GOAT_TAB_VR], "vr"), "the VR tab's id is %s", goat_tab_ids[GOAT_TAB_VR]);
	vr_answer = 1;
	CHECK(goat_tab_shown(GOAT_TAB_VR), "the VR tab is hidden in the headset");
	others_shown();
}

static void flat(void)
{
	CHECK(!strcmp(goat_tab_ids[GOAT_TAB_VR], "vr"), "the VR tab's id is %s", goat_tab_ids[GOAT_TAB_VR]);
	vr_answer = 0;
	CHECK(!goat_tab_shown(GOAT_TAB_VR), "the VR tab is shown out of the headset");
	others_shown();
	vr_answer = -1;
	CHECK(!goat_tab_shown(GOAT_TAB_VR), "the VR tab is shown in a build without VR");
	others_shown();
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "headset"))
		headset();
	else if (!strcmp(name, "flat"))
		flat();
	else
		return 2;
	return 0;
}
