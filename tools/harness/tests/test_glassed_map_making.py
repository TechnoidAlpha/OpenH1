"""Glassed's map's island as it is made (port/linux/game/glassed_map.c, whole, and render.c's render_glassed_map): the view
it is drawn in begun and ended as a frame draws it, with all it set put back; the draws' times; a picture that never comes,
comes late or cannot be made; the frames with no such view; and nothing made where no frame is drawn."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["restored", "draws", "textures", "limit", "retry", "leave", "vr", "no-frames", "windows", "upload", "no-island",
         "hides", "log"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # (what the view sets, each left as it was set)
    "drawing-left": (("\tglassed_map.drawing = FALSE;\n", "\n"), "restored", "the picture still said to be drawn"),
    "lights-left": (("\tlights_port_keep(FALSE);\n", "\n"), "restored", "the lights still kept"),
    "fog-left": (("\tfog_screen_port_keep(FALSE);\n", "\n"), "restored", "the fog still kept"),
    "view-left": (("\thalo_view_end();\n", "\n"), "restored", "the player's view drawn into the picture"),
    "end-left": (("\tglassed_map_view_end();\n", "\n"), "restored", "the player's view drawn into the picture"),
    "link-pass-left": (("\trender_link_pass = FALSE;\n", "\n"), "restored", "drawn as a link's"),
    # (and each never set)
    "drawing-unset": (("\tglassed_map.drawing = TRUE;\n", "\n"), "restored", "into the player's own view"),
    "lights-unset": (("\tlights_port_keep(TRUE);\n", "\n"), "restored", "lights or fog not kept"),
    "fog-unset": (("\tfog_screen_port_keep(TRUE);\n", "\n"), "restored", "lights or fog not kept"),
    "link-pass-unset": (("\trender_link_pass = TRUE;\n", "\n"), "restored", "as a player's whole frame"),
    "window-player": (("\tmap_window.local_player_index = NONE;\n", "\n"), "restored", "drawn as player 0's"),
    # the player's own window drawn from above
    "window-own": (("struct render_window map_window = *window;", "struct render_window *own = (struct render_window *)window;\n"
                    "#define map_window (*own)"), "restored", "the player's window changed"),
    # the view given back before it is ended, on the way that reads it whole
    "release-first": (("\thalo_view_end();\n", "\tif (last) halo_view_release(GLASSED_MAP_VIEW);\n\thalo_view_end();\n"),
                      "restored", "given back while it is drawn into"),
    # the draws a frame apart
    "every-frame": (("#define GLASSED_MAP_PICTURE_EVERY 400", "#define GLASSED_MAP_PICTURE_EVERY 0"), "draws", "times in 0.2 s"),
    # the first draw kept, without its textures
    "first-kept": (("#define GLASSED_MAP_PICTURE_DRAWS 2", "#define GLASSED_MAP_PICTURE_DRAWS 1"), "draws", "times in 0.2 s"),
    # the textures still to come not asked about
    "textures-unasked": (("(!glassed_map.picture_missing ||", "(1 ||"), "textures", "without its textures taken"),
    "textures-uncounted": (("\t\tglassed_map.picture_missing++;", "\t\t;"), "textures", "without its textures taken"),
    "textures-for-ever": (("|| glassed_map.picture_waited >= GLASSED_MAP_PICTURE_SETTLE)", ")"), "textures", "for ever"),
    # no limit to the host's time
    "no-limit": (("if (glassed_map.picture_waited >= GLASSED_MAP_PICTURE_LIMIT)", "if (0)"), "limit", "not made without a picture"),
    # one long frame the whole wait
    "long-frame": (("MIN(now - glassed_map.picture_frame_at, GLASSED_MAP_FRAME_MOST)", "now - glassed_map.picture_frame_at"),
                   "limit", "after one long frame"),
    # a picture the host failed at taken, or not tried again
    "failed-taken": (("if (wanted && done == 1)", "if (wanted)"), "retry", "did not make taken"),
    "no-retry": (("\t\t\tif (wanted)\n\t\t\t\tglassed_map.picture_read = TRUE;", "\t\t\t;"), "retry", "read back 0 times"),
    # the match before's picture taken for this one's
    "late-taken": (("\t\tglassed_map_picture_stale = TRUE;\n", "\t\tglassed_map_picture_busy = FALSE;\n"), "leave",
                   "still writes the match before's"),
    "view-kept": (("given back, and a picture\n\tthe host is still to write not taken for the next match's) */\n"
                   "\thalo_view_release(GLASSED_MAP_VIEW);", "*/"), "leave", "the view kept after the match"),
    "screen-kept": (("\tglassed_map_screen_reset();\n", "\n"), "leave", "the screen's own kept"),
    # nothing made in the VR mode, or its lines waiting for a picture
    "vr-nothing": (("\tglassed_map_step(FALSE);\n", "\n"), "vr", "nothing made"),
    "vr-waits": (("\t\tif (views)\n\t\t\treturn glassed_map_picture_due();", "\t\tif (!views)\n\t\t\treturn FALSE;"), "vr",
                 "nothing made"),
    # the textures made as the match starts, drawn or not
    "eager": (("\tglassed_map.stage = _glassed_map_waiting;\n", "\tglassed_map_make();\n\tglassed_map.stage = _glassed_map_waiting;\n"),
              "no-frames", "with no frame drawn"),
    # a share for each window
    "share-a-window": ((" || glassed_map.frame_index == render.frame_index)", ")"), "windows", "more than a frame's share"),
    # the upload's answer not looked at
    "upload-unasked": (("glassed_map.island->hardware_format ? _glassed_map_ready : _glassed_map_none", "_glassed_map_ready"),
                       "upload", "does not have given"),
    # the glassed ground waiting for the island, the sea left red
    "wash-waits": (("\tif (!glassed_map.wash)\n\t\treturn NULL;", "\tif (!glassed_map.wash || !glassed_map.land_made)\n\t\treturn NULL;"),
                   "no-island", "no glassed ground before"),
    "sea-red": (("glassed_map.ground_row >= glassed_map.ground_y ? 1 : 0;", "0 ? 1 : 0;"), "no-island", "the ground not known"),
    "wash-not-again": (("known == glassed_map.wash_known && now", "now"), "no-island", "the sea red once"),
    # the players in the picture, a pod's crate in it, and the player's own view without them
    "players-in": (("(!object_try_and_get_and_verify_type(object_index, _object_mask_scenery |\n\t\t_object_mask_device) ||",
                    "(0 ||"), "hides", "in the picture"),
    "pods-in": ((" || royale_loot_pod_crate(object_index));", ");"), "hides", "a supply pod in the picture"),
    "pods-first": (("index < ROYALE_LOOT_POD_COUNT; index++)", "index < 2; index++)"), "hides", "the last supply pod in the picture"),
    "pods-none": (("object_index != NONE && royale_loot.pods", "royale_loot.pods"), "hides", "a pod with no crate"),
    "hidden-always": (("return glassed_map.drawing && (!object", "return (!object"), "hides", "out of the player's own view"),
    # the costs written in every game
    "log-always": (("glassed_map.log = config_string(\"debug.network_test\")[0] != 0;", "glassed_map.log = TRUE;"), "log",
                   "lines in the log"),
}


def generated(fault=None):
    island = read("port/linux/game/glassed_map.h") + "\n" + read("port/linux/game/glassed_map.c")
    code = re.sub(r'^#include [<"].*[>"].*$', "", island, flags=re.M) + "\n" + \
        function(read("source/render/render.c"), "render_glassed_map")
    loot = read("port/linux/game/royale_loot.h")
    code = re.search(r"^#define ROYALE_LOOT_POD_COUNT .*$", loot, re.M).group(0) + "\n" + \
        function(read("port/linux/game/royale_loot.c"), "royale_loot_pod_crate") + "\n" + code
    return (("generated.inc", mutated(code, *fault) if fault else code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_map_making", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_map_making", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_map_making with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"glassed_map_making with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
