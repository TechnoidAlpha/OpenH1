#include "harness.h"

/* rasterizer_ping_outline_begin and _end (rasterizer/xbox/rasterizer_xbox_
shadows.c) on a fake device's render states: what the outline's passes change
is given back at its end as its begin found it, the fog among them, which the
game sets once (_rasterizer_initialize) and never again */
#define NUMBEROF(array) (sizeof(array) / sizeof(array[0]))
typedef unsigned long DWORD;
typedef enum
{
	D3DRS_FOGENABLE, D3DRS_ALPHATESTENABLE, D3DRS_ZWRITEENABLE, D3DRS_ZBIAS, D3DRS_ZENABLE, D3DRS_ZFUNC,
	D3DRS_COLORWRITEENABLE, D3DRS_ALPHABLENDENABLE, D3DRS_SRCBLEND, D3DRS_DESTBLEND, D3DRS_CULLMODE,
	D3DRS_STENCILENABLE, D3DRS_STENCILFAIL, D3DRS_STENCILZFAIL, D3DRS_STENCILPASS, D3DRS_STENCILREF,
	D3DRS_STENCILMASK, D3DRS_STENCILWRITEMASK, D3DRS_COUNT
} D3DRENDERSTATETYPE;
enum { D3DSTENCILOP_KEEP = 1, D3DSTENCILOP_REPLACE = 3 };
#define PING_OUTLINE_STENCIL_BIT 0x80
static DWORD render_states[D3DRS_COUNT];
static void *global_d3d_device;
#define IDirect3DDevice8_SetRenderState(device, state, value) (render_states[(state)] = (DWORD)(value))
#define IDirect3DDevice8_GetRenderState(device, state, value) (*(value) = render_states[(state)])

enum { _rasterizer_target_render_primary = 1 };
static struct { short rasterizer_target; } global_window_parameters = { _rasterizer_target_render_primary };
static struct { boolean draw_environment_shadows; } rasterizer_debug_options = { TRUE };
static boolean shadow_fingerprinting;
static short stencil_mode = 2, stencil_restored = NONE;
static short rasterizer_get_stencil_mode(void) { return stencil_mode; }
static void rasterizer_stencil_mode_restore(short mode) { stencil_restored = mode; }

#include "config.inc"
#include "under_test.inc"

int main(int argc, char **argv)
{
	const char *case_name = argv[1];
	DWORD before[D3DRS_COUNT];
	int state;

	/* the game's states as a frame leaves them before the outline */
	for (state = 0; state < D3DRS_COUNT; state++)
		render_states[state] = 100 + state;
	render_states[D3DRS_FOGENABLE] = TRUE;
	memcpy(before, render_states, sizeof(before));
	CASE("fog")
	{
		/* the outline's begin turns the fog off for its passes; its end gives
		it back */
		CHECK(rasterizer_ping_outline_begin(), "the outline begun");
		CHECK(render_states[D3DRS_FOGENABLE] == FALSE, "its passes unfogged");
		rasterizer_ping_outline_end();
		CHECK(render_states[D3DRS_FOGENABLE] == TRUE, "the fog given back: %lu",
			(unsigned long)render_states[D3DRS_FOGENABLE]);
	}
	CASE("passes")
	{
		/* whatever the passes set of the states they change, each is as the
		begin found it after the end, and the stencil's mode too */
		CHECK(rasterizer_ping_outline_begin(), "the outline begun");
		for (state = D3DRS_FOGENABLE; state <= D3DRS_CULLMODE; state++)
			render_states[state] = 7;
		rasterizer_ping_outline_end();
		for (state = D3DRS_FOGENABLE; state <= D3DRS_CULLMODE; state++)
			CHECK(render_states[state] == before[state], "state %d given back: %lu, not %lu", state,
				(unsigned long)render_states[state], (unsigned long)before[state]);
		CHECK(stencil_restored == 2, "the stencil's mode given back");
	}
	return 0;
}
