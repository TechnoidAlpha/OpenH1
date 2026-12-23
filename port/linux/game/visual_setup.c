/*
VISUAL_SETUP.C

First-run "Choose Your Graphics" modal screen
(port/assets/menus/screens/visual_setup.xml): opened once over the main menu
on a fresh install (display.setup_completed is false, and neither
display.graphics nor display.ray_traced_lighting was already set). Offers
PATH TRACING, ENHANCED and CLASSIC (2001 XBOX) as three large side-by-side
preview cards, dynamically marking and focusing the recommended preset for the
detected GPU.
*/

#include "cseries.h"

#include "visual_setup.h"
#include "benchmark.h"
#include "demo.h"

#include "../src/port_config.h"
#include "../src/report.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (d3d8_device.c: Track O1 GPU & RT tier helpers + existing upscaler/display helpers) */
extern int halo_rt_supported(void);
extern int halo_pt_recommended(void);
extern const char *halo_gpu_name(void);
extern int halo_temporal_dlss_drawn(void);
extern int halo_temporal_upscale_drawn(void);
extern int halo_frames_unseen(void);
extern char const *xgpu_backend_device(void);

/* (menu_functions.c, menu_tags.c) */
extern int pc_menu_visual_setup_open(void);
extern void menu_tags_back(struct widget_instance *widget, struct event_record *event, boolean *deleted);
extern void platform_log(char const *format, ...);

enum
{
	_visual_choice_path_tracing = 0,
	_visual_choice_classic,
	NUMBER_OF_VISUAL_SETUP_CHOICES
};

static struct
{
	boolean asked;
} visual_setup = { FALSE };

static int visual_setup_rt_recommended(void)
{
	return halo_rt_supported() && halo_pt_recommended();
}

static char const *visual_setup_gpu_name(void)
{
	char const *name = halo_gpu_name();

	if (name && name[0])
		return name;
	name = xgpu_backend_device();
	return name ? name : "";
}

static int visual_setup_env_nonempty(char const *name)
{
	char const *value = getenv(name);

	return value != NULL && value[0] != 0;
}

static int visual_setup_suppressed(void)
{
	if (config_boolean("display.setup_completed"))
		return 1;
	if (config_server_mode_enabled())
		return 1;
#ifdef HALO_VR
	return 1;
#endif
	if (halo_frames_unseen())
		return 1;
	if (config_boolean("debug.null_renderer") || config_boolean("debug.hidden_window") ||
		config_boolean("debug.fixed_step") || config_boolean("debug.no_clipboard") ||
		config_real("debug.exit_after") > 0.0)
		return 1;
	if (benchmark_active() || demo_playing())
		return 1;
	if (config_command_line_flag("--benchmark") || config_command_line_flag("--stress-test") ||
		config_command_line_flag("--demo"))
		return 1;
	if (config_string("debug.benchmark")[0] || config_string("debug.stress_test")[0] ||
		config_string("demo.play")[0] || config_string("debug.test_input")[0] ||
		config_string("debug.network_test")[0] || config_string("debug.menu_open")[0] ||
		config_string("debug.screenshot_directory")[0] || config_string("debug.screenshot_stream")[0])
		return 1;
	if (visual_setup_env_nonempty("HALO_BENCHMARK") || visual_setup_env_nonempty("HALO_DEMO_PLAY") ||
		visual_setup_env_nonempty("HALO_SCREENSHOT_DIR") || visual_setup_env_nonempty("HALO_TEST_INPUT") ||
		visual_setup_env_nonempty("HALO_RAY_TRACED_LIGHTING") || visual_setup_env_nonempty("HALO_GRAPHICS"))
		return 1;
	if (config_is_set("display.ray_traced_lighting") || config_is_set("display.graphics") ||
		config_pinned_by_environment("display.ray_traced_lighting") ||
		config_pinned_by_environment("display.graphics"))
		return 1;
	return 0;
}

void visual_setup_frame(int main_menu_loaded)
{
	if (visual_setup.asked || !main_menu_loaded)
		return;
	if (visual_setup_suppressed())
	{
		visual_setup.asked = TRUE;
		return;
	}
	/* wait while a higher-priority modal (crash report / safe graphics) is pending */
	if (report_question_pending())
		return;
	if (pc_menu_visual_setup_open())
		visual_setup.asked = TRUE;
}

