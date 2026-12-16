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
#include "bitmaps/bitmap_group.h"
#include "tag_files/tag_groups.h"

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

/* (menu_functions.c, menu_tags.c, menu_files.c & zlib) */
extern int pc_menu_visual_setup_open(void);
extern void menu_tags_back(struct widget_instance *widget, struct event_record *event, boolean *deleted);
extern void platform_log(char const *format, ...);
extern unsigned long ui_widget_port_milliseconds(void);
extern int halo_menus_file_at(long index, char const **path, unsigned char const **data, unsigned long *size);
extern void halo_menus_art_copy_pixels(void const *texture, unsigned char const *rgba, unsigned long width, unsigned long height);
extern int z_uncompress(unsigned char *destination, unsigned long *destination_size, const unsigned char *source,
	unsigned long source_size);

enum
{
	_visual_choice_path_tracing = 0,
	_visual_choice_enhanced,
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
		snprintf(value, size, "%s", rt_rec ? "pt" : "enhanced");
	}
	else if (!strcmp(name, "visual_setup.pt.badge"))
	{
		if (rt_rec)
			snprintf(value, size, "PURE EYE CANDY");
		else if (rt)
			snprintf(value, size, "EYE CANDY \xC2\xB7 HEAVY");
		else
			snprintf(value, size, "REQUIRES RT GPU");
	}
	else if (!strcmp(name, "visual_setup.pt.subtitle"))
	{
		if (rt_rec)
			snprintf(value, size,
				"Recommended for your GPU. Path-traced lighting, shadows & DLSS/FSR.");
		else if (rt)
			snprintf(value, size,
				"Heavy on this GPU. Path-traced lighting, shadows & reflections.");
		else
			snprintf(value, size,
				"Pure eye candy: path-traced lighting, shadows & reflections.");
	}
	else if (!strcmp(name, "visual_setup.pt.disabled"))
	{
		if (!rt)
			snprintf(value, size, "yes");
	}
	else if (!strcmp(name, "visual_setup.enhanced.badge"))
	{
		if (!rt_rec)
			snprintf(value, size, "RECOMMENDED");
		else
			snprintf(value, size, "TASTEFUL IMPROVEMENTS");
	}
	else if (!strcmp(name, "visual_setup.enhanced.subtitle"))
	{
		snprintf(value, size,
			"Modern high-res visuals, per-pixel lighting, and maximum frame rates.");
	}
	else if (!strcmp(name, "visual_setup.classic.badge"))
	{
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
	if (pick == _visual_choice_enhanced)
	{
		config_write("display.graphics", "enhanced");
		config_write("display.ray_traced_lighting", "false");
		config_write("display.setup_completed", "true");
		platform_log("visual_setup: selected Enhanced");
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
	else if (!strcmp(name, "visual_setup select_enhanced"))
		pick = _visual_choice_enhanced;
	else if (!strcmp(name, "visual_setup select_classic"))
		pick = _visual_choice_classic;
	else if (!strcmp(name, "visual_setup select"))
		pick = (row >= 0 && row < NUMBER_OF_VISUAL_SETUP_CHOICES) ? row :
			(visual_setup_rt_recommended() ? _visual_choice_path_tracing : _visual_choice_enhanced);
	else
		return FALSE;

	if (!visual_setup_apply_choice(pick))
		return FALSE;
	menu_tags_back(widget, event, &widget_deleted);
	*deleted = widget_deleted != 0;
	return TRUE;
}

/* ---------- synchronized 60 FPS preview video loops (VLP1) */

#define VLP_HEADER_SIZE 12UL
#define VLP_MAX_CATCHUP 8L

struct visual_loop_player
{
	unsigned char const *data;
	unsigned long size;
	unsigned long *offsets;
	unsigned long *lengths;
	unsigned short width;
	unsigned short height;
	unsigned short fps;
	unsigned short count;
	long current_frame;
	unsigned char *plane_y;
	unsigned char *plane_cb;
	unsigned char *plane_cr;
	unsigned char *scratch;
	unsigned long raw_size;
	boolean ready;
};

static struct
{
	boolean initialized;
	unsigned long start_ms;
	struct visual_loop_player clips[NUMBER_OF_VISUAL_SETUP_CHOICES];
} visual_video;

static char const *const visual_video_paths[NUMBER_OF_VISUAL_SETUP_CHOICES] =
{
	"visual_setup/loop_pt.vlp",
	"visual_setup/loop_enhanced.vlp",
	"visual_setup/loop_classic.vlp"
};

static char const *const visual_video_bitmaps[NUMBER_OF_VISUAL_SETUP_CHOICES] =
{
	"pc\\screens\\visual_setup_pt",
	"pc\\screens\\visual_setup_enhanced",
	"pc\\screens\\visual_setup_classic"
};

static unsigned short vlp_u16(unsigned char const *p)
{
	return (unsigned short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
}

static unsigned long vlp_u32(unsigned char const *p)
{
	return (unsigned long)p[0] | ((unsigned long)p[1] << 8) |
		((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static int vlp_clamp_u8(int v)
{
	if (v < 0)
		return 0;
	if (v > 255)
		return 255;
	return v;
}

static void vlp_free(struct visual_loop_player *clip)
{
	free(clip->offsets);
	free(clip->lengths);
	free(clip->plane_y);
	free(clip->plane_cb);
	free(clip->plane_cr);
	free(clip->scratch);
	memset(clip, 0, sizeof(*clip));
}

static int vlp_apply_frame(struct visual_loop_player *clip, long frame_index, int sign)
{
	unsigned long unpacked = clip->raw_size;
	unsigned long y_count = (unsigned long)clip->width * (unsigned long)clip->height;
	unsigned long uv_count = (unsigned long)(clip->width / 2) * (unsigned long)(clip->height / 2);
	unsigned char const *dy;
	unsigned char const *dcb;
	unsigned char const *dcr;
	unsigned long i;

	if (frame_index < 0 || frame_index >= (long)clip->count)
		return FALSE;
	if (z_uncompress(clip->scratch, &unpacked, clip->data + clip->offsets[frame_index],
		clip->lengths[frame_index]) != 0 || unpacked != clip->raw_size)
	{
		return FALSE;
	}
	dy = clip->scratch;
	dcb = dy + y_count;
	dcr = dcb + uv_count;
	if (frame_index == 0 && sign == 0)
	{
		memcpy(clip->plane_y, dy, y_count);
		memcpy(clip->plane_cb, dcb, uv_count);
		memcpy(clip->plane_cr, dcr, uv_count);
	}
	else if (sign > 0)
	{
		for (i = 0; i < y_count; i++)
			clip->plane_y[i] = (unsigned char)(clip->plane_y[i] + dy[i]);
		for (i = 0; i < uv_count; i++)
		{
			clip->plane_cb[i] = (unsigned char)(clip->plane_cb[i] + dcb[i]);
			clip->plane_cr[i] = (unsigned char)(clip->plane_cr[i] + dcr[i]);
		}
	}
	else
	{
		for (i = 0; i < y_count; i++)
			clip->plane_y[i] = (unsigned char)(clip->plane_y[i] - dy[i]);
		for (i = 0; i < uv_count; i++)
		{
			clip->plane_cb[i] = (unsigned char)(clip->plane_cb[i] - dcb[i]);
			clip->plane_cr[i] = (unsigned char)(clip->plane_cr[i] - dcr[i]);
		}
	}
	return TRUE;
}

static void vlp_upload(struct visual_loop_player const *clip, char const *bitmap_name)
{
	long tag_index = tag_loaded(BITMAP_GROUP_TAG, bitmap_name);
	struct bitmap_group *group;
	struct bitmap_data *bitmap;
	unsigned char *rgba;
	unsigned long w = clip->width;
	unsigned long h = clip->height;
	unsigned long half_w = w / 2;
	unsigned long row, col;

	if (tag_index == NONE || !(group = bitmap_group_get(tag_index)) || group->bitmaps.count < 1)
		return;
	bitmap = (struct bitmap_data *)group->bitmaps.address;
	if (!bitmap || !bitmap->hardware_format)
		return;
	rgba = (unsigned char *)malloc(w * h * 4UL);
	if (!rgba)
		return;
	for (row = 0; row < h; row++)
	{
		unsigned char const *y_row = clip->plane_y + row * w;
		unsigned char const *cb_row = clip->plane_cb + (row >> 1) * half_w;
		unsigned char const *cr_row = clip->plane_cr + (row >> 1) * half_w;
		unsigned char *dst = rgba + row * w * 4UL;

		for (col = 0; col < w; col++)
		{
			unsigned int yq = y_row[col] & 63U;
			unsigned int cbq = cb_row[col >> 1] & 31U;
			unsigned int crq = cr_row[col >> 1] & 31U;
			int y = (int)((yq << 2) | (yq >> 4));
			int c = (int)((cbq << 3) | (cbq >> 2)) - 128;
			int d = (int)((crq << 3) | (crq >> 2)) - 128;

			dst[0] = (unsigned char)vlp_clamp_u8(y + ((359 * d) >> 8));
			dst[1] = (unsigned char)vlp_clamp_u8(y - ((88 * c + 183 * d) >> 8));
			dst[2] = (unsigned char)vlp_clamp_u8(y + ((454 * c) >> 8));
			dst[3] = 255;
			dst += 4;
		}
	}
	halo_menus_art_copy_pixels(bitmap->hardware_format, rgba, w, h);
	free(rgba);
}

static int vlp_open(struct visual_loop_player *clip, char const *asset_path)
{
	long file_index;
	char const *path = NULL;
	unsigned char const *data = NULL;
	unsigned long size = 0;
	unsigned long pos;
	unsigned short i;
	unsigned long y_count, uv_count;

	for (file_index = 0; halo_menus_file_at(file_index, &path, &data, &size); file_index++)
	{
		if (path && !strcmp(path, asset_path))
			break;
		data = NULL;
	}
	if (!data || size < VLP_HEADER_SIZE || memcmp(data, "VLP1", 4) != 0)
		return FALSE;
	clip->data = data;
	clip->size = size;
	clip->width = vlp_u16(data + 4);
	clip->height = vlp_u16(data + 6);
	clip->fps = vlp_u16(data + 8);
	clip->count = vlp_u16(data + 10);
	if (clip->width < 8 || clip->height < 8 || (clip->width & 1) || (clip->height & 1) ||
		clip->fps == 0 || clip->count < 2)
	{
		vlp_free(clip);
		return FALSE;
	}
	y_count = (unsigned long)clip->width * (unsigned long)clip->height;
	uv_count = (unsigned long)(clip->width / 2) * (unsigned long)(clip->height / 2);
	clip->raw_size = y_count + 2UL * uv_count;
	clip->offsets = (unsigned long *)malloc((size_t)clip->count * sizeof(unsigned long));
	clip->lengths = (unsigned long *)malloc((size_t)clip->count * sizeof(unsigned long));
	clip->plane_y = (unsigned char *)malloc(y_count);
	clip->plane_cb = (unsigned char *)malloc(uv_count);
	clip->plane_cr = (unsigned char *)malloc(uv_count);
	clip->scratch = (unsigned char *)malloc(clip->raw_size);
	if (!clip->offsets || !clip->lengths || !clip->plane_y || !clip->plane_cb ||
		!clip->plane_cr || !clip->scratch)
	{
		vlp_free(clip);
		return FALSE;
	}
	pos = VLP_HEADER_SIZE;
	for (i = 0; i < clip->count; i++)
	{
		unsigned long len;

		if (pos + 4UL > size)
		{
			vlp_free(clip);
			return FALSE;
		}
		len = vlp_u32(data + pos);
		pos += 4UL;
		if (pos + len > size)
		{
			vlp_free(clip);
			return FALSE;
		}
		clip->offsets[i] = pos;
		clip->lengths[i] = len;
		pos += len;
	}
	if (!vlp_apply_frame(clip, 0, 0))
	{
		vlp_free(clip);
		return FALSE;
	}
	clip->current_frame = 0;
	clip->ready = TRUE;
	return TRUE;
}

void visual_setup_video_frame(void)
{
	unsigned long now = ui_widget_port_milliseconds();
	int choice;

	if (!visual_video.initialized)
	{
		visual_video.initialized = TRUE;
		visual_video.start_ms = now;
		for (choice = 0; choice < NUMBER_OF_VISUAL_SETUP_CHOICES; choice++)
		{
			if (vlp_open(&visual_video.clips[choice], visual_video_paths[choice]))
				vlp_upload(&visual_video.clips[choice], visual_video_bitmaps[choice]);
		}
		return;
	}
	for (choice = 0; choice < NUMBER_OF_VISUAL_SETUP_CHOICES; choice++)
	{
		struct visual_loop_player *clip = &visual_video.clips[choice];
		unsigned long elapsed = now - visual_video.start_ms;
		long period, step, target, moved = 0;

		if (!clip->ready || clip->count < 2)
			continue;
		period = (long)(2 * (clip->count - 1));
		step = (long)(((unsigned long long)elapsed * (unsigned long long)clip->fps / 1000ULL) %
			(unsigned long long)period);
		target = step < (long)clip->count ? step : period - step;
		if (target == clip->current_frame)
			continue;
		while (clip->current_frame < target && moved < VLP_MAX_CATCHUP)
		{
			if (!vlp_apply_frame(clip, clip->current_frame + 1, 1))
			{
				clip->ready = FALSE;
				break;
			}
			clip->current_frame++;
			moved++;
		}
		while (clip->current_frame > target && moved < VLP_MAX_CATCHUP)
		{
			if (!vlp_apply_frame(clip, clip->current_frame, -1))
			{
				clip->ready = FALSE;
				break;
			}
			clip->current_frame--;
			moved++;
		}
		if (clip->ready && moved > 0)
			vlp_upload(clip, visual_video_bitmaps[choice]);
	}
}

void visual_setup_video_close(void)
{
	int choice;

	for (choice = 0; choice < NUMBER_OF_VISUAL_SETUP_CHOICES; choice++)
		vlp_free(&visual_video.clips[choice]);
	visual_video.initialized = FALSE;
	visual_video.start_ms = 0;
}
