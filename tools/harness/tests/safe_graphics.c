#include "harness.h"

#include <string.h>

#include "under_test.inc"

int main(int argc, char **argv)
{
	char const *case_name;
	char text[32], tiny[5];
	int index, other;
	struct safe_graphics_setting const *setting;
	struct safe_graphics_start start;
	struct safe_graphics_plan plan;
	case_name = argc > 1 ? argv[1] : "";

	CASE("table")
	{
		char const *names[] = { "display.mode", "display.window_size", "display.window_scale", "display.resolution", "display.resolution_scaling", "display.supersampling", "display.dynamic_resolution", "display.hdr", "display.temporal_aa", "display.anti_aliasing", "display.max_fps" };
		char const *values[] = { "windowed", "", "2", "native", "native", "1.0", "false", "off", "off", "off", "60" };
		CHECK(safe_graphics_count() == 11, "count %d", safe_graphics_count());
		for (index = 0; index < safe_graphics_count(); ++index) {
			setting = safe_graphics_setting(index);
			CHECK(setting && !strcmp(setting->name, names[index]) && !strcmp(setting->value, values[index]), "row %d", index);
			for (other = 0; other < index; ++other) CHECK(strcmp(setting->name, safe_graphics_setting(other)->name), "duplicate %s", setting->name);
		}
		CHECK(!safe_graphics_setting(-1) && !safe_graphics_setting(11), "out of range");
	}
	CASE("lost")
	{
		CHECK(safe_graphics_device_lost("vulkan: the device was lost") && safe_graphics_device_lost("vk_error_device_lost") && safe_graphics_device_lost("DEVICE REMOVED"), "phrases");
		CHECK(!safe_graphics_device_lost(NULL) && !safe_graphics_device_lost("segmentation fault"), "not a lost device");
	}
	CASE("shader_driver")
	{
		CHECK(safe_graphics_shader_driver_crash("frame 0: nvgpucomp64.dll+0x315a411"), "nvgpucomp");
		CHECK(safe_graphics_shader_driver_crash("frame 14: NVOGLV64.DLL+0x7b725"), "nvoglv");
		CHECK(safe_graphics_shader_driver_crash("frame 0: amdvlk64.dll+0x21c4be2"), "amdvlk");
		CHECK(safe_graphics_shader_driver_crash("frame 0: igvk64.dll+0x1234"), "igvk");
		CHECK(safe_graphics_shader_driver_crash("vulkan: VK_ERROR_DEVICE_LOST"), "device lost");
		CHECK(!safe_graphics_shader_driver_crash(NULL) && !safe_graphics_shader_driver_crash("exception c0000005 in halo.exe+0x1234"), "ordinary crash");
	}
	CASE("state")
	{
		CHECK(safe_graphics_state_read(NULL) == SAFE_GRAPHICS_NONE && safe_graphics_state_read("") == SAFE_GRAPHICS_NONE, "empty");
		CHECK(safe_graphics_state_read("safe graphics: session\r\n") == SAFE_GRAPHICS_SESSION && safe_graphics_state_read(" safe graphics: ask  ") == SAFE_GRAPHICS_ASK, "read");
		CHECK(safe_graphics_state_read("safe graphics: session later") == SAFE_GRAPHICS_NONE, "junk");
		CHECK(safe_graphics_state_text(SAFE_GRAPHICS_SESSION, text, sizeof(text)) && !strcmp(text, "safe graphics: session\n"), "session text");
		CHECK(safe_graphics_state_text(SAFE_GRAPHICS_ASK, text, sizeof(text)) && !strcmp(text, "safe graphics: ask\n"), "ask text");
		memset(tiny, 'X', sizeof(tiny));
		CHECK(!safe_graphics_state_text(SAFE_GRAPHICS_SESSION, tiny, sizeof(tiny)) && !strcmp(tiny, "safe"), "small text %s", tiny);
		memset(tiny, 'X', sizeof(tiny));
		safe_graphics_state_text(SAFE_GRAPHICS_NONE, tiny, 0);
		CHECK(tiny[0] == 'X', "zero writes nothing");
	}
	CASE("offer")
	{
		CHECK(!safe_graphics_offer(" OFF ") && safe_graphics_offer(NULL) && safe_graphics_offer("") && safe_graphics_offer("unknown"), "offer");
	}
	CASE("decide")
	{
		start.crashed = 1; start.record = "VK_ERROR_DEVICE_LOST"; start.state = SAFE_GRAPHICS_NONE; start.offer = 1; safe_graphics_decide(&start, &plan);
		CHECK(plan.apply && !plan.ask && plan.state == SAFE_GRAPHICS_SESSION && plan.reason == SAFE_GRAPHICS_LOST, "lost");
		start.record = "ordinary crash"; start.state = SAFE_GRAPHICS_SESSION; safe_graphics_decide(&start, &plan);
		CHECK(plan.apply && !plan.ask && plan.state == SAFE_GRAPHICS_SESSION && plan.reason == SAFE_GRAPHICS_AGAIN, "again");
		start.crashed = 0; start.state = SAFE_GRAPHICS_SESSION; safe_graphics_decide(&start, &plan);
		CHECK(plan.apply && plan.ask && plan.state == SAFE_GRAPHICS_ASK && plan.reason == SAFE_GRAPHICS_DUE, "due");
		start.state = SAFE_GRAPHICS_ASK; safe_graphics_decide(&start, &plan);
		CHECK(plan.apply && plan.ask && plan.state == SAFE_GRAPHICS_ASK && plan.reason == SAFE_GRAPHICS_DUE, "unanswered");
		start.crashed = 1; start.record = "ordinary crash"; start.state = SAFE_GRAPHICS_NONE; safe_graphics_decide(&start, &plan);
		CHECK(!plan.apply && !plan.ask && plan.state == SAFE_GRAPHICS_NONE && plan.reason == SAFE_GRAPHICS_NOTHING, "ordinary crash");
		start.record = "the device was lost"; start.offer = 0; safe_graphics_decide(&start, &plan);
		CHECK(!plan.apply && !plan.ask && plan.state == SAFE_GRAPHICS_NONE && plan.reason == SAFE_GRAPHICS_OFF, "off wins");
	}
	CASE("answer")
	{
		CHECK(safe_graphics_answer_state(SAFE_GRAPHICS_KEEP) == SAFE_GRAPHICS_NONE && safe_graphics_answer_state(SAFE_GRAPHICS_RESTORE) == SAFE_GRAPHICS_NONE, "clear");
		CHECK(safe_graphics_answer_saves(SAFE_GRAPHICS_KEEP) && !safe_graphics_answer_saves(SAFE_GRAPHICS_RESTORE), "save");
	}
	CASE("test_answer")
	{
		CHECK(safe_graphics_test_answer("keep") == SAFE_GRAPHICS_KEEP && safe_graphics_test_answer("RESTORE") == SAFE_GRAPHICS_RESTORE && safe_graphics_test_answer("ask") == SAFE_GRAPHICS_ASK_ANYWAY, "answers");
		CHECK(safe_graphics_test_answer(NULL) == -1 && safe_graphics_test_answer("") == -1 && safe_graphics_test_answer("maybe") == -1, "unknown");
	}
	return 0;
}
