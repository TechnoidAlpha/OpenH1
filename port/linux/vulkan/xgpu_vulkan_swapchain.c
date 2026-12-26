/*
XGPU_VULKAN_SWAPCHAIN.C

Window surface management, swapchain lifecycle and pre-rotation, HDR output
and metadata, frame presentation and non-FIFO submit coalescing, and the
GPU-rendered loading screen.
*/

#include "xgpu_vulkan_internal.h"

/* ---------- the window */

/* presents found SUBOPTIMAL between the surface's questions (about a second
of frames): a SUBOPTIMAL that making the swapchain again cannot mend is
not asked about every frame */
#define SUBOPTIMAL_CHECKS 60

/* presents after the window's size changes in which the surface is asked
again (about two seconds of frames), at every RESIZE_CHECK_EVERY of them,
until it has the window's new size: Android can tell the new size a little
after the event (split screen on a folding phone), and a swapchain made for
the old one is scaled into the window, squashed or stretched, with no
SUBOPTIMAL or OUT_OF_DATE to say so */
#define RESIZE_CHECKS 120
#define RESIZE_CHECK_EVERY 4

static void swapchain_forget(void)
{
	uint32_t index;

	if (!vk.swapchain)
		return;
	(void)xgpu_vulkan_framegen_presented();
	vkDeviceWaitIdle(vk.device);
	for (index = 0; index < vk.swapchain_image_count; index++)
	{
		if (vk.presentable[index])
			vkDestroySemaphore(vk.device, vk.presentable[index], NULL);
		vk.presentable[index] = VK_NULL_HANDLE;
		if (vk.swapchain_views[index][0])
			vkDestroyImageView(vk.device, vk.swapchain_views[index][0], NULL);
		memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
	}
	vk.swapchain_direct = 0;
	vk.swapchain_target_format = XGPU_VULKAN_FORMAT_NONE;
	reflex_swapchain_set(VK_NULL_HANDLE);
	xgpu_vulkan_pacing_swapchain(VK_NULL_HANDLE);
	vkDestroySwapchainKHR(vk.device, vk.swapchain, NULL);
	vk.swapchain = VK_NULL_HANDLE;
	vk.swapchain_image_count = 0;
}

/* the surface let go of, its swapchain first (lost, or the app in the
background); made again by surface_remake */
static void surface_forget(void)
{
	swapchain_forget();
	if (vk.surface && vkDestroySurfaceKHR)
		vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
	vk.surface = VK_NULL_HANDLE;
}

/* VK_ERROR_SURFACE_LOST_KHR from what: the surface let go of, and made
again at the next frame's present */
static void surface_lost(const char *what)
{
	host_logf(HOST_LOG_WARN, "vulkan: %s: the window's surface was lost: it is made again", what);
	surface_forget();
}

/* the window's surface made again (none, or the app back from the
background): 1 if there is one. Tried at each frame while the window has
none (Android gives the app its window back after it resumes). */
static int surface_remake(void)
{
	VkBool32 supported = VK_FALSE;

	if (vk.surface)
		return 1;
	if (!vk.surface_create || vk.window_suspended || !vkCreateSwapchainKHR)
		return 0;
	vk.surface = vk.surface_create(vk.instance, vk.surface_context);
	if (!vk.surface)
	{
		vk.surface_failing = 1;
		return 0;
	}
	vkGetPhysicalDeviceSurfaceSupportKHR(vk.physical, vk.queue_family, vk.surface, &supported);
	if (!supported)
	{
		if (!vk.surface_failing)
			host_logf(HOST_LOG_WARN, "vulkan: the device's queue cannot present to the window's new surface");
		vk.surface_failing = 1;
		vkDestroySurfaceKHR(vk.instance, vk.surface, NULL);
		vk.surface = VK_NULL_HANDLE;
		return 0;
	}
	if (vk.surface_failing)
		host_logf(HOST_LOG_INFO, "vulkan: the window's surface is made again");
	vk.surface_failing = 0;
	vk.swapchain_stale = 1;
	return 1;
}

static const char *present_mode_name(VkPresentModeKHR mode)
{
	return mode == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : mode == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" :
		mode == VK_PRESENT_MODE_FIFO_KHR ? "fifo" : mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "fifo_relaxed" :
		"other";
}

/* the present mode of a swap interval: FIFO (which every surface has)
waits for the display; without waiting, MAILBOX (no tearing) where the
surface has it, else IMMEDIATE, else FIFO. debug.vulkan_present_mode's,
where the surface has it, before all (to measure each: PresentMon); the
surface's modes, and what was asked of them, are logged once */
static VkPresentModeKHR present_mode_choose(const VkPresentModeKHR *modes, uint32_t count, int interval)
{
	static int logged;
	VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
	uint32_t index;

	if (!logged)
	{
		char names[160];
		size_t used = 0;

		names[0] = 0;
		for (index = 0; index < count && used < sizeof(names); index++)
			used += (size_t)snprintf(names + used, sizeof(names) - used, "%s%s", index ? ", " : "",
				present_mode_name(modes[index]));
		host_logf(HOST_LOG_INFO, "vulkan: the surface's present modes: %s", count ? names : "(none)");
	}
	if (vk.present_mode_asked)
	{
		VkPresentModeKHR asked = (VkPresentModeKHR)(vk.present_mode_asked - 1);

		for (index = 0; index < count; index++)
		{
			if (modes[index] == asked)
				break;
		}
		if (!logged)
		{
			host_logf(HOST_LOG_INFO, index < count ? "vulkan: debug.vulkan_present_mode %s" :
				"vulkan: debug.vulkan_present_mode %s: not the surface's, the game's choice instead",
				present_mode_name(asked));
		}
		logged = 1;
		if (index < count)
			return asked;
	}
	logged = 1;
	if (interval > 0)
		return mode;
	for (index = 0; index < count; index++)
	{
		if (modes[index] == VK_PRESENT_MODE_MAILBOX_KHR)
			return modes[index];
		if (modes[index] == VK_PRESENT_MODE_IMMEDIATE_KHR)
			mode = modes[index];
	}
	return mode;
}

/* the quarter turns clockwise of a surface's transform (0: none, or a
mirroring one, which the frames are not drawn for) */
static int transform_turns(VkSurfaceTransformFlagBitsKHR transform)
{
	return transform == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? 1 :
		transform == VK_SURFACE_TRANSFORM_ROTATE_180_BIT_KHR ? 2 :
		transform == VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR ? 3 : 0;
}

/* (a float's bits: display.hdr's display, below) */
static float float_of(uint32_t bits)
{
	float value;

	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* the window's SDR white as the system reports it, in 80-nit units (0:
none reported). Any reported value counts, 1.0 too: Windows' least SDR
brightness is 80 nits, exactly 1.0. */
static float sdr_white_reported(void)
{
	return float_of(__atomic_load_n(&vk.window_sdr_white, __ATOMIC_ACQUIRE));
}

/* the window's SDR white in nits: the system's, else BT.2408's reference
white (where the system says nothing) */
static float sdr_white_nits(void)
{
	float sdr_white = sdr_white_reported();

	return sdr_white > 0.0f ? sdr_white * 80.0f : XGPU_HDR_REFERENCE_WHITE_NITS;
}

/* the window's display shows HDR, and the swapchain can (the surface has
an HDR colour space) */
static int display_shows_hdr(void)
{
	return __atomic_load_n(&vk.window_hdr, __ATOMIC_ACQUIRE) && vk.surface_hdr;
}

/* the swapchain's output for the frames as they are: an HDR one where they
are HDR and the display shows it (scRGB on Windows, whose compositor is
scRGB's, else HDR10's PQ, the Linux compositors' own; HALO_VULKAN_HDR_OUTPUT
"scrgb" or "pq" chooses), else SDR */
static int hdr_output_choose(void)
{
	const char *chosen = getenv("HALO_VULKAN_HDR_OUTPUT");
	int first, second;

	if (!vk.hdr_active || !display_shows_hdr())
		return XGPU_HDR_OUTPUT_SDR;
#ifdef _WIN32
	first = xgpu_vulkan_framegen_active() ? XGPU_HDR_OUTPUT_PQ : XGPU_HDR_OUTPUT_SCRGB;
#else
	first = XGPU_HDR_OUTPUT_PQ;
#endif
	if (chosen && !strcmp(chosen, "scrgb"))
		first = XGPU_HDR_OUTPUT_SCRGB;
	else if (chosen && !strcmp(chosen, "pq"))
		first = XGPU_HDR_OUTPUT_PQ;
	second = first == XGPU_HDR_OUTPUT_PQ ? XGPU_HDR_OUTPUT_SCRGB : XGPU_HDR_OUTPUT_PQ;
	if (vk.surface_hdr & (1u << first))
		return first;
	return (vk.surface_hdr & (1u << second)) ? second : XGPU_HDR_OUTPUT_SDR;
}

/* what the host is told of the display, where it changed (the front end's
display.hdr "auto" follows it), and logged: the window system's word (SDL's:
HDR on, its headroom) and the surface's HDR outputs (the driver's), which
must both say HDR. The window system says nothing of HDR under X11 or
XWayland, nor on a Wayland compositor without its colour management; the
surface's outputs need the driver to have it as well. */
static void display_hdr_tell(void)
{
	int hdr = display_shows_hdr();
	int window = __atomic_load_n(&vk.window_hdr, __ATOMIC_ACQUIRE) != 0;
	float headroom = float_of(__atomic_load_n(&vk.window_headroom, __ATOMIC_ACQUIRE));
	int told;
	char outputs[32];

	if (!(headroom >= 1.0f))
		headroom = 1.0f;
	/* (the host is told where HDR or the headroom changed; the log is also
	written where only the reason for it did) */
	told = hdr != vk.display_hdr_told || headroom != vk.display_headroom_told ||
		sdr_white_nits() != vk.display_white_told;
	if (!told && window == vk.display_window_told && vk.surface_hdr == vk.display_surface_told)
		return;
	vk.display_hdr_told = hdr;
	vk.display_headroom_told = headroom;
	vk.display_white_told = sdr_white_nits();
	vk.display_window_told = window;
	vk.display_surface_told = vk.surface_hdr;
	snprintf(outputs, sizeof(outputs), "%s%s%s",
		(vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_SCRGB)) ? "scRGB" : "",
		(vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_SCRGB)) && (vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_PQ)) ? ", " : "",
		(vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_PQ)) ? "HDR10" : "");
	if (hdr)
		host_logf(HOST_LOG_INFO, "vulkan: the display shows HDR (headroom %.2f over an SDR white of %.0f nits%s, "
			"a peak of %.0f nits; swapchain outputs: %s)", (double)headroom, (double)sdr_white_nits(),
			sdr_white_reported() > 0.0f ? "" : " (none given: BT.2408's)", (double)(headroom * sdr_white_nits()), outputs);
	else if (window)
		host_logf(HOST_LOG_INFO, "vulkan: the display shows HDR (headroom %.2f), but the surface has no HDR "
			"output (the driver's colour management): SDR", (double)headroom);
	else if (vk.surface_hdr)
		host_logf(HOST_LOG_INFO, "vulkan: the surface has HDR outputs (%s), but the window system says the "
			"display is SDR (or has no HDR to say: X11 and XWayland have none, nor a Wayland compositor without "
			"its colour management; HALO_VULKAN_HDR_HEADROOM gives a headroom): SDR", outputs);
	else
		host_logf(HOST_LOG_INFO, "vulkan: the display does not show HDR (no HDR state from the window system, "
			"no HDR output on the surface)");
	if (told && vk.display_hdr)
		vk.display_hdr(hdr, headroom, sdr_white_nits(), sdr_white_reported() > 0.0f);
}

void xgpu_vulkan_window_hdr(int enabled, float sdr_white, float headroom)
{
	uint32_t white_bits, headroom_bits;

	/* (0 or less: none reported) */
	if (!(sdr_white > 0.0f))
		sdr_white = 0.0f;
	if (!(headroom >= 1.0f))
		headroom = 1.0f;
	memcpy(&white_bits, &sdr_white, sizeof(white_bits));
	memcpy(&headroom_bits, &headroom, sizeof(headroom_bits));
	__atomic_store_n(&vk.window_sdr_white, white_bits, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_headroom, headroom_bits, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_hdr, enabled ? 1u : 0u, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_hdr_changed, 1u, __ATOMIC_RELEASE);
}

void xgpu_vulkan_sharp_upscale(int sharp)
{
	__atomic_store_n(&vk.sharp_wanted, sharp != 0, __ATOMIC_RELEASE);
}

void xgpu_vulkan_hdr_sdr_curve(int curve)
{
	__atomic_store_n(&vk.hdr_sdr_curve, curve, __ATOMIC_RELEASE);
}

