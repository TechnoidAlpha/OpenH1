"""display.safe_area keeps the MCC HUD's frame (MCC's 2.5% title-safe, wider than the game's window) inside the view's
safe rectangle; at 100% it is MCC's as it was."""


from tools.harness import build, function, read, run


def test_the_mcc_frame_keeps_inside_the_safe_rectangle():
    source = read("port/linux/game/mcc_hud_draw.c")
    under_test = "\n".join(function(source, name) for name in
                           ("mcc_hud_frame_inset", "mcc_hud_safe_area", "mcc_hud_anchor_point"))
    status, output = run(build("mcc_hud_safe_frame", (("under_test.inc", under_test),)), "safe frame")
    assert status == 0, output
