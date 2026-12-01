"""The Windows build's Steam discovery (port/linux/src/steam_workshop.c as the
Windows build's guest compiles it, with HALO_WINDOWS and not _WIN32): Steam
outside Program Files, named by the registry alone (C:\\Steam), with no
paths.steam, finds its Workshop maps and the MCC install. The registry is the
host's (port/windows/src/win32_steam_workshop.c through
port/windows/host/guest_windows.c), stubbed here with the fixture's folder."""
from pathlib import Path
import json
import os
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "port/linux/src"

DRIVER = r'''
#include "steam_workshop.h"
#include <stdio.h>
#include <string.h>
static const char *registry_root;
int config_boolean(const char *name) { return !strcmp(name, "game.workshop_maps"); }
const char *config_string(const char *name) { (void)name; return ""; }
void platform_translate_path(const char *from, char *to, unsigned long size) { snprintf(to, size, "%s", from); }
/* the registry's SteamPath (guest_windows.c asks the host for it) */
int steam_workshop_windows_roots(char (*paths)[STEAM_WORKSHOP_PATH_SIZE], int maximum)
{
	if (maximum < 1) return 0;
	snprintf(paths[0], STEAM_WORKSHOP_PATH_SIZE, "%s", registry_root);
	return 1;
}
int main(int argc, char **argv)
{
	char pak[STEAM_WORKSHOP_PATH_SIZE];
	int index, count;
	if (argc != 2) return 2;
	registry_root = argv[1];
	count = steam_workshop_count();
	printf("%d\n", count);
	for (index = 0; index < count; index++)
		printf("%s|%s\n", steam_workshop_map(index)->item_id, steam_workshop_map(index)->name);
	printf("%s\n", steam_workshop_mcc_file("MCC/Content/Paks/MCC-WindowsNoEditor.pak", pak, sizeof(pak)) ? pak : "-");
	return 0;
}
'''


@pytest.fixture(scope="module")
def tool(tmp_path_factory):
    cc = shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("a C compiler is required")
    work = tmp_path_factory.mktemp("steam-windows")
    (work / "driver.c").write_text(DRIVER)
    exe = work / "steam"
    sources = [work / "driver.c", *[SRC / (name + ".c") for name in
                                     ("steam_workshop", "mcc_manifest", "server_json", "posix_files")]]
    result = subprocess.run([cc, "-std=gnu11", "-D_GNU_SOURCE", "-DHALO_WINDOWS=1", "-I", str(SRC),
                             *map(str, sources), "-o", str(exe)], capture_output=True, text=True)
    assert result.returncode == 0, result.stderr
    return exe


def test_registry_steam_outside_program_files(tool, tmp_path):
    # Steam where the player put it: its own folder, its libraryfolders.vdf naming it
    steam = tmp_path / "Steam"
    item = steam / "steamapps/workshop/content/976730/3021510694"
    (item / "maps").mkdir(parents=True)
    (item / "multiplayer").mkdir()
    (item / "ModInfo.json").write_text(json.dumps({
        "ModIdentifier": {"HostedModIds": {"SteamWorkshopId": 3021510694}}, "Engine": "Halo1",
        "Title": {"Neutral": "Mercury Rising"},
        "GameModContents": {"HasCampaign": False, "MultiplayerMaps": ["multiplayer/mp_plains.json"]}}))
    (item / "multiplayer/mp_plains.json").write_text(json.dumps({
        "ScenarioFile": "levels/mp_plains/mp_plains", "Title": {"Neutral": "Plains"}}))
    (item / "maps/mp_plains.map").write_bytes(b"map")
    pak = steam / "steamapps/common/Halo The Master Chief Collection/MCC/Content/Paks/MCC-WindowsNoEditor.pak"
    pak.parent.mkdir(parents=True)
    pak.write_bytes(b"")
    (steam / "steamapps/libraryfolders.vdf").write_text(
        '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n}\n' % str(steam).replace("\\", "\\\\"))
    # (no Linux Steam: a home of its own, no hints)
    home = tmp_path / "home"
    home.mkdir()
    environment = {key: value for key, value in os.environ.items()
                   if key not in ("STEAM_COMPAT_CLIENT_INSTALL_PATH", "XDG_DATA_HOME")}
    environment["HOME"] = str(home)
    lines = subprocess.run([str(tool), str(steam)], capture_output=True, text=True, check=True,
                           env=environment).stdout.splitlines()
    assert lines[:2] == ["1", "3021510694|mp_plains"]
    assert Path(lines[2]) == pak