void xgpu_vulkan_hdr_peak_nits(int nits)
{
	__atomic_store_n(&vk.hdr_peak_nits, nits > 0 ? nits : 0, __ATOMIC_RELEASE);
	/* (the swapchain's metadata again: its peak moved) */
	__atomic_store_n(&vk.window_hdr_changed, 1u, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_luminance(float black_nits, float full_frame_nits)
{
	uint32_t black_bits, full_bits;

	if (!(black_nits > 0.0f))
		black_nits = 0.0f;
	if (!(full_frame_nits > 0.0f))
		full_frame_nits = 0.0f;
	memcpy(&black_bits, &black_nits, sizeof(black_bits));
	memcpy(&full_bits, &full_frame_nits, sizeof(full_bits));
	__atomic_store_n(&vk.window_black, black_bits, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_full_frame, full_bits, __ATOMIC_RELEASE);
}

void xgpu_vulkan_hdr_gamut(int expanded)
{
	__atomic_store_n(&vk.hdr_gamut, expanded != 0, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_gamut(float target)
{
	uint32_t bits;

	memcpy(&bits, &target, sizeof(bits));
	__atomic_store_n(&vk.window_gamut, bits, __ATOMIC_RELEASE);
}

int xgpu_vulkan_device_luid(unsigned char luid[8])
{
	VkPhysicalDeviceIDProperties id;
	VkPhysicalDeviceProperties2 properties;

	if (!vk.physical)
		return 0;
	memset(&id, 0, sizeof(id));
	memset(&properties, 0, sizeof(properties));
	id.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties.pNext = &id;
	vkGetPhysicalDeviceProperties2(vk.physical, &properties);
	if (!id.deviceLUIDValid)
		return 0;
	memcpy(luid, id.deviceLUID, 8);
	return 1;
}

void xgpu_vulkan_picture_top(int top)
{
	__atomic_store_n(&vk.picture_top, top < 0 ? 0 : top + 1, __ATOMIC_RELEASE);
}

void xgpu_vulkan_gamma(float gamma)
{
	uint32_t bits;

	memcpy(&bits, &gamma, sizeof(bits));
	__atomic_store_n(&vk.gamma_setting, bits, __ATOMIC_RELEASE);
}

void xgpu_vulkan_color_filter(uint32_t value)
{
	__atomic_store_n(&vk.color_filter_setting, value, __ATOMIC_RELEASE);
}

/* a rectangle in the window, its way up, as it lies in a swapchain turned
quarter_turns clockwise from it (the frame's turn: present_turned) */
static void rectangle_turned(int quarter_turns, uint32_t window_width, uint32_t window_height, uint32_t *x,
	uint32_t *y, uint32_t *width, uint32_t *height)
{
	uint32_t left = *x, top = *y, across = *width, down = *height;

	switch (quarter_turns & 3)
	{
	case 1:
		*x = window_height - (top + down);
		*y = left;
		*width = down;
		*height = across;
		break;
	case 2:
		*x = window_width - (left + across);
		*y = window_height - (top + down);
		break;
	case 3:
		*x = top;
		*y = window_width - (left + across);
		*width = down;
		*height = across;
		break;
	}
}

static void hdr_metadata_set(int made);

void xgpu_vulkan_hdr_state(int active, int mode, int paper_white_nits, int paper_white, int ui_nits)
{
	static int forced = -2;

	/* (the camera's exposure is 1, as Classic's: its light is anchored to
	the lightmaps' (docs/lt2.md), which are the final brightness, with no
	exposure. The auto exposure, xgpu_vulkan_exposure.c, only where
	HALO_RT_AUTO_EXPOSURE=1 asks for it, a test's or an A/B's; the mode's
	XGPU_HDR_MODE_AUTO_EXPOSURE, which the front end sent while
	display.rt_auto_exposure was a setting (a recording's), ignored) */
	if (forced == -2)
	{
		const char *given = getenv("HALO_RT_AUTO_EXPOSURE");

		forced = given && *given && atoi(given) != 0;
	}
	vk.hdr_auto_exposure = forced;
	mode &= ~XGPU_HDR_MODE_AUTO_EXPOSURE;
	vk.hdr_active = active != 0;
	vk.hdr_mode = mode == XGPU_HDR_MODE_PUNCHY || mode == XGPU_HDR_MODE_CAMERA ? mode : XGPU_HDR_MODE_FAITHFUL;
	vk.hdr_paper_white_nits = paper_white_nits > 0 ? paper_white_nits : 0;
	vk.hdr_paper_white = paper_white > 0 ? paper_white : 100;
	vk.hdr_ui_nits = ui_nits > 0 ? ui_nits : 0;
	/* (the swapchain made again where its output changes; else its
	metadata set again where paper white moved it) */
	if (vk.swapchain && hdr_output_choose() != vk.hdr_output)
		vk.swapchain_stale = 1;
	else
		hdr_metadata_set(0);
}

/* paper white in nits, as the front end's state says */
static float paper_white_nits(void)
{
	return xgpu_hdr_paper_white_nits(vk.hdr_paper_white_nits, vk.hdr_paper_white, sdr_white_nits());
}

/* the nits the swapchain's encoding gives the system's SDR white. Windows'
compositor shows both encodings as they are, absolute: the SDR white's own
nits. A Wayland compositor maps the surface's reference white onto its own
(KWin's SDR brightness, which SDL gives as the SDR white: the patched
SDL's reference luminance), and the Linux drivers say none, so it is the
protocol's for the encoding: 203 nits for PQ (BT.2408's), scRGB's 1.0 (80
nits) for linear sRGB (wp_color_manager_v1's ext_linear, as Mesa makes
it). The highlights are the same ratio over it in either case. */
static float encoding_white_nits(void)
{
#ifdef _WIN32
	return sdr_white_nits();
#else
	return vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? 80.0f : XGPU_HDR_REFERENCE_WHITE_NITS;
#endif
}

/* paper white over the system's SDR white (the setting's nits over the
SDR white's), no brighter than the display can show */
static float paper_white_setting(float headroom)
{
	float setting = paper_white_nits() / sdr_white_nits();

	if (!(setting > 0.0f))
		setting = 1.0f;
	return setting > headroom ? headroom : setting;
}

/* the window's headroom, at least 1 */
XGPU_VK_HIDDEN float window_headroom(void)
{
	float headroom = float_of(__atomic_load_n(&vk.window_headroom, __ATOMIC_ACQUIRE));

	return headroom >= 1.0f ? headroom : 1.0f;
}

/* the headroom the encoding takes: the window's, or the player's peak
(display.hdr_peak_nits) over the system's SDR white */
static float peak_headroom(void)
{
	return xgpu_hdr_peak_headroom(__atomic_load_n(&vk.hdr_peak_nits, __ATOMIC_ACQUIRE), window_headroom(),
		sdr_white_nits());
}

void xgpu_vulkan_hdr_frame(struct xgpu_hdr_frame *frame)
{
	float headroom = peak_headroom(), setting, nits;

	memset(frame, 0, sizeof(*frame));
	frame->mode = vk.hdr_mode;
	frame->auto_exposure = vk.hdr_mode == XGPU_HDR_MODE_CAMERA && vk.hdr_auto_exposure;
	frame->output = XGPU_HDR_OUTPUT_SDR;
	frame->paper_white = 1.0f;
	frame->peak = 1.0f;
	frame->ui = 1.0f;
	if (vk.hdr_output == XGPU_HDR_OUTPUT_SDR)
		return;
#ifdef __APPLE__
	frame->sdr_curve = xgpu_hdr_sdr_curve_of(__atomic_load_n(&vk.hdr_sdr_curve, __ATOMIC_ACQUIRE), 1);
#else
	frame->sdr_curve = xgpu_hdr_sdr_curve_of(__atomic_load_n(&vk.hdr_sdr_curve, __ATOMIC_ACQUIRE), 0);
#endif
	setting = paper_white_setting(headroom);
	/* (in the encoding's nits) */
	nits = encoding_white_nits() * setting;
	frame->output = vk.hdr_output;
	frame->paper_white = vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? nits / 80.0f : nits / 10000.0f;
	frame->peak = headroom / setting;
	/* (the UI's white over the system's SDR white as paper white's is: on
	Linux relative to the compositor's, no brighter than the display) */
	frame->ui = xgpu_hdr_ui_white((float)vk.hdr_ui_nits / sdr_white_nits(), setting, headroom);
	/* (display.hdr_gamut "expanded", toward the display's primaries, #1124) */
	frame->gamut = __atomic_load_n(&vk.hdr_gamut, __ATOMIC_ACQUIRE);
	frame->gamut_target = float_of(__atomic_load_n(&vk.window_gamut, __ATOMIC_ACQUIRE));
	/* (#1122: with a peak of the player's, the display's full-frame peak
	in paper whites and its black in the output's units, where the system
	reports them; the System peak's picture as it was) */
	if (__atomic_load_n(&vk.hdr_peak_nits, __ATOMIC_ACQUIRE) > 0)
	{
		float full = float_of(__atomic_load_n(&vk.window_full_frame, __ATOMIC_ACQUIRE));
		float black = float_of(__atomic_load_n(&vk.window_black, __ATOMIC_ACQUIRE));
		float scale = encoding_white_nits() / sdr_white_nits();

		frame->full_frame = full > 0.0f ? full / (sdr_white_nits() * setting) : 0.0f;
		frame->black = black > 0.0f ? black * scale / (vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? 80.0f : 10000.0f) :
			0.0f;
	}
}

/* the swapchain's HDR metadata (VK_EXT_hdr_metadata, where the device has
it), in the encoding's nits: the content's gamut sRGB's (the frame's
primaries), its light at most the display's peak, on average about paper
white. Set with each swapchain (made: 1), and again whenever paper white,
the display's SDR white or its headroom moves those values: a display that
takes static metadata keeps the last it was given. */
static void hdr_metadata_set(int made)
{
	VkHdrMetadataEXT metadata;
	float headroom = peak_headroom();
	float peak = encoding_white_nits() * headroom;
	float average = encoding_white_nits() * paper_white_setting(headroom);

	if (!vkSetHdrMetadataEXT || !vk.swapchain || vk.hdr_output == XGPU_HDR_OUTPUT_SDR)
		return;
	if (!made && peak == vk.hdr_metadata_peak && average == vk.hdr_metadata_average)
		return;
	vk.hdr_metadata_peak = peak;
	vk.hdr_metadata_average = average;
	memset(&metadata, 0, sizeof(metadata));
	metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
	metadata.displayPrimaryRed.x = 0.640f;
	metadata.displayPrimaryRed.y = 0.330f;
	metadata.displayPrimaryGreen.x = 0.300f;
	metadata.displayPrimaryGreen.y = 0.600f;
	metadata.displayPrimaryBlue.x = 0.150f;
	metadata.displayPrimaryBlue.y = 0.060f;
	metadata.whitePoint.x = 0.3127f;
	metadata.whitePoint.y = 0.3290f;
	metadata.maxLuminance = peak;
	metadata.minLuminance = 0.0f;
	metadata.maxContentLightLevel = peak;
	metadata.maxFrameAverageLightLevel = average;
	vkSetHdrMetadataEXT(vk.device, 1, &vk.swapchain, &metadata);
}

/* what changed from any thread (the window's size, the swap interval, the
display's HDR) taken up by the render thread: the swapchain made again for
it */
static void window_changes(void)
{
	uint32_t asked = __atomic_load_n(&vk.interval_asked, __ATOMIC_ACQUIRE);

	if (__atomic_exchange_n(&vk.window_resized, 0, __ATOMIC_ACQ_REL))
	{
		vk.swapchain_stale = 1;
		vk.resize_checks = RESIZE_CHECKS;
	}
	if (asked && (int)(asked - 1) != vk.interval)
	{
		/* (made again for its present mode: not for the refreshes a
		frame is shown for, xgpu_vulkan_frame_end's) */
		if (((int)(asked - 1) > 0) != (vk.interval > 0))
			vk.swapchain_stale = 1;
		vk.interval = (int)(asked - 1);
	}
	/* (display.hdr: the display told of again, and the swapchain made
	again where its output changes) */
	if (__atomic_exchange_n(&vk.window_hdr_changed, 0, __ATOMIC_ACQ_REL) && vk.swapchain)
	{
		display_hdr_tell();
		if (hdr_output_choose() != vk.hdr_output)
			vk.swapchain_stale = 1;
		else
			hdr_metadata_set(0);
	}
}

/* the surface's extent the size the window was last told (either way
round: Android's is the display's way up), or none, the swapchain's then */
static int resize_told(VkExtent2D extent)
{
	uint64_t size = __atomic_load_n(&vk.window_size, __ATOMIC_ACQUIRE);
	uint32_t width = (uint32_t)(size >> 32), height = (uint32_t)size;

	return extent.width == 0xffffffffu || (extent.width == width && extent.height == height) ||
		(extent.width == height && extent.height == width);
}

static float swapchain_levels(void);

static int swapchain_make(void)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkSurfaceFormatKHR formats[64];
	VkPresentModeKHR modes[16];
	VkSwapchainCreateInfoKHR info;
#ifdef VK_NV_low_latency2
	VkSwapchainLatencyCreateInfoNV latency_create;
#endif
	VkSemaphoreCreateInfo semaphore;
	uint32_t format_count = 64, mode_count = 16, index;
	VkSwapchainKHR old = vk.swapchain;
	VkColorSpaceKHR color_space;
	VkResult result;
	uint64_t size;
	int turns;

	window_changes();
	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &capabilities);
	if (result == VK_ERROR_SURFACE_LOST_KHR)
	{
		surface_lost("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
		return 0;
	}
	if (!check(result, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
		return 0;
	vkGetPhysicalDeviceSurfaceFormatsKHR(vk.physical, vk.surface, &format_count, formats);
	vkGetPhysicalDeviceSurfacePresentModesKHR(vk.physical, vk.surface, &mode_count, modes);
	if (!format_count)
		return 0;
	/* display.hdr: the HDR outputs the surface has (with the instance's
	colour spaces), told the host; the output the frames want */
	vk.surface_hdr = 0;
	for (index = 0; index < format_count && vk.colorspaces && vk.encode && vk.display_hdr; index++)
	{
		if (formats[index].format == VK_FORMAT_R16G16B16A16_SFLOAT &&
			formats[index].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT)
			vk.surface_hdr |= 1u << XGPU_HDR_OUTPUT_SCRGB;
		if (formats[index].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
			formats[index].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT)
			vk.surface_hdr |= 1u << XGPU_HDR_OUTPUT_PQ;
	}
	__atomic_store_n(&vk.window_hdr_changed, 0u, __ATOMIC_RELEASE);
	display_hdr_tell();
	vk.hdr_output = hdr_output_choose();
	color_space = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	if (vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB)
	{
		vk.swapchain_format = VK_FORMAT_R16G16B16A16_SFLOAT;
		color_space = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
	}
	else if (vk.hdr_output == XGPU_HDR_OUTPUT_PQ)
	{
		vk.swapchain_format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
		color_space = VK_COLOR_SPACE_HDR10_ST2084_EXT;
	}
	else
	{
		/* (8 bits, sRGB's colour space: the first the surface lists, or
		of any format) */
		vk.swapchain_format = formats[0].format;
		color_space = formats[0].colorSpace;
		for (index = 0; index < format_count; index++)
		{
			if (formats[index].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				vk.swapchain_format = formats[index].format;
				color_space = formats[index].colorSpace;
				break;
			}
		}
		for (index = 0; index < format_count; index++)
		{
			if ((formats[index].format == VK_FORMAT_B8G8R8A8_UNORM || formats[index].format == VK_FORMAT_R8G8B8A8_UNORM) &&
				formats[index].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				vk.swapchain_format = formats[index].format;
				color_space = formats[index].colorSpace;
				break;
			}
		}
		/* (display.output_depth's 16-bit frame: 10 bits where the surface
		lists them in sRGB's colour space, the last pass dithering to 1023
		levels; else the 8 bits above, dithered to 255) */
		for (index = 0; index < format_count && vk.deep_wanted; index++)
		{
			if ((formats[index].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ||
				formats[index].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32) &&
				formats[index].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
			{
				vk.swapchain_format = formats[index].format;
				color_space = formats[index].colorSpace;
				break;
			}
		}
	}
	vk.present_mode = present_mode_choose(modes, mode_count, vk.interval);
	/* Turned (Android's landscape on a phone whose own way up is portrait):
	the swapchain is the display's way up, its width and height the
	surface's swapped for a quarter turn, and the frames are drawn turned
	into it (present_turned), so that the compositor has nothing to turn
	and no SUBOPTIMAL to report. Without a way to turn them, the swapchain
	is the window's way up and the compositor turns it. */
	turns = vk.rotate && (capabilities.supportedTransforms & capabilities.currentTransform) ?
		transform_turns(capabilities.currentTransform) : 0;
	vk.swapchain_extent = capabilities.currentExtent;
	if (vk.swapchain_extent.width == 0xffffffffu)
	{
		size = __atomic_load_n(&vk.window_size, __ATOMIC_ACQUIRE);
		vk.swapchain_extent.width = (uint32_t)(size >> 32) ? (uint32_t)(size >> 32) : 640;
		vk.swapchain_extent.height = (uint32_t)size ? (uint32_t)size : 480;
	}
	else if (turns & 1)
	{
		vk.swapchain_extent.width = capabilities.currentExtent.height;
		vk.swapchain_extent.height = capabilities.currentExtent.width;
	}
#ifdef __ANDROID__
	/* display.render_scale: the swapchain smaller than the surface, which
	Android's compositor scales up to it, as the game's frames are its size
	(host_sdl.c's window size) */
	if (capabilities.currentExtent.width != 0xffffffffu && host_app_render_scale() < 1.0f)
	{
		vk.swapchain_extent.width = (uint32_t)(vk.swapchain_extent.width * host_app_render_scale() + 0.5f) & ~1u;
		vk.swapchain_extent.height = (uint32_t)(vk.swapchain_extent.height * host_app_render_scale() + 0.5f) & ~1u;
		if (vk.swapchain_extent.width < capabilities.minImageExtent.width)
			vk.swapchain_extent.width = capabilities.minImageExtent.width;
		if (vk.swapchain_extent.height < capabilities.minImageExtent.height)
			vk.swapchain_extent.height = capabilities.minImageExtent.height;
	}
#endif
	if (!vk.swapchain_extent.width || !vk.swapchain_extent.height)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	info.surface = vk.surface;
	/* (paced or bounded by the display, at most one frame waits for it
	while the next is drawn: three images, one on screen, one waiting, one
	drawn into. FIFO not paced by it (a display that says nothing of its
	presents): the least, two at least, so that the swapchain itself bounds
	the frames queued ahead of the display, beside the GPU's bound
	(xgpu_vulkan_pacing_frames_ahead). Else one more than the least, for
	the frames queued ahead. VRR: two may wait for it, so four, the render
	thread never held for an image while the display is slow to let one go) */
	info.minImageCount = capabilities.minImageCount + 1;
	if (vk.paced && vk.interval <= 1)
	{
		uint32_t least = vk.paced == XGPU_VULKAN_PACING_VARIABLE ? 4 : 3;

		info.minImageCount = capabilities.minImageCount > least ? capabilities.minImageCount : least;
	}
	else if (!vk.paced && vk.present_mode == VK_PRESENT_MODE_FIFO_KHR)
		info.minImageCount = capabilities.minImageCount > 2 ? capabilities.minImageCount : 2;
	/* (MAILBOX / IMMEDIATE: request at least 4 swapchain images so
	vkAcquireNextImageKHR never blocks waiting on an in-flight GPU frame) */
	if ((vk.present_mode == VK_PRESENT_MODE_MAILBOX_KHR || vk.present_mode == VK_PRESENT_MODE_IMMEDIATE_KHR) &&
		info.minImageCount < 4)
		info.minImageCount = 4;
	/* (display.frame_generation: request at least 6 swapchain images so WSI
	scanout/compositor (1-2), the sleeping drawn frame (1), and the next
	frame's generated + drawn pair (2) never starve vkAcquireNextImageKHR) */
	vk.framegen_images = xgpu_vulkan_framegen_active();
	if (vk.framegen_images)
	{
		if (info.minImageCount < 6)
			info.minImageCount = 6;
	}
	if (capabilities.maxImageCount && info.minImageCount > capabilities.maxImageCount)
		info.minImageCount = capabilities.maxImageCount;
	if (info.minImageCount > 8)
		info.minImageCount = 8;
	info.imageFormat = vk.swapchain_format;
	info.imageColorSpace = color_space;
	info.imageExtent = vk.swapchain_extent;
	info.imageArrayLayers = 1;
	info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
		info.imageUsage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.preTransform = turns ? capabilities.currentTransform :
		(capabilities.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ?
		VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR : capabilities.currentTransform;
	info.compositeAlpha = (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) ?
		VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR : (VkCompositeAlphaFlagBitsKHR)(capabilities.supportedCompositeAlpha &
		-capabilities.supportedCompositeAlpha);
	info.presentMode = vk.present_mode;
	info.clipped = VK_TRUE;
	info.oldSwapchain = old;
#ifdef VK_NV_low_latency2
	if (vk.low_latency2)
	{
		memset(&latency_create, 0, sizeof(latency_create));
		latency_create.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_LATENCY_CREATE_INFO_NV;
		latency_create.pNext = info.pNext;
		latency_create.latencyModeEnable = VK_TRUE;
		info.pNext = &latency_create;
	}
#endif
	if (old)
	{
		/* (display.low_latency's thread let go of the one before first: a
		swapchain made from it must have it to itself, and the thread's
		calls on it, display timing's, crashed gamescope's layer on the Steam
		Deck as the new one was made) */
		(void)xgpu_vulkan_framegen_presented();
		reflex_swapchain_set(VK_NULL_HANDLE);
		xgpu_vulkan_pacing_swapchain(VK_NULL_HANDLE);
		vkDeviceWaitIdle(vk.device);
		for (index = 0; index < vk.swapchain_image_count; index++)
		{
			if (vk.presentable[index])
				vkDestroySemaphore(vk.device, vk.presentable[index], NULL);
			vk.presentable[index] = VK_NULL_HANDLE;
			if (vk.swapchain_views[index][0])
				vkDestroyImageView(vk.device, vk.swapchain_views[index][0], NULL);
			memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
		}
		vk.swapchain_direct = 0;
		vk.swapchain_target_format = XGPU_VULKAN_FORMAT_NONE;
	}
	result = vkCreateSwapchainKHR(vk.device, &info, NULL, &vk.swapchain);
	if (result < 0)
	{
		vk.swapchain = VK_NULL_HANDLE;
		vk.swapchain_image_count = 0;
		reflex_swapchain_set(VK_NULL_HANDLE);
		xgpu_vulkan_pacing_swapchain(VK_NULL_HANDLE);
		if (old)
			vkDestroySwapchainKHR(vk.device, old, NULL);
		if (result == VK_ERROR_SURFACE_LOST_KHR)
			surface_lost("vkCreateSwapchainKHR");
		else
			check(result, "vkCreateSwapchainKHR");
		return 0;
	}
	/* (the presents to the one before no longer waited for) */
	xgpu_vulkan_pacing_swapchain(vk.swapchain);
	reflex_swapchain_set(vk.swapchain);
	reflex_mode_update(1);
	if (old)
		vkDestroySwapchainKHR(vk.device, old, NULL);
	vk.swapchain_image_count = 8;
	vkGetSwapchainImagesKHR(vk.device, vk.swapchain, &vk.swapchain_image_count, vk.swapchain_images);
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	for (index = 0; index < vk.swapchain_image_count; index++)
		vkCreateSemaphore(vk.device, &semaphore, NULL, &vk.presentable[index]);
	vk.swapchain_direct = 0;
	vk.swapchain_target_format = XGPU_VULKAN_FORMAT_NONE;
	if (info.imageUsage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)
	{
		uint8_t sc_fmt = vk.swapchain_format == VK_FORMAT_B8G8R8A8_UNORM ? XGPU_VULKAN_FORMAT_BGRA8 :
			vk.swapchain_format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 ? XGPU_VULKAN_FORMAT_RGB10A2 :
			vk.swapchain_format == VK_FORMAT_R16G16B16A16_SFLOAT ? XGPU_VULKAN_FORMAT_RGBA16F :
			XGPU_VULKAN_FORMAT_NONE;

		if (sc_fmt != XGPU_VULKAN_FORMAT_NONE)
		{
			int views_ok = 1;

			for (index = 0; index < vk.swapchain_image_count; index++)
			{
				VkImageViewCreateInfo view_info;

				memset(&view_info, 0, sizeof(view_info));
				view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
				view_info.image = vk.swapchain_images[index];
				view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
				view_info.format = vk.swapchain_format;
				view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
				view_info.subresourceRange.levelCount = 1;
				view_info.subresourceRange.layerCount = 1;
				memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
				if (vkCreateImageView(vk.device, &view_info, NULL, &vk.swapchain_views[index][0]) != VK_SUCCESS)
				{
					views_ok = 0;
					break;
				}
				memset(&vk.swapchain_targets[index], 0, sizeof(vk.swapchain_targets[index]));
				vk.swapchain_targets[index].description.type = XGPU_VULKAN_IMAGE_2D;
				vk.swapchain_targets[index].description.format = sc_fmt;
				vk.swapchain_targets[index].description.usage = XGPU_VULKAN_USAGE_TARGET;
				vk.swapchain_targets[index].description.width = vk.swapchain_extent.width;
				vk.swapchain_targets[index].description.height = vk.swapchain_extent.height;
				vk.swapchain_targets[index].description.depth_or_layers = 1;
				vk.swapchain_targets[index].description.levels = 1;
				vk.swapchain_targets[index].description.samples = 1;
				vk.swapchain_targets[index].image = vk.swapchain_images[index];
				vk.swapchain_targets[index].format = vk.swapchain_format;
				vk.swapchain_targets[index].aspect = VK_IMAGE_ASPECT_COLOR_BIT;
				vk.swapchain_targets[index].attachments = vk.swapchain_views[index];
				vk.swapchain_targets[index].attachment_count = 4;
				vk.swapchain_targets[index].number = ++vk.image_number;
			}
			if (views_ok)
			{
				vk.swapchain_direct = 1;
				vk.swapchain_target_format = sc_fmt;
			}
			else
			{
				for (index = 0; index < vk.swapchain_image_count; index++)
				{
					if (vk.swapchain_views[index][0])
						vkDestroyImageView(vk.device, vk.swapchain_views[index][0], NULL);
					memset(vk.swapchain_views[index], 0, sizeof(vk.swapchain_views[index]));
				}
			}
		}
	}
	vk.swapchain_stale = 0;
	vk.swapchain_turns = turns;
	vk.surface_extent = capabilities.currentExtent;
	/* (the window's new size come: RESIZE_CHECKS done) */
	if (resize_told(capabilities.currentExtent))
		vk.resize_checks = 0;
	vk.surface_transform = capabilities.currentTransform;
	vk.suboptimal_presents = 0;
	hdr_metadata_set(1);
	host_logf(HOST_LOG_INFO, "vulkan: swapchain %ux%u, %u images, present mode %s, turned %d%s", vk.swapchain_extent.width,
		vk.swapchain_extent.height, vk.swapchain_image_count, present_mode_name(vk.present_mode), turns * 90,
		vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB ? ", HDR (scRGB)" : vk.hdr_output == XGPU_HDR_OUTPUT_PQ ? ", HDR (HDR10)" :
		swapchain_levels() == 1023.0f ? ", SDR 10-bit" : vk.deep_wanted ? ", SDR 8-bit (no 10-bit format), dithered" : "");
	return 1;
}

void xgpu_vulkan_window_resized(uint32_t width, uint32_t height)
{
	__atomic_store_n(&vk.window_size, (uint64_t)width << 32 | height, __ATOMIC_RELEASE);
	__atomic_store_n(&vk.window_resized, 1, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_hidden(int hidden)
{
	__atomic_store_n(&vk.window_hidden, hidden ? 1 : 0, __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_low_latency(int mode)
{
	__atomic_store_n(&vk.low_latency, (uint32_t)(mode >= 0 && mode <= 4 ? mode : 0), __ATOMIC_RELEASE);
}

void xgpu_vulkan_window_interval(int interval)
{
	__atomic_store_n(&vk.interval_asked, (uint32_t)(interval > 0 ? (interval < 8 ? interval : 8) : 0) + 1,
		__ATOMIC_RELEASE);
}

/* 1 if the surface's extent or transform changed from the swapchain's
(which making it again mends) or the surface is lost */
static int surface_changed(void)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkResult result;

	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.physical, vk.surface, &capabilities);
	if (result == VK_ERROR_SURFACE_LOST_KHR)
	{
		surface_lost("vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
		return 1;
	}
	if (!check(result, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR"))
		return 1;
	return capabilities.currentTransform != vk.surface_transform ||
		(capabilities.currentExtent.width != 0xffffffffu &&
		(capabilities.currentExtent.width != vk.surface_extent.width ||
		capabilities.currentExtent.height != vk.surface_extent.height));
}

/* a SUBOPTIMAL present: surface_changed, else the present is fine as it is
(a compositor that turns or scales it), and the surface is asked again
only after SUBOPTIMAL_CHECKS more */
static int swapchain_changed(void)
{
	if (vk.suboptimal_presents++ % SUBOPTIMAL_CHECKS)
		return 0;
	return surface_changed();
}

void xgpu_vulkan_window_suspend(int suspended)
{
	if (!vk.device)
		return;
	if (suspended)
	{
		if (!vk.window_suspended && vk.surface_create)
			host_logf(HOST_LOG_INFO, "vulkan: the app is in the background: the window's surface is let go of");
		vk.window_suspended = 1;
		(void)xgpu_vulkan_framegen_presented();
		vkDeviceWaitIdle(vk.device);
		surface_forget();
		xgpu_vulkan_pipeline_cache_save();
		return;
	}
	if (vk.window_suspended)
		host_logf(HOST_LOG_INFO, "vulkan: the app is back: the window's surface is made again");
	vk.window_suspended = 0;
	vk.surface_failing = 1;
	surface_remake();
}

/* the frame turned for a swapchain made for the display's way up: the
turned image (the frame's own if it cannot be turned, and no later
swapchain is turned); the targets and visibility test as they were */
static struct xgpu_vulkan_image *present_turned(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth, *turned;
	uint32_t layer = vk.layer, views = vk.views;
	int test_active = vk.test_active;

	pass_end();
	vk.test_active = 0;
	turned = vk.rotate(image, vk.swapchain_turns);
	pass_end();
	vk.test_active = test_active;
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	if (turned)
		return turned;
	host_logf(HOST_LOG_WARN, "vulkan: the frame cannot be turned for the display: the compositor turns it");
	vk.rotate = NULL;
	vk.swapchain_stale = 1;
	return image;
}

/* the sharp upscale (display.render_scale's, "sharp bilinear"), on one
axis: the whole factor nearest scales the frame's pixels up by first, the
least that reaches the pixels it is shown at; 1 where it is shown at no
more than its own (linear alone, as a larger frame is scaled down) */
static uint32_t sharp_factor(uint32_t frame, uint32_t shown)
{
	return frame && shown > frame ? (shown + frame - 1) / frame : 1;
}

enum
{
	/* one linear blit (the frame shown at no more than its pixels) */
	SHARP_LINEAR,
	/* one nearest blit: each way a whole multiple of the frame (or its
	size) */
	SHARP_NEAREST,
	/* nearest by the factors into an image of their size, then linear
	from it: 480 rows shown at 2160 are 5 times 480, 2400, then 2160 */
	SHARP_PRESCALED,
};

/* how a frame of a size is shown at another (its factors each way) */
static int sharp_plan(uint32_t frame_width, uint32_t frame_height, uint32_t shown_width, uint32_t shown_height,
	uint32_t factors[2])
{
	factors[0] = sharp_factor(frame_width, shown_width);
	factors[1] = sharp_factor(frame_height, shown_height);
	if (frame_width * factors[0] == shown_width && frame_height * factors[1] == shown_height)
		return SHARP_NEAREST;
	return factors[0] == 1 && factors[1] == 1 ? SHARP_LINEAR : SHARP_PRESCALED;
}

/* the blit's source made ready for a sharp upscale to the blit's
destination: the filter it is blitted with, and for SHARP_PRESCALED the
frame scaled up by nearest into vk.sharp_image (kept, made larger only as
it must be), which is then the source; linear as before where that image
cannot be made */
static VkFilter present_sharp(VkCommandBuffer commands, struct xgpu_vulkan_image **image, VkImageBlit *blit)
{
	struct xgpu_vulkan_image_description description;
	const struct xgpu_vulkan_image *frame = *image;
	uint32_t factors[2], width, height;
	VkImageBlit nearest;
	int plan;

	/* (only for the render scale: "original" resolution scaling's 640x480
	stays as soft as it always was) */
	if (!vk.sharp_upscale || !__atomic_load_n(&vk.sharp_wanted, __ATOMIC_ACQUIRE))
		return VK_FILTER_LINEAR;
	plan = sharp_plan(frame->description.width, frame->description.height,
		(uint32_t)(blit->dstOffsets[1].x - blit->dstOffsets[0].x), (uint32_t)(blit->dstOffsets[1].y - blit->dstOffsets[0].y),
		factors);
	if (plan != SHARP_PRESCALED)
		return plan == SHARP_NEAREST ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
	width = frame->description.width * factors[0];
	height = frame->description.height * factors[1];
	if (vk.sharp_image && (vk.sharp_image->description.format != frame->description.format ||
		vk.sharp_image->description.width < width || vk.sharp_image->description.height < height))
	{
		xgpu_vulkan_image_destroy(vk.sharp_image);
		vk.sharp_image = NULL;
	}
	if (!vk.sharp_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = frame->description.format;
		description.width = width;
		description.height = height;
		description.depth_or_layers = 1;
		description.levels = 1;
		vk.sharp_image = xgpu_vulkan_image_create(&description);
		if (!vk.sharp_image)
		{
			vk.sharp_upscale = 0;
			host_logf(HOST_LOG_WARN, "vulkan: no %ux%u image to scale the frame up sharply in: scaled up smoothly",
				width, height);
			return VK_FILTER_LINEAR;
		}
	}
	nearest = *blit;
	nearest.dstOffsets[0].x = nearest.dstOffsets[0].y = 0;
	nearest.dstOffsets[1].x = (int32_t)width;
	nearest.dstOffsets[1].y = (int32_t)height;
	vk.sharp_image->used = vk.serial;
	image_use(vk.sharp_image);
	image_written(vk.sharp_image);
	vkCmdBlitImage(commands, frame->image, VK_IMAGE_LAYOUT_GENERAL, vk.sharp_image->image, VK_IMAGE_LAYOUT_GENERAL, 1,
		&nearest, VK_FILTER_NEAREST);
	barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
		VK_ACCESS_TRANSFER_READ_BIT);
	blit->srcOffsets[1].x = (int32_t)width;
	blit->srcOffsets[1].y = (int32_t)height;
	*image = vk.sharp_image;
	return VK_FILTER_LINEAR;
}

void xgpu_vulkan_image_stretch(struct xgpu_vulkan_image *source, const int32_t from[4],
	struct xgpu_vulkan_image *destination, const int32_t to[4])
{
	struct xgpu_vulkan_image_description description;
	VkCommandBuffer commands;
	VkImageBlit blit, nearest;
	VkFilter filter = VK_FILTER_LINEAR;
	uint32_t factors[2], width, height;
	int plan = SHARP_LINEAR;

	if (!source || !destination || source == destination || source->transient || destination->transient ||
		(source->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) || source->description.samples > 1 ||
		destination->description.samples > 1 || from[0] < 0 || from[1] < 0 || to[0] < 0 || to[1] < 0 ||
		from[2] <= from[0] || from[3] <= from[1] || to[2] <= to[0] || to[3] <= to[1] ||
		from[2] > (int32_t)source->description.width || from[3] > (int32_t)source->description.height ||
		to[2] > (int32_t)destination->description.width || to[3] > (int32_t)destination->description.height)
		return;
	vk.aside_allowed = 1;
	commands = main_commands();
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[0].x = from[0];
	blit.srcOffsets[0].y = from[1];
	blit.srcOffsets[1].x = from[2];
	blit.srcOffsets[1].y = from[3];
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = to[0];
	blit.dstOffsets[0].y = to[1];
	blit.dstOffsets[1].x = to[2];
	blit.dstOffsets[1].y = to[3];
	blit.dstOffsets[1].z = 1;
	source->used = destination->used = vk.serial;
	image_use(source);
	image_use(destination);
	image_written(destination);
	/* (sharply where the options allow it, as present_sharp scales a
	frame: nearest by whole multiples, then linear) */
	if (vk.sharp_upscale)
		plan = sharp_plan((uint32_t)(from[2] - from[0]), (uint32_t)(from[3] - from[1]), (uint32_t)(to[2] - to[0]),
			(uint32_t)(to[3] - to[1]), factors);
	if (plan == SHARP_NEAREST)
		filter = VK_FILTER_NEAREST;
	else if (plan == SHARP_PRESCALED)
	{
		width = (uint32_t)(from[2] - from[0]) * factors[0];
		height = (uint32_t)(from[3] - from[1]) * factors[1];
		if (vk.view_sharp_image && (vk.view_sharp_image->description.format != source->description.format ||
			vk.view_sharp_image->description.width < width || vk.view_sharp_image->description.height < height))
		{
			xgpu_vulkan_image_destroy(vk.view_sharp_image);
			vk.view_sharp_image = NULL;
		}
		if (!vk.view_sharp_image)
		{
			memset(&description, 0, sizeof(description));
			description.type = XGPU_VULKAN_IMAGE_2D;
			description.format = source->description.format;
			description.width = width;
			description.height = height;
			description.depth_or_layers = 1;
			description.levels = 1;
			vk.view_sharp_image = xgpu_vulkan_image_create(&description);
		}
		if (vk.view_sharp_image)
		{
			nearest = blit;
			nearest.dstOffsets[0].x = nearest.dstOffsets[0].y = 0;
			nearest.dstOffsets[1].x = (int32_t)width;
			nearest.dstOffsets[1].y = (int32_t)height;
			vk.view_sharp_image->used = vk.serial;
			image_use(vk.view_sharp_image);
			image_written(vk.view_sharp_image);
			vkCmdBlitImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, vk.view_sharp_image->image,
				VK_IMAGE_LAYOUT_GENERAL, 1, &nearest, VK_FILTER_NEAREST);
			barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
			blit.srcOffsets[0].x = blit.srcOffsets[0].y = 0;
			blit.srcOffsets[1].x = (int32_t)width;
			blit.srcOffsets[1].y = (int32_t)height;
			vkCmdBlitImage(commands, vk.view_sharp_image->image, VK_IMAGE_LAYOUT_GENERAL, destination->image,
				VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
			image_transfer_done(commands, destination, source);
			return;
		}
	}
	vkCmdBlitImage(commands, source->image, VK_IMAGE_LAYOUT_GENERAL, destination->image, VK_IMAGE_LAYOUT_GENERAL, 1,
		&blit, filter);
	image_transfer_done(commands, destination, source);
}

/* the levels a channel of the SDR swapchain's format is dithered to: 255
for 8 bits, 1023 for 10; 0 for any other (an sRGB format, which the blit
encodes, or fewer bits: not dithered) */
static float swapchain_levels(void)
{
	switch (vk.swapchain_format)
	{
	case VK_FORMAT_B8G8R8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_A8B8G8R8_UNORM_PACK32:
		return 255.0f;
	case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
	case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
		return 1023.0f;
	default:
		return 0.0f;
	}
}

/* the frame is shown smaller than it is (supersampling) either way: the
last pass scales it down by its area (#1117), where a linear blit would
skip texels, and in light (#1224), where a blit, 2's too, would average the
codes */
static int present_area_scaled(const struct xgpu_vulkan_image *image, uint32_t width, uint32_t height)
{
	return image->description.width > width || image->description.height > height;
}

/* The frame's last pass for the swapchain (#1108), at the picture's size
in it (width, height): what it is drawn with (output) and into (format), 0
where it is not wanted. An HDR swapchain's frame is always encoded (10-bit
PQ dithered, scRGB's half floats not). An SDR frame is drawn where
display.gamma curves it or display.color_filter shifts it, or where it has more bits than the swapchain (the
half floats of display.hdr "on" over an SDR display, display.output_depth's
RGBA16), and dithered then;
an 8-bit frame at gamma 1 is the swapchain's codes already, which a dither
could only add noise to: blitted as before, byte for byte, unless it is
scaled down (present_area_scaled). The pass scales
the frame as present_sharp's blits would (its factors), so the dither's
pattern is drawn at the swapchain's own pixels. */
static int present_output(const struct xgpu_vulkan_image *image, uint32_t width, uint32_t height,
	struct xgpu_vulkan_output *output, uint8_t *format)
{
	uint32_t bits = __atomic_load_n(&vk.gamma_setting, __ATOMIC_ACQUIRE);
	float gamma;
	int filtered;

	memcpy(&gamma, &bits, sizeof(gamma));
	memset(output, 0, sizeof(*output));
	output->width = width;
	output->height = height;
	output->factors[0] = output->factors[1] = 1;
	output->power = 1.0f;
	/* (display.color_filter: the pass drawn for it, SDR or HDR) */
	filtered = xgpu_hdr_color_filter_rows(__atomic_load_n(&vk.color_filter_setting, __ATOMIC_ACQUIRE), output->filter);
	if (vk.sharp_upscale && __atomic_load_n(&vk.sharp_wanted, __ATOMIC_ACQUIRE))
		(void)sharp_plan(image->description.width, image->description.height, width, height, output->factors);
	switch (vk.hdr_output)
	{
	case XGPU_HDR_OUTPUT_PQ:
		*format = XGPU_VULKAN_FORMAT_RGB10A2;
		output->levels = 1023.0f;
		return 1;
	case XGPU_HDR_OUTPUT_SCRGB:
		*format = XGPU_VULKAN_FORMAT_RGBA16F;
		return 1;
	default:
		break;
	}
	output->levels = swapchain_levels();
	*format = output->levels == 1023.0f ? XGPU_VULKAN_FORMAT_RGB10A2 : XGPU_VULKAN_FORMAT_BGRA8;
	if (gamma > 0.0f && gamma != 1.0f)
		output->power = 1.0f / gamma;
	return output->power != 1.0f || filtered ||
		(output->levels > 0.0f && image->description.format != XGPU_VULKAN_FORMAT_BGRA8) ||
		present_area_scaled(image, width, height);
}

/* the frame's last pass drawn (the options' encode, into an image of its
own of the output's size and format); the targets and visibility test as
they were. Where it cannot be: an HDR swapchain's frame NULL (logged; the
swapchain is SDR from then on, and the display told it shows no HDR), an
SDR one's the frame itself, as drawn. */
static struct xgpu_vulkan_image *present_last_into(struct xgpu_vulkan_image *image, const struct xgpu_vulkan_output *output,
	uint8_t format, struct xgpu_vulkan_image *target)
{
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth, *drawn;
	uint32_t layer = vk.layer, views = vk.views;
	int test_active = vk.test_active;
	struct xgpu_hdr_frame frame;

	xgpu_vulkan_hdr_frame(&frame);
	pass_end();
	vk.test_active = 0;
	drawn = target && vk.encode_into ? vk.encode_into(image, &frame, format, output, target) :
		vk.encode(image, &frame, format, output);
	pass_end();
	vk.test_active = test_active;
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	if (drawn)
		return drawn;
	if (vk.hdr_output == XGPU_HDR_OUTPUT_SDR)
		return image;
	host_logf(HOST_LOG_WARN, "vulkan: the frame cannot be encoded for the HDR swapchain: the window is SDR");
	vk.encode = NULL;
	vk.encode_into = NULL;
	vk.swapchain_stale = 1;
	return NULL;
}

static struct xgpu_vulkan_image *present_last(struct xgpu_vulkan_image *image, const struct xgpu_vulkan_output *output,
	uint8_t format)
{
	return present_last_into(image, output, format, NULL);
}

/* the picture's rectangle in the swapchain: letterboxed to the image's
shape, in the window as it is seen (the swapchain and the image turned
back): centered, or at the top of a taller window, as the game says
(d3d8_device.c's picture_top_in: display.picture_position, a portrait
window); then turned with the frame */
static void present_rectangle(const struct xgpu_vulkan_image *image, int turns, uint32_t *x, uint32_t *y,
	uint32_t *width, uint32_t *height)
{
	uint32_t window_width = turns & 1 ? vk.swapchain_extent.height : vk.swapchain_extent.width;
	uint32_t window_height = turns & 1 ? vk.swapchain_extent.width : vk.swapchain_extent.height;
	uint32_t image_width = turns & 1 ? image->description.height : image->description.width;
	uint32_t image_height = turns & 1 ? image->description.width : image->description.height;
	int top;

	*width = window_width;
	*height = (uint32_t)((uint64_t)*width * image_height / image_width);
	if (*height > window_height)
	{
		*height = window_height;
		*width = (uint32_t)((uint64_t)*height * image_width / image_height);
	}
	*x = (window_width - *width) / 2;
	top = __atomic_load_n(&vk.picture_top, __ATOMIC_ACQUIRE);
	*y = !top ? (window_height - *height) / 2 : (uint32_t)(top - 1) < window_height - *height ?
		(uint32_t)(top - 1) : window_height - *height;
	rectangle_turned(turns, window_width, window_height, x, y, width, height);
}

/* (render thread) display.frame_generation's presenting thread's last
present done, its result taken as one of this thread's would be */
static void framegen_presented(void)
{
	VkResult result = xgpu_vulkan_framegen_presented();

	if (result == VK_ERROR_SURFACE_LOST_KHR)
		surface_lost("vkQueuePresentKHR");
	else if (result == VK_ERROR_OUT_OF_DATE_KHR)
		vk.swapchain_stale = 1;
	else if (result != VK_SUBOPTIMAL_KHR)
		check(result, "vkQueuePresentKHR");
}

/* the image shown in the window: letterboxed into a swapchain image
(cleared black), then presented. 0 if nothing is presented: no surface (the
app in the background, the window not back yet), a swapchain that cannot
be made; the caller then submits the frame's work itself. how:
PRESENT_LATER, the drawn frame after a generated one
(display.frame_generation), its present left to the presenting thread,
which makes it half a frame's interval after the generated one's
(xgpu_vulkan_framegen.c); PRESENT_ENCODED, an image of the frame's last
pass already (frame_encoded's), copied as it is; PRESENT_GENERATED, a
generated frame, counted once presented (host_render_stream_frame_generated:
the frames shown that the game did not draw, for its frame rates) */
#define PRESENT_LATER 1
#define PRESENT_ENCODED 2
#define PRESENT_GENERATED 4
XGPU_VK_HIDDEN uint64_t present(struct xgpu_vulkan_image *image, int frame, int how)
{
	int later = (how & PRESENT_LATER) != 0, encoded = (how & PRESENT_ENCODED) != 0;
	int trace = host_load_trace_detail_enabled();
	VkSemaphore acquired;
	VkCommandBuffer commands;
	VkImageMemoryBarrier transition;
	VkClearColorValue black;
	VkImageSubresourceRange whole;
	VkImageBlit blit;
	VkFilter filter;
	struct xgpu_vulkan_image *drawn;
	VkPresentInfoKHR info;
	VkResult result;
	struct xgpu_vulkan_output output;
	uint32_t index, width = 0, height = 0, x = 0, y = 0;
	uint8_t format;
	int turns = 0, copied = 0, fifo, direct_encode = 0;

	uint64_t serial;

	if (__atomic_load_n(&vk.window_hidden, __ATOMIC_ACQUIRE) || (!vk.surface && !surface_remake()))
		return 0;
	window_changes();
	/* Non-blocking check for swapchain errors reported by the framegen
	presenting thread so async PRESENT_LATER frames still recreate cleanly. */
	if (vk.swapchain)
	{
		VkResult fg_result = xgpu_vulkan_framegen_poll_result();

		if (fg_result == VK_ERROR_SURFACE_LOST_KHR)
		{
			surface_lost("vkQueuePresentKHR");
			return 0;
		}
		else if (fg_result == VK_ERROR_OUT_OF_DATE_KHR ||
			(fg_result == VK_SUBOPTIMAL_KHR && swapchain_changed()))
			vk.swapchain_stale = 1;
		else if (fg_result != VK_SUCCESS && fg_result != VK_SUBOPTIMAL_KHR)
			check(fg_result, "vkQueuePresentKHR");
	}
	/* (display.output_depth: a 16-bit frame wants a 10-bit swapchain, an
	8-bit one the 8 bits it had; made again as that changes) */
	if (image && !encoded && (image->description.format == XGPU_VULKAN_FORMAT_RGBA16) != vk.deep_wanted)
	{
		vk.deep_wanted = image->description.format == XGPU_VULKAN_FORMAT_RGBA16;
		if (vk.swapchain)
			vk.swapchain_stale = 1;
	}
	/* (a resize's new size, told late: RESIZE_CHECKS) */
	if (vk.resize_checks && vk.swapchain && !vk.swapchain_stale && !(--vk.resize_checks % RESIZE_CHECK_EVERY))
	{
		if (surface_changed())
			vk.swapchain_stale = 1;
		if (!vk.surface)
			return 0;
	}
	if (vk.swapchain_stale || !vk.swapchain)
	{
		if (!swapchain_make())
			return 0;
	}
	if (image && !encoded && vk.swapchain_turns && vk.rotate)
	{
		image = present_turned(image);
		/* (none if it could not be turned: vk.rotate is let go of) */
		turns = vk.rotate ? vk.swapchain_turns : 0;
	}
	/* (the picture's rectangle; the frame's last pass drawn at its size,
	which the blit below then copies 1:1) */
	if (image)
		present_rectangle(image, turns, &x, &y, &width, &height);
	if (encoded)
		copied = 1;
	else if (image && vk.encode && width && height && present_output(image, width, height, &output, &format))
	{
		if (!vk.deferred && vk.encode_into && vk.swapchain_direct && !x && !y &&
			width == vk.swapchain_extent.width && height == vk.swapchain_extent.height &&
			format == vk.swapchain_target_format)
			direct_encode = 1;
		else
		{
			struct xgpu_vulkan_image *frame_image = image;

			image = present_last(image, &output, format);
			if (!image)
				return 0;
			copied = image != frame_image;
		}
	}
	/* (with FIFO a wait for the image, or in the present, is the display's
	pacing, not the thread's work (xgpu_vulkan_pacing_display_blocking);
	mailbox's and immediate's are not the display's) */
	fifo = vk.present_mode == VK_PRESENT_MODE_FIFO_KHR || vk.present_mode == VK_PRESENT_MODE_FIFO_RELAXED_KHR;
	/* Wave 57 / Wave 18A: Under FIFO (vsync) or <4 swapchain images, vkAcquireNextImageKHR
	 * can block waiting on display scanout, so submit recorded offscreen work before acquire.
	 * Under MAILBOX / IMMEDIATE with >=4 swapchain images, acquire is non-blocking and
	 * coalescing the frame into a single submission avoids an extra vkQueueSubmit, command
	 * pool reset, and full-pipeline ALL_COMMANDS barrier every frame (HALO_VULKAN_SPLIT_ACQUIRE
	 * overrides: 1 always split, 0 never split). */
	{
		static int split_env = -2;
		int split_acquire, flushed = 0;
		uint32_t max_pending = vk.swapchain_image_count >= 6 ? 3u : vk.swapchain_image_count >= 5 ? 2u : 1u;
		uint64_t game_reflex_id = 0;

		if (frame || (how & (PRESENT_GENERATED | PRESENT_LATER)))
		{
			game_reflex_id = (uint64_t)host_render_stream_frame_playing();
			if (!game_reflex_id)
				game_reflex_id = vk.frame + 1ull;
		}
		if (split_env < -1)
		{
			const char *asked = getenv("HALO_VULKAN_SPLIT_ACQUIRE");

			split_env = !asked || !*asked ? -1 : atoi(asked) > 0 ? 1 : 0;
		}
		split_acquire = split_env >= 0 ? split_env : (fifo || vk.swapchain_image_count < 4);
		if (later && xgpu_vulkan_framegen_pending() >= max_pending)
		{
			/* Bound unpresented swapchain images held by the presenting thread so
			WSI always keeps spare images; flush recorded GPU work first so the GPU
			never stalls while waiting for one pending present to finish. */
			if (vk.recording)
			{
				vk.reflex_frame_id = game_reflex_id;
				vk.reflex_submit_oob = 0;
				submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
				flushed = 1;
			}
			xgpu_vulkan_framegen_wait_below(max_pending);
		}
		if ((split_acquire || flushed) && vk.recording)
		{
			vk.reflex_frame_id = game_reflex_id;
			vk.reflex_submit_oob = 0;
			submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
			flushed = 1;
		}
		/* (the slot's semaphore free: the recording begun, which waits for the
		slot's last submission) */
		if (trace)
			host_load_trace("vulkan.present.slot.begin", "");
		commands = main_commands();
		if (trace)
			host_load_trace("vulkan.present.slot.end", "");
		if (flushed)
			barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
				VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
				VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
		acquired = vk.acquired[vk.serial % SLOTS];
		if (trace)
			host_load_trace("vulkan.acquire.begin", "");
		/* (in parts, never for good: a swapchain that gives no image for
		seconds is noted, and display.low_latency's thread stops waiting for its
		presents, which might be what holds it, xgpu_vulkan_pacing_silence) */
		if (fifo)
			xgpu_vulkan_pacing_display_blocking(1);
		{
			uint64_t waited = 0;
			int stall_logged = 0;
			double acquire_start = 0.0;

			for (;;)
			{
				int fg_pending = xgpu_vulkan_framegen_pending() > 0;
				uint64_t part = fg_pending ? 0ull : ACQUIRE_PART_NS;

				/* Never hold framegen.queue across a 100 ms blocking acquire while
				the presenting thread has a pending present that may need the lock
				to present and free a swapchain image. */
				xgpu_vulkan_framegen_queue_lock();
				result = xgpu_vulkan_pacing_acquire(vkAcquireNextImageKHR, vk.device, vk.swapchain, part,
					acquired, &index);
				xgpu_vulkan_framegen_queue_unlock();
				if (result != VK_TIMEOUT && result != VK_NOT_READY)
					break;
				if (fg_pending)
				{
					if (!flushed && vk.recording)
					{
						vk.reflex_frame_id = game_reflex_id;
						vk.reflex_submit_oob = 0;
						submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
						flushed = 1;
						commands = main_commands();
						barrier(commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
							VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
							VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_SHADER_READ_BIT);
						acquired = vk.acquired[vk.serial % SLOTS];
					}
					if (acquire_start == 0.0)
						acquire_start = seconds_now();
					xgpu_vulkan_framegen_wait_progress(1000000ull);
					if (!stall_logged && (seconds_now() - acquire_start) * 1e9 >= (double)ACQUIRE_STALL_NS)
					{
						stall_logged = 1;
						host_logf(HOST_LOG_WARN, "vulkan: the swapchain has given no image for %llu ms",
							(unsigned long long)(ACQUIRE_STALL_NS / 1000000ull));
						xgpu_vulkan_pacing_silence();
					}
				}
				else
				{
					waited += ACQUIRE_PART_NS;
					if (!stall_logged && waited >= ACQUIRE_STALL_NS)
					{
						stall_logged = 1;
						host_logf(HOST_LOG_WARN, "vulkan: the swapchain has given no image for %llu ms",
							(unsigned long long)(waited / 1000000ull));
						xgpu_vulkan_pacing_silence();
					}
				}
			}
		}
	}
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(0);
	if (trace)
		host_load_trace("vulkan.acquire.end", "result=%d", result);
	if (result == VK_ERROR_OUT_OF_DATE_KHR)
	{
		vk.swapchain_stale = 1;
		return 0;
	}
	if (result == VK_ERROR_SURFACE_LOST_KHR)
	{
		surface_lost("vkAcquireNextImageKHR");
		return 0;
	}
	if (!check(result, "vkAcquireNextImageKHR"))
		return 0;
	memset(&whole, 0, sizeof(whole));
	whole.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	whole.levelCount = 1;
	whole.layerCount = 1;
	if (direct_encode)
	{
		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.srcAccessMask = 0;
		transition.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_GENERAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = vk.swapchain_images[index];
		transition.subresourceRange = whole;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
			VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &transition);
		drawn = present_last_into(image, &output, format, &vk.swapchain_targets[index]);
		if (drawn == &vk.swapchain_targets[index])
		{
			commands = main_commands();
			transition.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
			transition.dstAccessMask = 0;
			transition.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
			transition.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
			vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
				VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &transition);
		}
		else
		{
			direct_encode = 0;
			if (!drawn)
				return 0;
			image = drawn;
			commands = main_commands();
		}
	}
	if (!direct_encode)
	{
		memset(&transition, 0, sizeof(transition));
		transition.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
		transition.srcAccessMask = 0;
		transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		transition.image = vk.swapchain_images[index];
		transition.subresourceRange = whole;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1,
			&transition);
		/* black about the picture: not where the picture covers the window (a
		clear is a job of its own on a tile-based GPU, of every tile, each
		frame) */
		if (!image || x || y || width != vk.swapchain_extent.width || height != vk.swapchain_extent.height)
		{
			memset(&black, 0, sizeof(black));
			black.float32[3] = 1.0f;
			vkCmdClearColorImage(commands, vk.swapchain_images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &whole);
			barrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
				VK_ACCESS_TRANSFER_WRITE_BIT);
		}
		if (image)
		{
			/* (into the picture's rectangle: the last pass's image copied 1:1) */
			memset(&blit, 0, sizeof(blit));
			blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
			blit.srcOffsets[1].x = (int32_t)image->description.width;
			blit.srcOffsets[1].y = (int32_t)image->description.height;
			blit.srcOffsets[1].z = 1;
			blit.dstOffsets[0].x = (int32_t)x;
			blit.dstOffsets[0].y = (int32_t)y;
			blit.dstOffsets[1].x = (int32_t)(x + width);
			blit.dstOffsets[1].y = (int32_t)(y + height);
			blit.dstOffsets[1].z = 1;
			image->used = vk.serial;
			image_use(image);
			/* (the last pass's image: copied pixel for pixel; else, smaller
			than it is shown: scaled up sharply, from an image of its own where
			it is not by whole multiples) */
			drawn = image;
			filter = copied ? VK_FILTER_NEAREST : present_sharp(commands, &image, &blit);
			vkCmdBlitImage(commands, image->image, VK_IMAGE_LAYOUT_GENERAL, vk.swapchain_images[index],
				VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, filter);
			/* (what draws or copies into the frame's image again, the next
			frame's, comes after this, and after its scaling up into another:
			"the transfers a pass waits for") */
			image_read_done(commands, drawn);
		}
		transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		transition.dstAccessMask = 0;
		transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
		transition.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
		vkCmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL,
			1, &transition);
	}
	if (vk.gpu_time_present)
	{
		vk.gpu_time_present = 0;
		gpu_time_end_into(main_commands());
	}
	if (frame || (how & (PRESENT_GENERATED | PRESENT_LATER)))
	{
		uint64_t reflex_id = (uint64_t)host_render_stream_frame_playing();

		if (!reflex_id)
			reflex_id = vk.frame + 1ull;
		vk.reflex_frame_id = reflex_id;
	}
	else
		vk.reflex_frame_id = 0;
	/* Both the generated present submission (which carries the frame's real
	3D/PT/DLSS-RR/DLSS-G work) and the immediate drawn blit belong to the real
	frame's RENDERSUBMIT span; out-of-band marking applies to the generated
	vkQueuePresentKHR itself. */
	vk.reflex_submit_oob = 0;
	if (trace)
		host_load_trace("vulkan.present.submit.begin", "");
	serial = submit(acquired, vk.presentable[index]);
	if (frame)
		host_render_stream_frame_ready();
	vk.reflex_submit_oob = 0;
	if (trace)
		host_load_trace("vulkan.present.submit.end", "");
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	info.waitSemaphoreCount = 1;
	info.pWaitSemaphores = &vk.presentable[index];
	info.swapchainCount = 1;
	info.pSwapchains = &vk.swapchain;
	info.pImageIndices = &index;
	/* (display.frame_generation: generated + drawn presents queued in FIFO order
	on the presenting thread without blocking the render thread; any non-FG
	present drains the queue first to preserve presentation order) */
	if (later)
	{
		int fg_flags = ((how & PRESENT_GENERATED) ? XGPU_VULKAN_FRAMEGEN_PRESENT_GENERATED : 0) |
			(fifo ? XGPU_VULKAN_FRAMEGEN_PRESENT_FIFO : 0);

		xgpu_vulkan_framegen_present_later(vkQueuePresentKHR, vk.queue, &info, serial, vk.reflex_frame_id, fg_flags);
		host_load_trace("vulkan.present.return", "result=held image=%d", image != NULL);
		return serial;
	}
	xgpu_vulkan_pacing_display_blocking(1);
	framegen_presented();
	xgpu_vulkan_pacing_display_blocking(0);
	if (trace)
		host_load_trace("vulkan.queue_present.begin", "");
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(1);
	xgpu_vulkan_framegen_queue_lock();
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
		reflex_marker(vk.swapchain, vk.reflex_frame_id, (how & PRESENT_GENERATED) ?
			VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_START_NV : VK_LATENCY_MARKER_PRESENT_START_NV);
#endif
	result = xgpu_vulkan_pacing_present(vkQueuePresentKHR, vk.queue, &info, frame, serial);
#ifdef VK_NV_low_latency2
	if (vk.low_latency2 && vk.swapchain && vk.reflex_frame_id)
		reflex_marker(vk.swapchain, vk.reflex_frame_id, (how & PRESENT_GENERATED) ?
			VK_LATENCY_MARKER_OUT_OF_BAND_PRESENT_END_NV : VK_LATENCY_MARKER_PRESENT_END_NV);
#endif
	xgpu_vulkan_framegen_queue_unlock();
	if (fifo)
		xgpu_vulkan_pacing_display_blocking(0);
	if (trace)
		host_load_trace("vulkan.queue_present.end", "result=%d", result);
	host_load_trace("vulkan.present.return", "result=%d image=%d", result, image != NULL);
	if ((how & PRESENT_GENERATED) && (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR))
		host_render_stream_frame_generated();
	if (result == VK_ERROR_SURFACE_LOST_KHR)
		surface_lost("vkQueuePresentKHR");
	else if (result == VK_ERROR_OUT_OF_DATE_KHR || (result == VK_SUBOPTIMAL_KHR && swapchain_changed()))
		vk.swapchain_stale = 1;
	else
		check(result, "vkQueuePresentKHR");
	return serial;
}

int xgpu_vulkan_loading_resources(int window)
{
	return vk.loading_image && (!window || (vk.surface && vk.swapchain));
}

void xgpu_vulkan_loading_art(void *context, const uint8_t *rgba)
{
	(void)context;
	loading_art_set(&vk.loading_art, rgba);
}

void xgpu_vulkan_loading_art_source(void *context, const uint8_t *rgba)
{
	(void)context;
	loading_art_source(&vk.loading_art, rgba);
}

void xgpu_vulkan_loading_scene(void *context, const void *data, uint32_t bytes)
{
	(void)context;
	loading_art_scene(&vk.loading_art, bytes ? data : NULL, bytes);
}

void xgpu_vulkan_loading_progress(void *context, float progress)
{
	(void)context;
	loading_art_progress(&vk.loading_art, progress);
}

void xgpu_vulkan_loading_mode(void *context, int follow_progress)
{
	(void)context;
	loading_art_follow(&vk.loading_art, follow_progress ? 1u : 0u);
}

void xgpu_vulkan_loading_caption(void *context, const unsigned char *coverage, uint32_t width, uint32_t height)
{
	(void)context;
	loading_art_caption(&vk.loading_art, coverage, width, height);
}

void xgpu_vulkan_loading_stereo(int stereo)
{
	loading_art_stereo(&vk.loading_art, stereo ? 1u : 0u);
}

int xgpu_vulkan_loading_stereo_drawn(void)
{
	return vk.loading_stereo_drawn;
}

void xgpu_vulkan_loading_eyes(const float left[3], const float right[3])
{
	loading_art_stereo_eyes(&vk.loading_art, left, right);
}

float xgpu_vulkan_loading_stereo_tangent(void)
{
	return loading_art_stereo_tangent(&vk.loading_art);
}

/* the loading frame's width for the window (its swapchain as it is shown:
turned for a turned screen), loading_art_width's */
uint32_t xgpu_vulkan_loading_frame_width(void)
{
	uint32_t width = vk.swapchain_extent.width, height = vk.swapchain_extent.height;

	if (vk.swapchain_turns && vk.rotate)
	{
		width = vk.swapchain_extent.height;
		height = vk.swapchain_extent.width;
	}
	loading_art_width(&vk.loading_art, width, height);
	return loading_art_frame_width(&vk.loading_art);
}

/* and its height: the screen's rows, where the loading screen draws its
sharp frame (loading_art_hd), else 480 */
uint32_t xgpu_vulkan_loading_frame_height(void)
{
	return loading_art_frame_height(&vk.loading_art);
}

/* the window's size as it is shown (turned for a turned screen), where the
loading screen has a caption, which is drawn at its pixels (the frame
scaled up to them under it); else 0 */
int xgpu_vulkan_loading_caption_size(uint32_t *width, uint32_t *height)
{
	*width = vk.swapchain_extent.width;
	*height = vk.swapchain_extent.height;
	if (vk.swapchain_turns && vk.rotate)
	{
		*width = vk.swapchain_extent.height;
		*height = vk.swapchain_extent.width;
	}
	return vk.loading_art.caption && *width && *height && *width <= 16384 && *height <= 16384;
}

/* The loading screen's caption drawn over the frame `pixels` (the last
render's) where it was scaled into the loading image, `width` by `height`
at x, y: at the image's pixels (loading_art_caption_shown). */
static void loading_caption_draw(const uint8_t *pixels, uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
	struct xgpu_vulkan_image_description description;
	unsigned int left, top, tile_width, tile_height;
	const uint8_t *tile = loading_art_caption_shown(&vk.loading_art, pixels, width, height, &left, &top,
		&tile_width, &tile_height);
	VkCommandBuffer commands;
	VkImageBlit blit;

	if (!tile)
		return;
	if (vk.loading_caption_image && (vk.loading_caption_image->description.width < tile_width ||
		vk.loading_caption_image->description.height < tile_height))
	{
		xgpu_vulkan_image_destroy(vk.loading_caption_image);
		vk.loading_caption_image = NULL;
	}
	if (!vk.loading_caption_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = tile_width;
		description.height = tile_height;
		description.depth_or_layers = description.levels = 1;
		vk.loading_caption_image = xgpu_vulkan_image_create(&description);
		if (!vk.loading_caption_image)
			return;
	}
	pass_end();
	xgpu_vulkan_image_upload(vk.loading_caption_image, 0, 0, 0, 0, 0, tile_width, tile_height, 1, tile,
		tile_width * 4, 0);
	commands = main_commands();
	/* (a blit of the same size: pixel for pixel, the image's channels'
	order made the loading image's) */
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[1].x = (int32_t)tile_width;
	blit.srcOffsets[1].y = (int32_t)tile_height;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = (int32_t)(x + left);
	blit.dstOffsets[0].y = (int32_t)(y + top);
	blit.dstOffsets[1].x = (int32_t)(x + left + tile_width);
	blit.dstOffsets[1].y = (int32_t)(y + top + tile_height);
	blit.dstOffsets[1].z = 1;
	vk.loading_caption_image->used = vk.loading_image->used = vk.serial;
	image_use(vk.loading_caption_image);
	image_use(vk.loading_image);
	image_written(vk.loading_image);
	vkCmdBlitImage(commands, vk.loading_caption_image->image, VK_IMAGE_LAYOUT_GENERAL, vk.loading_image->image,
		VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_NEAREST);
	image_transfer_done(commands, vk.loading_image, vk.loading_caption_image);
}

/* ---------- the loading screen's sharp frame drawn by the GPU */

/* an image of the loading screen's of a size and format: kept, or made
again (*made then 1); 0 without it */
static int loading_image_fit(struct xgpu_vulkan_image **image, uint32_t width, uint32_t height, uint8_t format,
	uint8_t usage, int *made)
{
	struct xgpu_vulkan_image_description description;

	if (*image && (*image)->description.width == width && (*image)->description.height == height &&
		(*image)->description.format == format)
		return 1;
	xgpu_vulkan_image_destroy(*image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = usage;
	description.width = width;
	description.height = height;
	description.depth_or_layers = description.levels = 1;
	*image = xgpu_vulkan_image_create(&description);
	if (made)
		*made = 1;
	return *image != NULL;
}

XGPU_VK_HIDDEN void loading_gpu_images_free(void)
{
	xgpu_vulkan_image_destroy(vk.loading_dynamic);
	xgpu_vulkan_image_destroy(vk.loading_table);
	xgpu_vulkan_image_destroy(vk.loading_still);
	xgpu_vulkan_image_destroy(vk.loading_words);
	xgpu_vulkan_image_destroy(vk.loading_source);
	xgpu_vulkan_image_destroy(vk.loading_caption_texels);
	xgpu_vulkan_image_destroy(vk.loading_frame);
	vk.loading_dynamic = vk.loading_table = vk.loading_still = vk.loading_words = vk.loading_source = NULL;
	vk.loading_caption_texels = vk.loading_frame = NULL;
	vk.loading_still_serial = vk.loading_steps = vk.loading_caption_serial = 0;
	vk.loading_table_valid = 0;
	free(vk.loading_staging);
	vk.loading_staging = NULL;
}

int xgpu_vulkan_loading_check(const uint8_t **pixels, uint32_t *width, uint32_t *height)
{
	const struct loading_art_hd *hd = &vk.loading_art.hd;

	if (!hd->check || !loading_art_hd_gpu_drawn(&vk.loading_art) || !hd->output)
		return 0;
	*pixels = hd->output;
	*width = hd->width;
	*height = hd->height;
	return 1;
}

/* a blit of an image's whole into a rectangle of another, filtered */
static void loading_blit(struct xgpu_vulkan_image *from, struct xgpu_vulkan_image *into, uint32_t x, uint32_t y,
	uint32_t width, uint32_t height)
{
	VkCommandBuffer commands;
	VkImageBlit blit;

	pass_end();
	commands = main_commands();
	memset(&blit, 0, sizeof(blit));
	blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
	blit.srcOffsets[1].x = (int32_t)from->description.width;
	blit.srcOffsets[1].y = (int32_t)from->description.height;
	blit.srcOffsets[1].z = 1;
	blit.dstOffsets[0].x = (int32_t)x;
	blit.dstOffsets[0].y = (int32_t)y;
	blit.dstOffsets[1].x = (int32_t)(x + width);
	blit.dstOffsets[1].y = (int32_t)(y + height);
	blit.dstOffsets[1].z = 1;
	from->used = into->used = vk.serial;
	image_use(from);
	image_use(into);
	image_written(into);
	vkCmdBlitImage(commands, from->image, VK_IMAGE_LAYOUT_GENERAL, into->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit,
		VK_FILTER_LINEAR);
	image_transfer_done(commands, into, from);
}

/* The sharp frame (the last render left it to the GPU) drawn into the
loading image, width by height: its textures brought up to date (the
table once, the still layers once a load, the trail at each step), the
frame drawn (into the image where it is the frame's size and has no
caption, else into a frame of its own, scaled into the image as the
processor's frame is), the caption over it at the image's pixels. 0 if it
cannot be. */
static int loading_gpu_draw(uint32_t width, uint32_t height)
{
	struct loading_art *art = &vk.loading_art;
	struct loading_art_hd *hd = &art->hd;
	struct xgpu_vulkan_image *images[4], *target;
	float uniforms[5][4];
	int32_t rectangle[4];
	uint32_t frame_width = hd->width, frame_height = hd->height, fit_width, fit_height, x, y;
	int made = 0, framed;

	if (!loading_image_fit(&vk.loading_table, LOADING_ART_GPU_TABLE_WIDTH, LOADING_ART_GPU_TABLE_HEIGHT,
		XGPU_VULKAN_FORMAT_RGBA8, XGPU_VULKAN_USAGE_SAMPLED, &made))
		return 0;
	if (made || !vk.loading_table_valid)
	{
		static uint8_t table[LOADING_ART_GPU_TABLE_WIDTH * LOADING_ART_GPU_TABLE_HEIGHT * 4];

		loading_art_hd_table(art, table);
		pass_end();
		xgpu_vulkan_image_upload(vk.loading_table, 0, 0, 0, 0, 0, LOADING_ART_GPU_TABLE_WIDTH,
			LOADING_ART_GPU_TABLE_HEIGHT, 1, table, LOADING_ART_GPU_TABLE_WIDTH * 4, 0);
		vk.loading_table_valid = 1;
	}
	/* (the still layers: the scene's packed, or the picture resampled) */
	made = 0;
	if (!loading_image_fit(&vk.loading_still, frame_width, frame_height, XGPU_VULKAN_FORMAT_RGBA8,
		XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET, &made))
		return 0;
	if (made)
		vk.loading_still_serial = 0;
	if (vk.loading_still_serial != hd->serial)
	{
		unsigned int left, top, right, bottom;
		const uint8_t *words = loading_art_hd_words(art, &left, &top, &right, &bottom);

		if (hd->packed_ready)
		{
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_still, 0, 0, 0, 0, 0, frame_width, frame_height, 1, hd->packed,
				frame_width * 4, 0);
			loading_art_hd_packed_done(art);
		}
		else if (hd->picture)
		{
			const uint8_t *picture = art->source ? art->source : art->picture;
			uint32_t picture_width = art->source ? LOADING_ART_SOURCE_WIDTH : LOADING_ART_WIDTH;
			uint32_t picture_height = art->source ? LOADING_ART_SOURCE_HEIGHT : LOADING_ART_HEIGHT;
			float picture_uniforms[5][4];

			if (!loading_image_fit(&vk.loading_source, picture_width, picture_height, XGPU_VULKAN_FORMAT_RGBA8,
				XGPU_VULKAN_USAGE_SAMPLED, NULL))
				return 0;
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_source, 0, 0, 0, 0, 0, picture_width, picture_height, 1, picture,
				picture_width * 4, 0);
			memset(picture_uniforms, 0, sizeof(picture_uniforms));
			loading_art_hd_picture_uniforms(art, picture_width, picture_height, picture_uniforms);
			images[0] = vk.loading_source;
			images[1] = images[2] = images[3] = NULL;
			rectangle[0] = rectangle[1] = 0;
			rectangle[2] = (int32_t)frame_width;
			rectangle[3] = (int32_t)frame_height;
			xgpu_vulkan_post_loading(XGPU_VULKAN_POST_LOADING_PICTURE, vk.loading_still, rectangle, images,
				picture_uniforms);
			pass_end();
		}
		else
			return 0;
		if (words)
		{
			if (!loading_image_fit(&vk.loading_words, right - left, bottom - top, XGPU_VULKAN_FORMAT_RGBA8,
				XGPU_VULKAN_USAGE_SAMPLED, NULL))
				return 0;
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_words, 0, 0, 0, 0, 0, right - left, bottom - top, 1, words,
				(right - left) * 4, 0);
		}
		vk.loading_still_serial = hd->serial;
	}
	/* (the trail and glint, at each step) */
	made = 0;
	if (!loading_image_fit(&vk.loading_dynamic, art->width, LOADING_ART_GPU_DYNAMIC_ROWS, XGPU_VULKAN_FORMAT_RGBA8,
		XGPU_VULKAN_USAGE_SAMPLED, &made))
		return 0;
	if (made || vk.loading_steps != hd->steps)
	{
		if (!vk.loading_staging)
			vk.loading_staging = malloc((size_t)LOADING_ART_FRAME_MAXIMUM_WIDTH * LOADING_ART_GPU_DYNAMIC_ROWS * 4);
		if (!vk.loading_staging)
			return 0;
		loading_art_hd_dynamic(art, vk.loading_staging);
		pass_end();
		xgpu_vulkan_image_upload(vk.loading_dynamic, 0, 0, 0, 0, 0, art->width, LOADING_ART_GPU_DYNAMIC_ROWS, 1,
			vk.loading_staging, art->width * 4, 0);
		vk.loading_steps = hd->steps;
	}
	/* (the frame: into the image, or a frame of its own) */
	framed = art->caption || width != frame_width || height != frame_height;
	target = vk.loading_image;
	if (framed)
	{
		if (!loading_image_fit(&vk.loading_frame, frame_width, frame_height, XGPU_VULKAN_FORMAT_BGRA8,
			XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET, NULL))
			return 0;
		target = vk.loading_frame;
	}
	loading_art_hd_uniforms(art, uniforms);
	images[0] = vk.loading_dynamic;
	images[1] = vk.loading_still;
	images[2] = vk.loading_table;
	images[3] = vk.loading_words ? vk.loading_words : vk.loading_table;
	rectangle[0] = rectangle[1] = 0;
	rectangle[2] = (int32_t)frame_width;
	rectangle[3] = (int32_t)frame_height;
	pass_end();
	xgpu_vulkan_post_loading(XGPU_VULKAN_POST_LOADING, target, rectangle, images, uniforms);
	pass_end();
	if (!framed)
		return 1;
	/* (scaled into the image, filling it as the processor's frame does) */
	fit_width = width;
	fit_height = (uint32_t)((uint64_t)width * frame_height / frame_width);
	if (fit_height > height)
	{
		fit_height = height;
		fit_width = (uint32_t)((uint64_t)height * frame_width / frame_height);
	}
	fit_width = fit_width ? fit_width : 1;
	fit_height = fit_height ? fit_height : 1;
	x = (width - fit_width) / 2;
	y = (height - fit_height) / 2;
	loading_blit(vk.loading_frame, vk.loading_image, x, y, fit_width, fit_height);
	/* (the caption over it, at the image's pixels) */
	{
		unsigned int left, top, tile_width, tile_height, serial = 0;
		const uint8_t *tile = loading_art_caption_gpu(art, fit_width, fit_height, &left, &top, &tile_width,
			&tile_height, &serial, uniforms);

		if (!tile)
			return 1;
		made = 0;
		if (!loading_image_fit(&vk.loading_caption_texels, tile_width, tile_height, XGPU_VULKAN_FORMAT_RGBA8,
			XGPU_VULKAN_USAGE_SAMPLED, &made))
			return 1;
		if (made || serial != vk.loading_caption_serial)
		{
			pass_end();
			xgpu_vulkan_image_upload(vk.loading_caption_texels, 0, 0, 0, 0, 0, tile_width, tile_height, 1, tile,
				tile_width * 4, 0);
			vk.loading_caption_serial = serial;
		}
		uniforms[4][0] = (float)x;
		uniforms[4][1] = (float)y;
		images[0] = vk.loading_dynamic;
		images[1] = vk.loading_frame;
		images[2] = vk.loading_table;
		images[3] = vk.loading_caption_texels;
		rectangle[0] = (int32_t)(x + left);
		rectangle[1] = (int32_t)(y + top);
		rectangle[2] = (int32_t)(x + left + tile_width);
		rectangle[3] = (int32_t)(y + top + tile_height);
		xgpu_vulkan_post_loading(XGPU_VULKAN_POST_LOADING_CAPTION, vk.loading_image, rectangle, images, uniforms);
		pass_end();
	}
	return 1;
}

struct xgpu_vulkan_image *xgpu_vulkan_loading_draw(const struct loading_presentation_frame *frame,
	uint32_t width, uint32_t height, uint32_t format)
{
	static const float background[4] = { LOADING_PRESENTATION_RED, LOADING_PRESENTATION_GREEN,
		LOADING_PRESENTATION_BLUE, 1.0f };
	static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	struct xgpu_vulkan_image_description description;
	struct xgpu_vulkan_image *color = vk.color, *depth = vk.depth;
	uint32_t layer = vk.layer, views = vk.views, index;
	int test_active = vk.test_active;
	int32_t rectangle[1][4];
	const uint8_t *pixels;
	uint32_t art_width, art_height;
	int stereo, gpu;

	vk.loading_stereo_drawn = 0;
	if (!frame || !frame->active)
	{
		xgpu_vulkan_image_destroy(vk.loading_image);
		vk.loading_image = NULL;
		return NULL;
	}
	if (!width || !height || (format != XGPU_VULKAN_FORMAT_BGRA8 && format != XGPU_VULKAN_FORMAT_RGBA8))
		return NULL;
	if (vk.loading_image && (vk.loading_image->description.width != width ||
		vk.loading_image->description.height != height || vk.loading_image->description.format != format))
	{
		xgpu_vulkan_image_destroy(vk.loading_image);
		vk.loading_image = NULL;
	}
	if (!vk.loading_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = (uint8_t)format;
		description.usage = XGPU_VULKAN_USAGE_TARGET | XGPU_VULKAN_USAGE_SAMPLED;
		description.width = width;
		description.height = height;
		description.depth_or_layers = description.levels = 1;
		vk.loading_image = xgpu_vulkan_image_create(&description);
		if (!vk.loading_image)
			return NULL;
	}
	pixels = loading_art_render(&vk.loading_art, frame);
	/* (the sharp frame the GPU's: drawn below, with no picture uploaded) */
	gpu = pixels && loading_art_hd_gpu_drawn(&vk.loading_art);
	if (gpu)
	{
		xgpu_vulkan_image_destroy(vk.loading_art_image);
		vk.loading_art_image = NULL;
	}
	/* (the picture's size: the sharp frame's, or the 480 rows') */
	art_width = loading_art_output_width(&vk.loading_art);
	art_height = loading_art_output_height(&vk.loading_art);
	/* (VR's stereo pair side by side, where the image holds them) */
	stereo = pixels && loading_art_stereo_drawn(&vk.loading_art) &&
		width >= 2 * LOADING_PRESENTATION_VR_EYE_WIDTH && height >= LOADING_PRESENTATION_VR_EYE_HEIGHT;
	if (!gpu && pixels && vk.loading_art_image && (vk.loading_art_image->description.width < art_width ||
		vk.loading_art_image->description.height < art_height))
	{
		xgpu_vulkan_image_destroy(vk.loading_art_image);
		vk.loading_art_image = NULL;
	}
	if (pixels && !gpu && !vk.loading_art_image)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA8;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = 2 * LOADING_ART_FRAME_WIDTH > LOADING_ART_FRAME_MAXIMUM_WIDTH ? 2 * LOADING_ART_FRAME_WIDTH :
			LOADING_ART_FRAME_MAXIMUM_WIDTH;
		description.height = LOADING_ART_FRAME_HEIGHT;
		if (description.width < art_width)
			description.width = art_width;
		if (description.height < art_height)
			description.height = art_height;
		description.depth_or_layers = description.levels = 1;
		vk.loading_art_image = xgpu_vulkan_image_create(&description);
	}
	if (!vk.loading_art_image && !gpu)
		pixels = NULL;
	/* A loading pass must not contribute samples or advance the game's
	visibility frame. Ending and restoring the target also restores the
	next draw's render-pass state; no pipeline or guest buffer is needed. */
	pass_end();
	vk.test_active = 0;
	xgpu_vulkan_set_targets(vk.loading_image, NULL, 0);
	rectangle[0][0] = rectangle[0][1] = 0;
	rectangle[0][2] = (int32_t)width;
	rectangle[0][3] = (int32_t)height;
	xgpu_vulkan_clear(rectangle, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS,
		pixels ? black : background, 0.0f, 0);
	if (gpu && !loading_gpu_draw(width, height))
	{
		/* (it cannot be: the processor draws it from the next frame on) */
		host_logf(HOST_LOG_WARN, "vulkan: the loading screen's sharp frame cannot be drawn on the GPU: "
			"the processor draws it");
		loading_gpu_images_free();
		loading_art_gpu(&vk.loading_art, 0);
	}
	else if (gpu)
		;
	else if (pixels)
	{
		VkCommandBuffer commands;
		VkImageBlit blit;
		uint32_t fit_width = width;
		uint32_t fit_height = (uint32_t)((uint64_t)width * art_height / art_width);
		uint32_t x, y;

		if (fit_height > height)
		{
			fit_height = height;
			fit_width = (uint32_t)((uint64_t)height * art_width / art_height);
		}
		if (!fit_width)
			fit_width = 1;
		if (!fit_height)
			fit_height = 1;
		x = (width - fit_width) / 2;
		y = (height - fit_height) / 2;
		if (stereo)
		{
			/* each eye's picture as it is, at the image's top left */
			x = y = 0;
			fit_width = 2 * LOADING_ART_FRAME_WIDTH;
			fit_height = LOADING_ART_FRAME_HEIGHT;
		}
		pass_end();
		xgpu_vulkan_image_upload(vk.loading_art_image, 0, 0, 0, 0, 0,
			art_width, art_height, 1, pixels, art_width * 4, 0);
		if (stereo)
			xgpu_vulkan_image_upload(vk.loading_art_image, 0, 0, LOADING_ART_FRAME_WIDTH, 0, 0,
				LOADING_ART_FRAME_WIDTH, LOADING_ART_FRAME_HEIGHT, 1, vk.loading_art.output_right,
				LOADING_ART_FRAME_WIDTH * 4, 0);
		commands = main_commands();
		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.layerCount = blit.dstSubresource.layerCount = 1;
		blit.srcOffsets[1].x = stereo ? 2 * LOADING_ART_FRAME_WIDTH : (int32_t)art_width;
		blit.srcOffsets[1].y = stereo ? LOADING_ART_FRAME_HEIGHT : (int32_t)art_height;
		blit.srcOffsets[1].z = 1;
		blit.dstOffsets[0].x = (int32_t)x;
		blit.dstOffsets[0].y = (int32_t)y;
		blit.dstOffsets[1].x = (int32_t)(x + fit_width);
		blit.dstOffsets[1].y = (int32_t)(y + fit_height);
		blit.dstOffsets[1].z = 1;
		vk.loading_art_image->used = vk.loading_image->used = vk.serial;
		image_use(vk.loading_art_image);
		image_use(vk.loading_image);
		image_written(vk.loading_image);
		vkCmdBlitImage(commands, vk.loading_art_image->image, VK_IMAGE_LAYOUT_GENERAL,
			vk.loading_image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
		image_transfer_done(commands, vk.loading_image, vk.loading_art_image);
		vk.loading_stereo_drawn = stereo;
		/* (the caption over it, at the image's pixels: the frame under it
		as the blit scaled it) */
		if (!stereo)
			loading_caption_draw(pixels, x, y, fit_width, fit_height);
	}
	else
	{
		for (index = 0; index < frame->count && index < LOADING_PRESENTATION_RECTS; index++)
		{
			const struct loading_presentation_rect *source = &frame->rectangles[index];

			rectangle[0][0] = (int32_t)((int64_t)source->x * width / LOADING_PRESENTATION_WIDTH);
			rectangle[0][1] = (int32_t)((int64_t)source->y * height / LOADING_PRESENTATION_HEIGHT);
			rectangle[0][2] = (int32_t)((int64_t)source->width * width / LOADING_PRESENTATION_WIDTH);
			rectangle[0][3] = (int32_t)((int64_t)source->height * height / LOADING_PRESENTATION_HEIGHT);
			xgpu_vulkan_clear(rectangle, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, source->color, 0.0f, 0);
		}
	}
	pass_end();
	vk.test_active = test_active;
	xgpu_vulkan_set_target_views(color, depth, layer, views);
	return vk.loading_image;
}

void xgpu_vulkan_loading_present(struct xgpu_vulkan_image *image)
{
	pass_end();
	if (!present(image, 0, 0))
		xgpu_vulkan_fence();
	completed_serial();
	garbage_collect();
}

/* display.low_latency: the game paced by the display, or not, from this
frame on (xgpu_vulkan_pacing.c); the swapchain made again for its images */
static void frame_pacing_update(void)
{
	int fifo, paced, reflex_fg = 0;

	window_changes();
#ifdef VK_NV_low_latency2
	reflex_fg = xgpu_vulkan_framegen_active() && vk.low_latency2 && vkSetLatencySleepModeNV && vk.swapchain;
#endif
	/* (FIFO: vsync's, or the only mode a surface has; when DLSS Frame
	Generation + Reflex are active, Reflex's vkLatencySleepNV paces the game
	alone so software display_wait() never double-sleeps beside it) */
	fifo = !reflex_fg && (vk.swapchain ? vk.present_mode == VK_PRESENT_MODE_FIFO_KHR : vk.interval > 0);
	paced = xgpu_vulkan_pacing_mode((int)__atomic_load_n(&vk.low_latency, __ATOMIC_ACQUIRE), vk.interval, fifo,
		vk.frame % 120 ? 0 : host_vulkan_display_period());
	if ((!paced != !vk.paced || (paced == XGPU_VULKAN_PACING_VARIABLE) != (vk.paced == XGPU_VULKAN_PACING_VARIABLE)) &&
		vk.swapchain && vk.interval <= 1)
		vk.swapchain_stale = 1;
	vk.paced = paced;
	reflex_mode_update(0);
}

/* the frames ahead of the GPU bounded (xgpu_vulkan_pacing_frames_ahead):
where the window's presents queue for the display (FIFO) and the display
says nothing of them (or not yet), the game starts a frame only once the
frame before is done on the GPU (issue #274: NVIDIA's Windows driver queued
five refreshes of them); the guest's own bound else (mailbox and immediate
replace or tear, and the headset paces the VR mode). With a display that
says nothing of its presents, on gamescope's headless 60 Hz, the press
reached the screen in 57 ms, against 96 ms unbounded (68 ms with one frame
more allowed).

Paced or bounded by the display (vk.paced: its present wait answers), at
most one frame waits for it already (host_render_stream.c's display_wait),
and the game starts a frame while the frame before is still on the GPU, no
more than that one. Held for the GPU there too, the game, the render thread
and the GPU took turns: each frame's time was the sum of theirs, not the
longest of them, and a frame limit the work fits in by far was not held
(VRR at 138 Hz, 4K: about 3.5 ms of the game's, 2 of the render thread's
and 3 of the GPU's held the 135 frames a second VRR allows to about 105) */
static void frames_ahead_update(int present_window)
{
	/* (HALO_VULKAN_FRAMES_AHEAD: 1, with FIFO one frame before still on the
	GPU, paced by the display or not; 0, none, paced or not; unset, as
	above) */
	static int fifo_ahead = -2;
	int ahead;

	if (fifo_ahead < -1)
	{
		const char *asked = getenv("HALO_VULKAN_FRAMES_AHEAD");

		fifo_ahead = !asked || !*asked ? -1 : atoi(asked) > 0 ? 1 : 0;
	}
	ahead = present_window && vk.swapchain && vk.present_mode == VK_PRESENT_MODE_FIFO_KHR ?
		(fifo_ahead >= 0 ? fifo_ahead : (vk.paced || vk.reflex_mode > 0) ? 1 : 0) : -1;
	if (ahead + 2 == vk.frames_ahead)
		return;
	vk.frames_ahead = ahead + 2;
	xgpu_vulkan_pacing_frames_ahead(ahead);
	host_logf(HOST_LOG_INFO, "vulkan: the game's frames %s", !ahead ?
		"start once the frame before is done on the GPU (FIFO)" : ahead > 0 ?
		"start with at most one frame before still on the GPU (FIFO)" :
		"ahead of the GPU as the stream allows");
}

/* the frame drawn shown (frame_end's): with display.frame_generation, the
frame generated before it first (recorded now), then it, held for the
presenting thread (xgpu_vulkan_framegen.h); its submission's number, 0 if
nothing was presented */
/* (display.frame_generation of a display.hdr frame) image through the
frame's last pass as present draws it (its encoding: HDR10's PQ, or an SDR
display's curve; at the picture's size in the window), into the pass's
own image, or image itself where the pass changes nothing; NULL where it
cannot be: no swapchain yet, or scRGB's (linear light, not the
display-ready signal NVIDIA's DLSS-FG Programming Guide's "HDR" asks for) */
static struct xgpu_vulkan_image *frame_encoded(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_output output;
	uint32_t x, y, width, height;
	uint8_t format;

	if (!image || !vk.swapchain || vk.swapchain_stale || vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB)
		return NULL;
	present_rectangle(image, 0, &x, &y, &width, &height);
	if (!width || !height)
		return NULL;
	if (!vk.encode || !present_output(image, width, height, &output, &format))
		return image->description.width == width && image->description.height == height ? image : NULL;
	return present_last(image, &output, format);
}

static uint64_t frame_present(struct xgpu_vulkan_image *image)
{
	struct xgpu_vulkan_image *generated = NULL, *drawn = image;
	uint64_t serial, again;
	int active = xgpu_vulkan_framegen_active();

	/* (the swapchain's images, one more with it: made again as it comes
	and goes; also switch scRGB -> HDR10 PQ when Frame Generation turns on) */
	if ((active != vk.framegen_images ||
		(active && vk.hdr_output == XGPU_HDR_OUTPUT_SCRGB && (vk.surface_hdr & (1u << XGPU_HDR_OUTPUT_PQ)))) &&
		vk.swapchain)
		vk.swapchain_stale = 1;
	/* (not with battery saver's frames shown for several refreshes, nor a
	turned window's) */
	if (active && vk.interval <= 1 && !(vk.swapchain_turns && vk.rotate))
	{
		struct xgpu_hdr_frame frame;

		xgpu_vulkan_hdr_frame(&frame);
		generated = xgpu_vulkan_framegen_generate(image, frame.output != XGPU_HDR_OUTPUT_SDR ||
			(image && xgpu_vulkan_image_description(image)->format == XGPU_VULKAN_FORMAT_RGBA16F), frame_encoded,
			&drawn);
	}
	else
		(void)xgpu_vulkan_framegen_generate(NULL, 0, NULL, NULL);
	if (!generated)
		return present(image, 1, 0);
	/* (an HDR frame's: both encoded already, the generated one from the
	encoded frames. Queue both generated and drawn presents asynchronously onto
	the presenting thread whenever software display pacing is not counting frames
	synchronously on the render thread, so the render thread never stalls for
	half a frame interval waiting on the previous drawn present.) */
	serial = present(generated, 1, PRESENT_GENERATED |
		(!xgpu_vulkan_pacing_active() ? PRESENT_LATER : 0) |
		(drawn != image ? PRESENT_ENCODED : 0));
	if (!serial)
		return 0;
	xgpu_vulkan_framegen_generated(serial);
	again = present(drawn, 0, PRESENT_LATER | (drawn != image ? PRESENT_ENCODED : 0));
	return again ? again : serial;
}

void xgpu_vulkan_frame_end(struct xgpu_vulkan_image *image, int present_window)
{
	uint64_t serial;
	int gpu_time_armed = vk.gpu_time_armed, repeat;

	/* VR arms its next interval before this frame's visibility maintenance.
	Keep that arm for real rendering after the next runtime frame wait. */
	vk.gpu_time_armed = 0;
	/* (the frame's GPU time to the end of its first present's submission:
	its last pass, encoding, frame generation and blit inside it; a held or
	repeated present's blit of the same frame not) */
	vk.gpu_time_present = vk.frame_timing && vk.gpu_time_active;
	draw_times_frame_end();
	if (vk.queries && vk.queries->counter_count)
		barrier(main_commands(), VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
	frame_pacing_update();
	frames_ahead_update(present_window);
	/* (the frame's last work, its tests' queries with it: the present's
	submission, or one of its own; with discards, its last passes' stores
	chosen as the frame's) */
	vk.frame_ending = vk.deferred;
	serial = present_window ? frame_present(image) : 0;
	if (!present_window)
		(void)xgpu_vulkan_framegen_generate(NULL, 0, NULL, NULL);
	if (!serial)
		xgpu_vulkan_pacing_unshown();
	/* (a swap interval of more than one, battery saver's: the frame
	presented again for each refresh after its first, FIFO showing one a
	refresh, so that it stays on screen as long as every other; the render
	thread, and so the game, waits for the display meanwhile) */
	for (repeat = 1; serial && repeat < vk.interval && vk.present_mode == VK_PRESENT_MODE_FIFO_KHR; repeat++)
	{
		uint64_t again = present(image, 0, 0);

		if (!again)
			break;
		serial = again;
	}
	if (!serial)
	{
		recording_begin();
		/* (nothing presented: the interval ended in this submission) */
		if (vk.gpu_time_present)
			gpu_time_end_into(main_commands());
		serial = submit(VK_NULL_HANDLE, VK_NULL_HANDLE);
	}
	/* (a present that never submitted, its interval left open: given up,
	never ended in a later frame's work) */
	if (vk.gpu_time_present && vk.gpu_time_active)
	{
		vk.gpu_times[vk.gpu_time_current].used = 0;
		vk.gpu_time_active = 0;
	}
	vk.gpu_time_present = 0;
	vk.frame_ending = 0;
	vk.reflex_frame_id = 0;
	vk.reflex_submit_oob = 0;
	draw_times_serial(serial);
	/* (after the present: its submission plays the frame's last passes) */
	pass_times_frame_end();
	timing_frame_end();
	kt_frame_end(serial);
	pass_times_serial(serial);
	if (vk.queries)
	{
		vk.queries->serial = serial;
		vk.queries = NULL;
	}
	/* (frame k - 2's counts, at frame k's end: non-blocking so slow frames
	never stall RENDER; queries_current waits only if all QUERY_FRAMES slots
	are occupied) */
	if (vk.frame >= 2)
		queries_publish(vk.frame - 2, 0);
	vk.frame++;
	vk.statistics.frames++;
	completed_serial();
	draw_times_collect();
	pass_times_collect();
	kt_collect();
	garbage_collect();
	vk.gpu_time_armed = gpu_time_armed;
	if (vk.frame_timing)
	{
		double milliseconds, now = seconds_now();
		uint32_t tag;

		/* (each frame's own, under its tag: two at once where one was read
		late, none where none was done) */
		while (xgpu_vulkan_gpu_time_read_tagged(&milliseconds, &tag))
		{
			vk.statistics.gpu_milliseconds += milliseconds;
			vk.statistics.gpu_frames++;
			vk.gpu_nanoseconds += (uint64_t)(milliseconds * 1e6);
			if (tag && vk.gpu_frame_listener)
				vk.gpu_frame_listener(tag, (uint64_t)(milliseconds * 1e6));
		}
		if (vk.frame_ended > 0.0)
		{
			vk.statistics.frame_seconds += now - vk.frame_ended;
			vk.statistics.frames_timed++;
		}
		vk.frame_ended = now;
		/* (from the next frame's first work) */
		xgpu_vulkan_gpu_time_begin();
	}
}

uint64_t xgpu_vulkan_gpu_nanoseconds(int *measured)
{
	*measured = vk.frame_timing && vk.capabilities.gpu_timestamps && !vk.gpu_time_failed;
	return vk.gpu_nanoseconds;
}

void xgpu_vulkan_statistics_peek(struct xgpu_vulkan_statistics *statistics)
{
	*statistics = vk.statistics;
}

void xgpu_vulkan_statistics(struct xgpu_vulkan_statistics *statistics)
{
	*statistics = vk.statistics;
	memset(&vk.statistics, 0, sizeof(vk.statistics));
}

void xgpu_vulkan_capabilities(struct xgpu_vulkan_capabilities *capabilities)
{
	*capabilities = vk.capabilities;
}