int visual_setup_value(char const *name, char *value, unsigned long size)
{
	int rt = halo_rt_supported() != 0;
	int rt_rec = visual_setup_rt_recommended();

	value[0] = 0;
	if (!strcmp(name, "visual_setup.gpu"))
	{
		char const *gpu = visual_setup_gpu_name();

		if (gpu[0])
			snprintf(value, size, "%s", gpu);
	}
	else if (!strcmp(name, "visual_setup.focus"))
	{
		snprintf(value, size, "%s", rt_rec ? "pt" : "classic");
	}
	else if (!strcmp(name, "visual_setup.pt.badge"))
	{
		if (rt_rec)
			snprintf(value, size, "BETA \xC2\xB7 RECOMMENDED");
		else if (rt)
			snprintf(value, size, "BETA \xC2\xB7 HEAVY");
		else
			snprintf(value, size, "BETA \xC2\xB7 REQUIRES RT GPU");
	}
	else if (!strcmp(name, "visual_setup.pt.subtitle"))
	{
		if (rt_rec)
			snprintf(value, size,
				"Currently in beta. Path-traced lighting, shadows & reflections with DLSS/FSR.");
		else if (rt)
			snprintf(value, size,
				"Currently in beta and heavy on this GPU. Path-traced lighting & reflections.");
		else
			snprintf(value, size,
				"Currently in beta: path-traced lighting, shadows & reflections.");
	}
	else if (!strcmp(name, "visual_setup.pt.disabled"))
	{
		if (!rt)
			snprintf(value, size, "yes");
	}
	else if (!strcmp(name, "visual_setup.classic.badge"))
	{
		if (!rt_rec)
			snprintf(value, size, "2001 XBOX \xC2\xB7 RECOMMENDED");
		else
			snprintf(value, size, "2001 XBOX \xC2\xB7 ANY PC");
	}
	else if (!strcmp(name, "visual_setup.classic.subtitle"))
	{
		snprintf(value, size, "Original 2001 Xbox look and lighting. Runs smoothly on anything.");
	}
	else if (!strcmp(name, "visual_setup.footer_note"))
	{
		char const *gpu = visual_setup_gpu_name();

		if (gpu[0])
			snprintf(value, size, "GPU: %s  \xC2\xB7  Change anytime in Settings > Graphics", gpu);
		else
			snprintf(value, size, "Change anytime in Settings > Graphics");
	}
	return value[0] != 0;
}

static int visual_setup_apply_choice(short pick)
{
	if (pick == _visual_choice_path_tracing)
	{
		if (!halo_rt_supported())
			return FALSE;
		config_write("display.graphics", "enhanced");
		config_write("display.ray_traced_lighting", "true");
		config_write("display.render_scale", "0");
		if (halo_temporal_dlss_drawn())
		{
			config_write("display.temporal_aa", "dlss");
		}
		else if (halo_temporal_upscale_drawn())
		{
			config_write("display.temporal_aa", "fsr");
		}
		config_write("display.setup_completed", "true");
		platform_log("visual_setup: selected Path Tracing");
		return TRUE;
	}
	if (pick == _visual_choice_classic)
	{
		config_write("display.graphics", "classic");
		config_write("display.ray_traced_lighting", "false");
		config_write("display.setup_completed", "true");
		platform_log("visual_setup: selected Classic (2001 Xbox)");
		return TRUE;
	}
	return FALSE;
}

int visual_setup_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	boolean widget_deleted = FALSE;
	short pick = NONE;

	*deleted = FALSE;
	if (!strcmp(name, "visual_setup skip"))
	{
		config_write("display.setup_completed", "true");
		platform_log("visual_setup: dismissed, keeping current settings");
		menu_tags_back(widget, event, &widget_deleted);
		*deleted = widget_deleted != 0;
		return TRUE;
	}
	if (!strcmp(name, "visual_setup select_pt"))
		pick = _visual_choice_path_tracing;
	else if (!strcmp(name, "visual_setup select_classic"))
		pick = _visual_choice_classic;
	else if (!strcmp(name, "visual_setup select"))
		pick = (row >= 0 && row < NUMBER_OF_VISUAL_SETUP_CHOICES) ? row :
			(visual_setup_rt_recommended() ? _visual_choice_path_tracing : _visual_choice_classic);
	else
		return FALSE;

	if (!visual_setup_apply_choice(pick))
		return FALSE;
	menu_tags_back(widget, event, &widget_deleted);
	*deleted = widget_deleted != 0;
	return TRUE;
}
