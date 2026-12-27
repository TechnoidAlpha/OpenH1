# Linux

The Linux builds are 64-bit: `ninja linux_x86_64` compiles the game for
64-bit x86 Linux, and `ninja linux_arm64` for 64-bit ARM Linux. Each is the
default build of its computer (`ninja` without a target builds it). The
result is a native executable, `build/linux_x86_64/halo` or
`build/linux_arm64/halo`. The game shows its graphics with Vulkan 1.3. It
plays sound through SDL3. It accepts keyboard, mouse and gamepad input.

The game's data (tags, cache files, saved games) contains 32-bit pointers,
as on the Xbox. So each build runs the game as the Android port does: the
game is 32-bit-pointer code of the computer's architecture (x32 on x86-64,
arm64_32 on ARM), a guest image in a 64-bit executable, the host. Refer to
"64-bit x86" and "64-bit ARM". The examples below name
`build/linux_x86_64`; on a 64-bit ARM computer, read `build/linux_arm64`.

## Requirements

You do not need the Xbox SDK. The declarations that the game uses are in
`port/include/xdk`.

To build:

- Python and ninja.
- clang for the host. The guest is compiled, linked and checked
  (`tools/guest_image_check.py`) with LLVM 22.1.8, which `configure.py`
  downloads the first time (approximately 1.5 GB) to `~/.cache/openh1`.
  Refer to "The guests' compiler" in [docs/building.md](../../docs/building.md#the-guests-compiler).
  The option `--linux-x86-64-cc` (or `--linux-arm64-cc`) of `configure.py`
  selects a different clang for the host and the guest, which then needs
  the `x32` (or `arm64_32`) target, `ld.lld`, `llvm-ar` and `llvm-objdump`.
- CMake, and the development files that SDL3 uses for X11, Wayland
  (`wayland-client`, `wayland-egl`, `wayland-cursor`, `egl`, `xkbcommon`,
  libdecor's) and sound. Refer to the SDL documentation, or to the packages
  of the `linux-x86_64` and `linux-arm64` jobs, `.github/ci-image/packages.txt`.
  The build stops if SDL was configured without X11, Wayland or libdecor
  (`build/<name>/sdl3-configure.log` says what it lacked): without Wayland
  the game would play under XWayland, without HDR. No Vulkan development
  files are needed: the build downloads the Vulkan headers it uses.
- A network connection for the first build. `configure.py` downloads musl
  1.2.5 (checked against its SHA-256), SDL 3.4.16, FFmpeg 8.1.3 (checked
  against its SHA-256; only its Bink decoders' files are kept,
  `port/third_party/ffmpeg`) and the Khronos Vulkan headers (checked
  against their SHA-256) to `build/<name>/third_party`
  (`build/linux_x86_64/third_party`, `build/linux_arm64/third_party`), and
  with `--vr` the OpenXR headers ("VR"). Later runs of `configure.py` take
  them from there.

To start the game:

- A GPU and driver with Vulkan 1.3 (dynamic rendering, timeline
  semaphores, host query reset), and the Vulkan loader, `libvulkan.so.1`,
  which the game loads when it starts. Refer to
  [the Vulkan README](vulkan/README.md) for the rest of what the driver
  must have. Without them the game says so in a message box ("The game
  cannot draw with Vulkan on this device") and in its log.
- glibc 2.35 or later, for the builds from GitHub Actions, which are built
  on Ubuntu 22.04. A build that you make needs the glibc of the computer
  that built it, or a later one.
- The X11 or Wayland client libraries, and the PipeWire, PulseAudio or ALSA
  client libraries for sound. The game brings SDL 3 (`libSDL3.so.0`, next
  to the executable in a build, in `lib/openh1` in a release), which looks
  for X11, Wayland, libdecor, PipeWire, PulseAudio and ALSA when it starts,
  so it starts with whichever of them the system has. In a Wayland session
  the window is Wayland's where SDL prefers it (the compositor has
  `wp_fifo_manager_v1`: KDE Plasma 6.4 and later, Hyprland), else X11's
  under XWayland; `SDL_VIDEO_DRIVER=wayland` or `x11` chooses. HDR
  (`display.hdr`) needs the Wayland window (the
  [Vulkan README](vulkan/README.md#hdr)). On GNOME, a Wayland window has
  borders only with libdecor.

SteamOS has all of these. Its system is read-only, and the builds from
GitHub Actions need no package: they bring their own SDL3
(`lib/openh1/libSDL3.so.0`). The executable looks for it in its own folder
and in `../lib/openh1` first (a `DT_RPATH` of
`$ORIGIN:$ORIGIN/../lib/openh1`, which comes before `LD_LIBRARY_PATH`), so
that it uses this SDL even when Steam sets `LD_LIBRARY_PATH`. Its license
is `SDL3-LICENSE.txt`.

To see the glibc version that a build needs, enter
`readelf -V build/linux_x86_64/halo | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1`.

## Build the game

1. Go to the root folder of the repository.
2. Enter `python configure.py`.
3. Enter `ninja` (`ninja linux_x86_64` on a 64-bit x86 computer,
   `ninja linux_arm64` on a 64-bit ARM computer).

## Start the game

Enter `build/linux_x86_64/halo`.

The release (`OpenH1-Linux.zip`, or
`OpenH1-Linux-ARM64.zip` for 64-bit ARM) is a folder laid out as a
Unix prefix is (refer to "Packaging"). Unpack it into a folder, and open
`install.sh` in that folder: it installs the game in
`~/Applications/OpenH1` (refer to "Steam Deck", which applies to any
Linux desktop). Or enter `bin/openh1` in the folder where you unpacked it.
The folder of the game is the game's folder: the game keeps `config.toml`
and `maps/` there.

The game data is the folder that contains `maps/`, from an Xbox disc image
of any version of the game. The game looks for this folder in this
sequence:

1. `paths.data` in `config.toml`.
2. The current folder.
3. The game's folder: the folder of the release (above `bin/`), or the
   folder of the executable (`build/linux_x86_64/halo`). For an installed game
   (refer to "Packaging"), `~/.local/share/halo-linux`, unless the game's
   folder is read-only and has `maps/`.
4. `assets/` in the current folder, and `assets/` in the repository that
   contains the executable.

A `paths.data` whose folder has no `maps/` (it was moved, or it is on a
drive that is not connected) is passed over for the others, and the first
start, below, says so and offers to find the maps again.

If the game finds no data (its first start), it looks for your Xbox disc
image itself and shows what it finds on a screen of its own, in its window
(`port/linux/src/first_start.c`). The screen works with a controller (the
D-pad or the left stick, A to choose, B to quit), the keyboard (the arrows,
Enter, Escape), the mouse and touch. It asks nothing of the desktop, so it
works in the Steam Deck's Game Mode and on the Steam Frame, where no system
dialog can be shown, and on a desktop without a file picker.

The game looks in these places, a few folders deep (it skips hidden folders
and Steam's game folders, and stops after 3 seconds):

1. Downloads and the Desktop (the XDG user folders, else `~/Downloads` and
   `~/Desktop`).
2. SD cards and USB drives (below `/run/media` and `/media`). A Steam
   Deck's SD card is shown as "SD card".
3. The home folder.
4. The game's folder, which it copies `maps/` to (the folder of the
   release, above `bin/`, or of the executable). A link to the image
   there is found too.

It offers each disc image of Halo (a name that ends in `.iso` or `.xiso`, in
capitals or not, whose file system the game reads to check that it holds
Halo's `maps/ui.map`), and each maps folder copied from a disc (a folder
with the Xbox game's `ui.map`; Halo PC's maps are not offered), with the
place and the size of each. Choose one to copy its maps (about 2 GB) to the
game's folder. The screen shows the progress, and then the game starts.

If the game finds nothing, the screen says where to put the image: put it
in Downloads or on the SD card (from another computer, or with Steam's file
transfer), then choose "Look again". On a desktop (not under gamescope, and
not in the VR build), the screen also has "Browse for the disc image...",
the desktop's file picker (through the desktop portal or `zenity`). Where
neither is present, the screen says so, and you can still put the image in
Downloads and choose "Look again". The game does not stop. A copy that
fails (an incomplete image, a full disk) is shown on the same screen;
"Back" looks again.

The game writes the copy to `maps.partial`. When the copy is complete, the
game changes the name to `maps`. If the copy stops before it is complete,
the game asks for the disc image again at the next start.

#### Custom Edition's maps from its installer

The first start also offers Custom Edition's installer
(`halocesetup_en_1.00.exe`, or another program whose name starts with
`halo`) when it finds one in the same places, and "Browse for the disc
image..." takes it too.
Choosing it adds Custom Edition's maps (the Halo PC multiplayer maps,
Gearbox's among them, with `bitmaps.map`, `sounds.map` and `loc.map`) to
`custom_maps/` beside `maps/` (or `paths.custom_maps`), where the map
lists' CUSTOM MULTIPLAYER shows them. Then the screen comes back: the game
still needs the Xbox maps to start. The installer is read, not run: the game
finds the Microsoft cabinet inside it and decompresses its maps itself
(`src/ce_installer.c`, `src/cabinet.c`). Only maps the folder lacks are
written, each as `<name>.partial` until it is complete, so maps you already
have are kept. A Halo PC CD image is not copied: OpenH1 does not play Halo
PC's own maps, and the installer has the same multiplayer maps.

A game that already has its maps adds them from the command line:

```sh
openh1 --import-maps ~/Downloads/halocesetup_en_1.00.exe
```

The Windows build's first start offers the same ("Custom Edition maps"),
and takes the same `--import-maps`. The Android app's first start takes the
Xbox disc image only.

The installer's reader is ChupathingyCE's (its pull request #313, by
Milenko, under GPL-3.0-or-later): `src/cabinet.c` (Microsoft cabinets, with
its own LZX decoder), `src/ce_installer.c` and `src/pc_disc.c` (a Halo PC
CD's ISO 9660 file system, kept for a later loader of Halo PC's maps).
`tools/test_cabinet.py` tests them on made-up cabinets, installers and CD
images.

### Steam Deck

Do the set-up in Desktop Mode:

1. Download `OpenH1-Linux.zip` and unpack it (in Dolphin, the file
   manager: Extract > Extract archive here).
2. Open `install.sh` in the unpacked folder (Dolphin asks whether to run
   it: Execute). It opens a Konsole window, which shows what it does.
3. When it asks where your game's maps are, select the disc image (`.iso`
   or `.xiso`) or the maps folder copied from the disc.
4. When it asks whether to turn Steam Input off for OpenH1, select Yes:
   Steam closes for a moment and opens again, and the game then reads the
   Deck's controls itself, with gyro aiming and the back buttons (refer to
   "Controls", below).
5. Start OpenH1 from the library in Game Mode.

Step 3 can be skipped: put the disc image in Downloads or on the SD card
(in Game Mode too, with Steam's file transfer from another computer), and
start OpenH1 from Game Mode. Its first start finds the image and copies the
maps (refer to "Game data", above).

Updates need no Desktop Mode: when a new release is out, the game
downloads it while you play, and asks at the main menu. Select UPDATE with
the controller, and the game updates and starts again (refer to "Updates").

`install.sh` (`tools/linux_install.sh`, at the top of every Linux
release's tree; the Steam Frame's package has the same script, "Steam
Frame"):

- Copies the release to `~/Applications/OpenH1`: a folder of the player's
  own, which the game can write to and so updates itself in (refer to
  "Updates"), and which SteamOS's updates keep. Each file that differs from
  the installed one is copied as `<name>.new` and compared with the
  release's; when all are, each takes its name with a rename. It refuses
  while the game runs. Open the `install.sh` of a newer release to update
  in the same way (the game also updates itself). It never changes
  `config.toml`, `maps/`, `debug.txt`, the files of the self-updater, or the
  saves (`~/.local/share/halo-linux`), and does not delete the files that
  an older release had and this one has not, as the self-updater does not.
  After the install, the unpacked folder can be deleted.
- A release that already has your files (`config.toml` or `maps/` next to
  `bin/`: a release unpacked before `install.sh` came with it) stays where
  it is: `install.sh` copies nothing, and does the rest for that folder.
- If the game has no maps yet (and `paths.data` is not set), asks with
  `kdialog` for a disc image or a maps folder. A maps folder (the folder
  selected, or `maps/` in it) has its `.map` files and `loading.tga`
  copied to `maps.partial`, then given the name `maps`, as the game does.
  A disc image is the game's to copy (its first start, above):
  `install.sh` puts a link to it in the game's folder, where the game finds
  it, and asks to start the game once to copy the maps (about 2 GB).
  Choose the image when the game shows it. Starting the game from Game Mode
  does the same.
- Writes the menu entry `~/.local/share/applications/openh1.desktop`: the
  release's `share/applications/openh1.desktop`, with the installed
  `bin/openh1`, its folder and its icon
  (`share/icons/hicolor/256x256/apps/openh1.png`).
- Adds that entry to Steam (SteamOS's `steamos-add-to-steam`), named
  OpenH1, when Steam has no shortcut to the installed `bin/openh1` (in
  `~/.local/share/Steam/userdata/*/config/shortcuts.vdf`, which it only
  reads: Steam rewrites that file while it runs). Without
  `steamos-add-to-steam`, it says how to add it: in Steam, Games > Add a
  Non-Steam Game to My Library, OpenH1, Add Selected Programs.
- Turns Steam Input off for the shortcut it has just added, if you say Yes
  (`kdialog`; in a terminal, `[Y/n]`), so that the game reads the Deck's
  controls itself. Steam keeps a game's Steam Input in
  `~/.local/share/Steam/userdata/<user>/config/localconfig.vdf`, a text
  file that it reads as it starts and writes over as it exits, as
  `"UseSteamControllerConfig"` under `"UserLocalConfigStore"` > `"apps"` >
  the shortcut's app ID (its `appid` in `shortcuts.vdf`, unsigned): `"0"`
  off, `"1"` Steam's default, `"2"` on, as Steam's own Disable Steam Input
  writes it. So `install.sh` asks Steam to close (`steam -shutdown`), waits
  for it to (90 seconds at most), copies the file to
  `localconfig.vdf.before-openh1`, adds `"UseSteamControllerConfig" "0"` for
  the shortcut, and starts Steam again. Only what it adds changes: the rest
  of the file stays byte for byte, the result is read back and compared
  with the original, key by key, before it takes the file's place, and it
  is written as Steam writes it (tabs, its quotes), so that Steam's own
  writing of it is the same. It never does this for a shortcut Steam had
  before (installing again, or an update), the VR build's, or an app ID
  that already has a Steam Input setting (yours). Where it cannot (you say
  No, Steam does not close, no `python3`, a `localconfig.vdf` it cannot
  read), it changes nothing and says how to do it in Steam: in Game Mode,
  Steam > OpenH1 > the controller icon > Disable Steam Input.
- Gives the shortcut its library artwork, so that Game Mode shows the
  game's tile, banner and logo rather than a grey tile: the release's
  `share/openh1/steam/*.png` (`port/assets/steam`, drawn by
  `tools/steam_art.py`), copied into the grid folder of each Steam user
  whose `shortcuts.vdf` has the shortcut
  (`~/.local/share/Steam/userdata/<user>/config/grid/`): `<id>p.png` (the
  capsule, 600x900), `<id>.png` (the wide capsule, 920x430),
  `<id>_hero.png` (1920x620), `<id>_logo.png` and `<id>_icon.png`. `<id>`
  is the shortcut's app ID, its `appid` in `shortcuts.vdf` (a binary VDF,
  which `install.sh` reads with `python3` and never writes); for an entry
  without one, the ID Steam gives it (the CRC-32 of its `Exe` and
  `AppName`, with the top bit set). A picture there that the player put
  is kept: `install.sh` replaces only its own (listed with their SHA-256
  in `.steam-art` in the game's folder). A running Steam may not show new
  artwork until it restarts (on a Steam Deck, restart Steam or the Deck).
  Run `install.sh` again after adding the shortcut by hand to give it its
  artwork.
- On another Linux desktop, without `konsole`, `kdialog` or
  `steamos-add-to-steam`, it does the same and says what is left to do:
  the game asks for its disc image at its first start.
- The VR build's release (`OpenH1-Linux-VR.zip`, whose tree has
  `share/openh1/vr`) goes beside the other, so that a computer keeps both:
  in `~/Applications/OpenH1-VR`, with the menu entry
  `~/.local/share/applications/openh1-vr.desktop`, named OpenH1 VR (as the
  Steam Frame's), and a Steam shortcut of its own (its check looks for its
  own `bin/openh1`). Neither install changes the other's folder, menu entry
  or shortcut, and each refuses a folder that holds the other build.

- Build: the 64-bit x86 one, `OpenH1-Linux.zip`, which draws
  with Vulkan (SteamOS has it).
- Screen: the game fills the screen without borders (`display.mode` empty,
  thus borderless). The 3D view and the HUD have the shape of the screen
  (16:10) and are drawn at its resolution; the menus are at the center.
- Controls, with Steam Input off for OpenH1 (as `install.sh` sets it, or
  Steam > OpenH1 > the controller icon > Disable Steam Input, then start it
  again): the game reads the Deck's controls itself, through SDL's Steam
  Deck driver. The buttons, sticks and triggers are the Xbox controller's
  (A, B, X, Y; L1 and R1 the bumpers, L2 and R2 the triggers, L3 and R3 the
  stick clicks; View is Back, Menu is Start). The back buttons (L4, L5, R4,
  R5) press what Settings > Controls > Controller > Button Remapping puts
  on them (none until then), or hold the gyro (Gyro Button's Left Paddle
  and Right Paddle are L4 and R4). The gyroscope aims (Gyro & Flick Stick:
  Gyro Aiming), and Thumb on Stick aims with it only while your thumb rests
  on the right stick, whose top senses touch. The left trackpad's click is
  Gyro Button's Touchpad; the trackpads do nothing else. The Steam and
  Quick Access (...) buttons stay Steam's. The prompts and Button Remapping
  name the Deck's buttons (L1, R1, View, L4).
- Controls, with Steam Input on (Steam's default, and the game's before
  `install.sh` turned it off): Steam gives the game a virtual controller,
  which the game operates as the controller of the Xbox, with no gyroscope
  (Gyro & Flick Stick shows STEAM INPUT HAS IT, and how to turn it off).
  With the template that Steam selects ("Gamepad With Joystick Trackpad"),
  the buttons, sticks and triggers have the functions of the same controls
  on an Xbox controller, the right trackpad operates as the right stick,
  and the back buttons do nothing until you assign them in the controller
  settings of the game in Steam. With a template that makes a trackpad a
  mouse, the mouse aims in the game and moves the pointer in the menus.
- Text: names of profiles and gametypes use the keyboard of the game, which
  the controller operates. The text fields of the menus (the name and the
  password in Server Setup, and the password of a game in the server
  browser) open the keyboard of Steam. Type the text, then select Enter on
  that keyboard.
- Frame rate: in Game Mode (under gamescope), `display.vsync` is on unless
  it is set: the game shows one frame at each refresh, following the
  refresh rate and the frame limit of Quick Access > Performance (40 to
  60 Hz on the LCD model, 45 to 90 Hz on the OLED model), and
  `display.low_latency` starts each frame just in time for its refresh, so
  that a press is on screen about 15 ms later at 60 Hz. That is the
  smoothest picture, with the least latency there, and spends the least of
  the battery (refer to "Low latency with vsync", where it is measured
  against vsync off). A `display.max_fps` saved by an earlier version
  (Frame Rate Limit 60) does nothing with vsync on. Set
  `display.vsync = false` to draw up to `display.max_fps` (twice the
  refresh rate) instead; a limit of the refresh rate, or half of it, is then
  shown in step with the display, as vsync shows it. The world is
  calculated at 30 Hz at all rates. Refer to "Frame rate". For a longer battery, set Video Setup >
  Battery Saver to Auto (on while the Deck is not charging) or On: 30
  frames each second at 60 or 90 Hz, 40 with the screen at 40 or 80 Hz, and
  the Classic look (refer to "Battery saver").
- Sleep: the clocks of the game do not count the time that the Deck sleeps,
  so the game continues from where it stopped. A network game does not
  wait: the host drops a machine that it has not heard from for 15 seconds,
  and while a Deck that hosts sleeps, the other players have no host.

## Files and folders

| Xbox drive | Folder |
| --- | --- |
| `d:\` | The data root: the folder that contains `maps/`. |
| `z:\` | `z/` in the save root. This folder contains the cache of decompressed maps (every stock map: 3.0 GB; `game.map_cache_megabytes`) and the saved games. |
| `u:\` | `u/` in the save root. This folder contains the user data. |

The save root is `paths.saves` in `config.toml`. If that setting is empty,
the save root is `$XDG_DATA_HOME/halo-linux` (usually
`~/.local/share/halo-linux`).

The game makes the folders when it needs them. Names of files and folders
are not case-sensitive, as on the Xbox.

These files are in the data root:

| File | Contents |
| --- | --- |
| `debug.txt` | The log of the game. At start-up, the game shows the data root in the terminal. A crash writes its report (the faulting address and the calls that led to it) here as well; the `reference address` line at the top of each session places those addresses in the build. |
| `init.txt` | Console commands that the game does at start-up. For example, `map_name levels\a10\a10` starts the first campaign level. |
| `tags/` | Sound tag files that replace the sounds of the maps (`audio.loose_sounds`). |
| `menu_pictures/` | The menus' pictures of the missions and the multiplayer maps, drawn again from these maps (`display.menu_pictures`): a PNG and a note of each. Deleting it draws them again. |
| `menu_models/` | The menus' Spartan, its tags taken from a multiplayer map (`spartan.bin`, and a note, `spartan.txt`; "Menu pictures"). Deleting it makes it again. |
| `reports/` | The reports saved for the developers (F8, or Settings > Profiles > Report a Problem): a zip each. Refer to "Reports". |
| `mods/` | Mods: folders of Halo PC tag files whose sounds, bitmaps, text and models play over the maps' on this machine, in the order of Settings > Mods > Manage Mods (`load_order.toml`). Refer to [docs/mods.md](../../docs/mods.md). |

The settings are in `config.toml` in the game's folder (the release's
folder, or the folder of `build/linux_x86_64/halo`), or in
`~/.config/halo-linux` for an installed game. Refer to "Settings" and
"Packaging". Internet play's MQTT brokers are in `brokers.txt`
(`network.brokers_file`): the one next to `config.toml`, if there is one,
else the release's `share/openh1/brokers.txt`.

If the game stops because of a fatal signal, the host writes the address,
the registers and the frame chain to the standard error. Where the address
is in the game's code, the report says so with the command that finds its
function in the guest image: `addr2line -e build/linux_x86_64/halo_guest.elf
<address>`. `tools/symbolize_crash.py` finds them all (refer to "Reports").

### Reports

A report gathers what helps the developers find a problem, in a zip in
`reports/` beside `maps/`, named `YYYY-MM-DD_HH.MM.SS.zip` in local time
(`src/report.c`). The game saves it; it sends nothing itself.

Press **F8** (`controls.report`, rebindable under Controls Setup > Actions)
the moment something goes wrong, in a game or in the menus, or choose
**Settings > Profiles > Report a Problem**. The game saves a report, its
screenshot that moment, and opens a new issue on OpenH1's GitHub
repository in the browser, its title and body filled in with the report's
summary, and, on a computer, the `reports/` folder beside it. Say what
happened at the top of the issue, drag the zip into it, and submit it (a
GitHub account is needed). In a game nothing opens over it: F8 takes the
screenshot and the frame times at once, and opens a line where the chat's
is, "What happened?", for a note: type it and press Enter, or Escape to
skip it (while it is open, the keys type, as the chat's line does). The
note, up to 500 characters (a chat line's 63 are only the chat's), wraps
onto a few rows as it is typed, its end shown, and heads the issue. A line still open when the game ends, the map is
left, a menu opens or a cinematic begins is finished with what was typed.
REPORT A PROBLEM chosen from the pause menu asks for no note (nor does a
report asked for behind a menu): it is saved at once. The report is then
saved ("Report saved: its GitHub issue opens when you're back in the
menus"), and its issue opens once the main menu is up (not at a game's
end, nor on the loading screens between a rotation's games or a campaign's
levels), or as the game quits; at most 4 wait, the oldest let go. A second
press within 5 seconds opens nothing more.

An issue is public, so what could say who you are is kept out of the zip
and the issue's body: besides the settings left out (below), each text has
your home folder written as `~`, invite and party links, IPv4 addresses
(but 127.x) and IPv6 ones (but ::1), chat lines, the host's notices (which
name players), the Discord account linked and its link's code, and
`network.public_address` taken out. A log cut to its end starts at its
first whole line.

The zip holds:

| File | Contents |
| --- | --- |
| `report.md` | The summary, laid out as an issue's body: the build, the platform, the GPU, its API and driver, the processor, the map and the game, how long the game has run, where the game was (below); the mods on, in their load order, with their `mod.toml`'s names and versions, the map loaded (stock or Custom Edition, its file's name and size and its cache header's CRC), whether `game.custom_edition` is on and how many maps `maps/` and `custom_maps/` hold (names only, never a folder's path); the display's settings, and the frame times of the last 5 minutes (the average, the median, the 1% and 0.1% lows, the frames of 50 ms or more, and the longest frames with when they were, and what held them back, below). |
| `log.txt` | This run's log (its last 512 KB), which on Linux and Android is not otherwise in a file. |
| `halo.log` | The host's log file, where there is one: Windows's beside `halo.exe`, the macOS app's in `~/Library/Logs/OpenH1`. |
| `host.log` | Where there is no `halo.log` (Linux, Android, the macOS executable run by itself): the renderer's host's last 64 KB of lines (its Vulkan device, validation errors, the swapchain's problems), which otherwise go only to the standard error stream or logcat. |
| `debug.txt` | The game's own log. |
| `settings.txt` | Every setting at the value the run had, wherever it came from (`config.toml`, the graphics preset, the environment), so that it alone sets the player's game up again: never `config.toml` itself, nor the passwords (`server.password` and the web ones), the addresses (`network.address`, `network.public_address`, `network.broadcast`, `network.front`, `server.master_publish_address`, `server.web_bind`), the names and words (`server.name`, `server.motd`, `server.admins`, `debug.friends`, the audio devices'), the keys and links (`debug.update_key`, `debug.update_url`, `debug.party`), nor any file's or folder's path (`paths.*`, every `_file`, `_folder` and `_directory`, the debug logs', and any setting whose value is a whole path). |
| `screenshot.png` | The frame shown when the report was asked for (none in the VR mode). |
| `crash.txt` | A crash's report (the next start's, above): what the host wrote at the crash and that run's log, or, if it wrote none, what that run's start recorded. |

A crash ends the game before F8 can be pressed, so the next start asks,
once, over the main menu: "OpenH1 closed unexpectedly last time. Report
it?" **Report** saves a report headed by the crash and opens its issue, as
Report a Problem does; **Skip** (or B) lets that crash go, never asked
about again. The crash's section of `report.md` gives the build that
crashed, when it started, the crash's first line (the signal and the
address), the `reference address` of `debug.txt` that places the game's
addresses in that build, the crash's lines (the registers and the frames)
and the last lines of that run's log; `crash.txt` in the zip has them
whole, with that run's log (its last 512 KB), and the macOS app's adds the
host's log of that run (`halo.previous.log`). Each run writes
`reports/.running` as it starts and removes it when it exits; at a crash,
the host writes `reports/.crash.txt` (the crash's lines, then the log the
game keeps in memory, with a signal handler's `write` calls alone; on
Windows, its exception handler's `WriteFile`); a
fatal error's halt screen writes it too, and is asked about though the game
is then closed as usual. On a
computer a run that did not exit is asked about even with no crash
written (it was killed, or ended by the system); on Android and iOS, which
end an app in the background without a word, only a crash the host wrote
is. A run nobody watches (`debug.no_clipboard`, `null_renderer`,
`test_input`, `fixed_step`, `network_test` or `exit_after`) does not ask: it
logs what the report would say, and `debug.crash_answer` answers for a
test.

`tools/symbolize_crash.py` gives each frame of a crash its function and
source line, from a crash report's zip, its `crash.txt`, or a log with the
crash's lines (`debug.txt`, `halo.log`, the terminal's), and the build that
crashed:

```
python tools/symbolize_crash.py 2026-11-07_01.11.53.zip build/macos
```

```
signal 10 at address 0x7100000000: pc 00000071a012106c lr 00000071a0319720 ...
        pc: guest a012106c main_crash+0xc  source/main/main.c:1801:17
        lr: guest a0319720 main_crash_evaluate+0x20  source/hs/hs.c:15236:46
  ...
  frame  3: return 00000071a0526774
        guest a0526774 telnet_console_process+0x294  source/networking/telnet_console.c:399:10
  ...
  frame  7: return 0000000104c8ef0c
        halo+0x2f0c host_enter_guest (in halo) (host_enter.S:37)
```

The crash's lines give each address as the host saw it. The guest's are
its own 32-bit addresses (the x32 guest of the 64-bit x86 build, the arm64
guests without the base register), or, with the base register (macOS, iOS,
`configure.py --guest-base`), the `guest memory at` base plus them; the
host's are placed by the `host image at` line. The guest's are looked up in
`halo_guest.debug.elf`, the guest image with its source lines (the guest
is compiled with line tables), which the build writes beside `halo`: the
builds carry `halo_guest.elf`, the same image without them. Without either
file the tool takes the image the executable or the APK carries (the
macOS app's `Contents/MacOS/halo`, the Linux release's `bin/openh1`,
the APK), which names the functions only. The report's reference address
must be the image's `write_to_error_file`, or the tool stops: the image is
another build's. The host's frames are looked up in its executable (`halo`,
Android's `libmain.so`): on macOS with `atos`, which finds the debugging
information the build left, elsewhere with `llvm-symbolizer`, the guests'
pinned LLVM's (`python tools/guest_toolchain.py`) or the PATH's.
`tools/test_symbolize_crash.py` tests it, offline.

A release's builds carry `halo_guest.elf` only. Each release has, beside
each build, its `halo_guest.debug.elf` (and, Windows's, its PDBs):
`OpenH1-<machine>[-debug]-symbols.zip`, made with the same link as the
build (`tools/ci_build.py`, `tools/release_names.py`): `OpenH1-Linux-symbols.zip`,
`OpenH1-Linux-VR-symbols.zip`, `OpenH1-Linux-ARM64-symbols.zip`,
`OpenH1-Steam-Frame-symbols.zip`, `OpenH1-macOS-symbols.zip`,
`OpenH1-Android-symbols.zip`, `OpenH1-Windows-symbols.zip`, and each with
`-debug` for the debug build. Take the one of the release the report's
Build line names (`build-<n>`, release or debug; the releases keep the
last five builds), and give it as it is downloaded, with the build's own
zip for the host's frames:

```
python tools/symbolize_crash.py report.zip OpenH1-Linux-symbols.zip OpenH1-Linux.zip
```

Given a release's report and another image, or one without its lines, the
tool names the zip to fetch. No player and no self-updater downloads the
symbols; the release's `SHA256SUMS` lists them with the rest.

What held the frames back is read from the times of each frame: the
frame's own; the GPU's on it (Metal's: the time the GPU was busy, the
presentation's included; Vulkan's: from the frame's first work on the GPU
to its last, two timestamps the renderer writes each frame); the
renderer's thread's, playing the frame's commands (the backend's calls
included, but its waits for a FIFO swapchain's image or present, which are
the display's); and the game's waits for the renderer and the display (room
in the command stream, a frame on the GPU finished, vsync's pacing and
`display.max_fps`'s), and of those the pacing's (vsync's and the cap's own
waits, and a wait for the renderer while the display held its thread). The
summary gives the GPU's time a frame (its average and 99th percentile), how
much of the time the GPU, the game (its thread: a frame's time less its
waits) and the renderer's thread were busy, how much the game waited for
vsync or the frame cap and on how many frames, and a verdict: **limited by
vsync or the frame cap** if the game waited for them on half the frames or
more (for 2% of a frame's time or more: the frame would have been shorter
without them) and nothing was busy for 95% of the time; else the busiest of
the three, **GPU-bound**, **CPU-bound (the game)** or **CPU-bound (the
renderer's thread)**. With vsync's FIFO the game, the renderer's thread and
the GPU take their turns, so a frame at its cap can have none of them busy
for half of it. The 1% and 0.1% lows (the report's, the performance
overlay's and the benchmark's) are the slowest frames' but the stalls of
100 ms or more, which are counted and listed on their own.
With fewer than 30 frames measured (the VR mode's renderer measures none)
it says the GPU's time was not measured.

Asked for in a game, `report.md` says where the game was, in its
"Where" section: the level and its difficulty or gametype, the game's time
and structure BSP, the first local player's place and aim (on foot, in a
vehicle, or dead), and in a network game whether it was hosted or joined,
OpenH1's rate or Legacy, the players' count, the round trip (a client's to
the host, the host's slowest client's), whether the host has gone silent,
and (the host's) the other machines' builds. No one's name or address is
in it. It ends with the developer console's lines that look from the
camera's place: `game_difficulty_set` (a campaign), `map_name`,
`switch_bsp` and `debug_camera_set` (`debug_camera_set off` gives the
camera back).

Keeping the frame times costs a clock reading a frame; keeping the log, a
copy of each line. The zip is written on a thread of its own, so that the
game does not stall for it.

## Controls

The keyboard and the mouse are a control scheme of their own for the player
of controller 1: each action has up to two keys or mouse buttons, which
Settings > Controls Setup (or `[controls]` in `config.toml`) changes. The
game adds the input of the first gamepad to controller 1. The other
gamepads operate controllers 2 to 4. With two or more players on this
computer (co-op, or split screen in a network game) and only one gamepad,
that gamepad is controller 2 (player 2) and the keyboard and mouse stay
controller 1. The gamepad changes controller only when none of its buttons
is held. The profile's button layout (Settings > Controls > Controller) is the
gamepads' only. Besides the Xbox's five, it has the Master Chief
Collection's Bumper Jumper: jump on the left bumper, melee on the right,
switching grenades on A, action and reload on B and the flashlight on X.
Fishsticks has zoom on the left trigger and melee on the right stick's
button, the grenade thrown with the right bumper, crouch on B and grenades
switched with the pad's left direction (which then does not strafe or turn).

Recon is the standard layout with action and reload on the right bumper and
grenades switched with the left bumper (the flashlight moves to X).

Settings > Controls > Controller > Button Remapping puts any action on any of
a gamepad's buttons (the D-pad and Back too), each of controllers 1 to 4 a
layout of its own (`input.controller_p1` to `p4`), over the profile's: the
game's actions, the scores, a screenshot, movement, the three chats, push to
talk, pings and the debug camera's controls; an action can be left with no button.
The HUD's prompts and the help screens name the buttons of the layout.
Remapping changes only what a gamepad's buttons do on this computer, in the
game (the menus keep the stock buttons): the keyboard, the touch controls,
the controllers in the hands in VR and scripted input are not remapped, and
nothing sent to the other machines changes. Stick Settings there sets how
far each stick moves before it acts, and INVERT TURNING turns the look
the other way side to side. Refer to
[docs/controller_remapping.md](../../docs/controller_remapping.md).

| Action | Keys and buttons (default) |
| --- | --- |
| move | W, A, S, D |
| aim | mouse (direct aim) |
| fire | left mouse button |
| throw a grenade | G |
| jump (and skip a cutscene) | space |
| crouch | left ctrl, C |
| walk: move at half a run (hold; `input.walk`, `input.walk_speed`) | left shift |
| melee | F, mouse button 4 |
| reload | R |
| action (pick up, hold to swap weapons, enter or leave a vehicle; never reloads) | E |
| change the weapon | mouse wheel, 1 |
| change the grenade | X |
| flashlight | Q |
| zoom | right mouse button, Z |
| a vehicle's second weapon: the Scorpion's machine gun, the Banshee's fuel rod (in such a seat the right click does only this, as Halo PC's did) | right mouse button (G too) |
| zoom in a step, to the closest and no further, as in MCC | (unbound) |
| zoom out a step, to no zoom | (unbound) |
| show the scores (hold; in Glassed the map: tap, then hold, for the scores) | tab |
| pause menu | escape |
| screenshot | F10 |
| report a problem to the developers (refer to "Reports") | F8 |
| clip: mark the demo being recorded, its last 30 seconds (`docs/demos.md`) | F9 |
| hide HUD: hide or show the HUD, reticle and clock, for clean footage (`display.hide_hud`) | F3 |
| talk in voice chat (hold) | V |
| type a chat line to everyone | T |
| type a chat line to your team | Y |
| accept a party invite from a player of the game | J |
| vote yes in the vote running (to kick a player, to end the game) | F1 (a controller: the D-pad's left, while the vote runs) |
| vote no in the vote running | F2 (a controller: the D-pad's right, while the vote runs) |
| ping what you aim at for your allies (again: take it away) | middle mouse button (a controller: the D-pad's right) |
| while typing a chat line: to everyone, the team or the vehicle, in turn | Tab |

With a controller, or the touch controls' D-pad, D-pad Up opens the text
chat's on-screen keyboard (refer to "Text chat"), and D-pad Down accepts a
party invite (refer to "Parties"). With the stock layouts D-pad Right pings
(refer to "Pings"), where pings can be sent: in co-op and in games with
teams it then no longer strafes right; with a custom layout, PING is its
own action (Button Remapping's COMMUNICATION).

Zoom In and Zoom Out are MCC's: each press steps the zoom one level in
(stopping at the weapon's closest, never wrapping) or out (to no zoom),
beside Zoom, which cycles. They start unbound: Key Bindings' WEAPONS (with
the mouse's wheel, Wheel Up and Wheel Down, which then come off changing
the weapon's wheel) and a custom layout's ZOOM IN and ZOOM OUT (Button
Remapping's GENERAL). The zoom they make is one Zoom could make, so other
players, older versions and OpenCE players see an ordinary zoom.

Always: \` opens the developer console, F12 releases or captures the mouse,
F11 changes between fullscreen and window. Screenshot (default F10,
rebindable under Controls Setup > Actions, below Pause Menu; not on Android) saves a PNG of the completed
frame to `screenshots/` beside `maps/`, named `YYYY-MM-DD_HH.MM.SS.png` in
local time, and shows "Screenshot saved" with the file's name on screen.
Captures in the same second get a numeric suffix (`_2`, `_3`) so previous
screenshots are preserved. With HDR on, the picture is tone mapped to SDR,
as an SDR display shows the game in HDR. The game asks the host for it: the
host reads the frame from its renderer and writes the file
(`android/host/host_screenshot.c`).

One movement of the mouse wheel changes the weapon one time. A second
movement after a short pause changes it again.

In the menus, the mouse moves a pointer, a blue arrow
(`port/assets/cursor/menu_cursor.png`) in place of the system's, sized to
the window as Halo PC's was: its arrow is about 30 of the window's lines
in 480, whatever the width (Settings > Controls > Menu Cursor:
`display.menu_cursor`, on by default; off shows the system's pointer;
its Size: `display.menu_cursor_scale`, 1 by default, at most 2048
pixels tall):

- The item below the pointer gets the focus.
- A left click selects the item. On a setting with values, a click on the
  left or right half changes the value. On a button in the key of a screen
  (for example "B = Back"), a click pushes that button.
- On the on-screen keyboard (a profile's name), a left click presses the
  key below the pointer, or pushes the BACK or ENTER prompt at the bottom
  right. With the PC version's menus the keyboard's screen is drawn in
  their look, across a wide screen, and its prompts name the keys while you
  play with the keyboard and mouse (Esc BACK, Enter DONE: Enter ends the
  name) and the buttons while you play with a controller (B BACK, A ENTER).
- A right click goes back. The mouse's side Back button (the one a web
  browser goes back with: mouse button 4) goes back as escape does, on
  every screen, also while you type a name and in the pause menu. If you
  bind it to an action in Controls Setup, the action has it in the game,
  and the menus still use it to go back. The Forward button does nothing
  in the menus.
- The mouse wheel moves through the items. On Choose Mission it moves the
  row of missions, one mission for each notch. A fast scroll (a trackpad,
  or a wheel that spins freely) moves one mission at a time, not to the
  end of the row.

The keyboard also operates the menus, with keys of its own: the arrow keys
(and W, A, S, D) move, space or enter selects, escape or backspace goes
back (escape resumes the game from the pause menu), delete deletes. When the game continues, the mouse aims again. A mouse button that you hold from the menu does not fire until
you push it again.

## Menus

The menus are the PC version's (Halo Custom Edition's): its main menu and
every screen it leads to (campaign, profiles, multiplayer with its server
browser, direct IP and server setup, the gametype editor, and the profile's
settings: controls, gamepads, mouse, audio, video, network and colour),
laid out as it has them. Their pictures are the high-res redraws; the few
that are not yet (3D renders, screenshots) are drawn from the Xbox's own
menus where it has the same, else left empty (no picture shows there), listed
in `port/assets/menus/NON_HANDDRAWN.md`. The gametype editor's panel shows the
gametype's own picture, as Game Options' list has it.

The campaign is wired: Campaign, on player 1's profile (the one last used),
continues its saved game, starts a level it has reached at a difficulty (New
Game), or loads or deletes any profile's saved game (Load Game). Many of the
other functions behind the screens are not wired to this game yet
(`port/assets/menus/UNWIRED.md`): the lists they fill (profiles, maps,
servers, key bindings) are empty, and the settings they change do not
change. The screens open, close and move between each other as the PC
version's. `display.menus = "xbox"` gives the Xbox's menus, which start every
kind of game.

The menus' text is in the language of the Custom Edition whose `loc.map` is
in `custom_maps` (French, German, Italian, Spanish and so on), as that
edition shows it: each of the PC version's texts is that `loc.map`'s
(`display.menu_language`). Without one, and for the lines the port adds,
it is English. The pictures with words in them (the screens' titles, the
main menu's items) are drawn in English.

The main menu has one item the PC version's has not, PRO 2V2, after MULTIPLAYER:
matchmaking's two against two, CLASSIC or CRISPY (refer to "PRO 2V2"
under "Internet play"). Its item is drawn in the redraws' own letters, as VR
TUTORIAL is.

Multiplayer > SPLIT-SCREEN CO-OP is the Xbox's cooperative play, which the PC
version does not have: two players on this computer play the campaign in
split screen. Player 1 is the player who chose it, on the current profile.
Player 2 then chooses a profile with their own controller (a gamepad), and
New Game's levels are those either profile has reached. Either player's
controller chooses the level and the difficulty. A co-op game does
not continue a saved game of one player. Multiplayer > ONLINE CO-OP hosts
the campaign over the Internet instead: it is Create Game > Internet with
the map list on the campaign's levels, and friends join by the invite link.

Under the new menus, co-op has one screen, CO-OP, whichever way you come:
Campaign > CO-OP, the server browser's CO-OP tab, or Multiplayer > CO-OP
CAMPAIGN. It has three cards:

- HOST: choose the mission and the difficulty (Choose Mission and Choose
  Difficulty, as the campaign has them), then WHO CAN JOIN: FRIENDS (the
  default: your friends see the game in their co-op list and join it;
  strangers do not), ANYONE (also listed in everyone's co-op list and the
  server browser) or INVITE ONLY (only people with the invite link). The
  game is hosted at once, and the lobby says who can see it, shows the
  invite link (Y copies it, INVITE FRIENDS invites a friend), and says in
  plain words what keeps people from finding it, with a button that fixes
  it: Internet play off (TURN ON INTERNET PLAY), the game list not reached
  (RETRY), public games turned off, or appearing offline to friends (SHOW
  ME ONLINE). The choice is kept (`network.coop_join`).
- JOIN: one list of co-op games: your friends' first (under YOUR
  FRIENDS' GAMES), then the public ones, each with its host, mission,
  difficulty, players and ping. A friend's game that is not listed is
  joined through their party, which follows them in. With no game, the list
  says why (Internet play off, the game list not reached, no friends
  hosting and no public co-op games), with a button that fixes it. JOIN BY
  LINK joins a copied invite link. An invite accepted still goes straight
  to that game.
- SPLIT SCREEN: Multiplayer > SPLIT-SCREEN CO-OP, as above.

Network games have split screen too: up to 4 players on each computer. In
the game lobby, another controller presses START (or A on START GAME) to
join, or anyone chooses ADD PLAYER (X, or Tab on the keyboard); the ADD
PLAYER screen that opens has a row for each controller: each new player
presses A or START on their own controller to join, picks their profile
with left and right, and presses A when ready; once everyone joining is
ready, A or START (or DONE) adds them all. Only a player already in the
game starts it with START. With one gamepad, choose the lobby's ADD PLAYER
first: until then that gamepad shares controller 1 with the keyboard. Two players on one profile get different names from the host. A
player's B in the lobby leaves the game alone, and the last player of the
computer leaves it for all of them. When all the players are on the host's
computer, START GAME starts the game without another computer, and a team
game does not need a player on each team.

The lobby, a network game's and a game of this computer alone's (Create
Game's OFFLINE, split screen), is laid out as Multiplayer is (`game/lobby_menu.inc`).
The players are in a column for each team, red's and blue's, or in one list
in a game without teams and in Infection, whose zombies are chosen as it
starts. Each row has the player's team's dot, name and a tag: HOST (the
host's first player), SPLIT SCREEN (another player on the same computer), BOT,
PARTY (a member of your party), OPENCE or OPENH1 (the host knows each
computer's; a player knows only its own; a bot's BOT and the bots' skill,
"BOT · HEROIC", where its name leaves room). Your own row is framed. In each
column the host comes first, then your party's members together, then the
others, the bots last; a column with more players than rows says how many
more. Left and right (the arrow keys, the D-pad) put you on red's or blue's
team, as does a click on a column. The panel beside them has the next
game (its gametype, map, score to win and time; OPENH1 and its tick rate,
or LEGACY; OPENCE CAN JOIN, which only the host knows; THEN, the game after
it, a network game's host's), the host's bots in any game but co-op (BOTS,
BOT SKILL and BOT TEAMS: refer to "Bots"), the countdown and how another
player joins, and the host's HOST CONTROLS (a network game's), GAME
SETTINGS (Server Setup, whose START GAME comes back to the lobby) and START
GAME (Enter, or A on the players). A player sees "Waiting for the host"
there instead. The footer has CHANGE TEAM, COPY INVITE (Y, or F: your
party's invite, or else the internet game's, copied; refer to "Invites from
anywhere"), ADD PLAYER and LEAVE. On a phone or tablet
the lobby is the list of players and buttons it was. After a game of this
computer alone the host picks the next one as in a network game (the map,
the gametype, Server Setup, then this lobby), not on the Xbox's Select Map
and Select Teams; a local game started by `debug.network_test` opens this
lobby too. In the game, each player's pause menu
opens on their part of the screen, and its LEAVE GAME is theirs: their part
of the screen stays until the game ends. A game under way shows its own
screen before JOIN GAME: players join there the same way, START or ADD
PLAYER then START, and JOIN GAME brings them all into the game.

In a multiplayer game, the pause menu (escape) has SETTINGS, which opens
the profile's settings while the game goes on, and for the host HOST
CONTROLS (below; in a game of this computer alone, END GAME). In network
co-op the campaign's pause menu has SETTINGS and FRIENDLY FIRE, and the
host's HOST CONTROLS too.
There Network Setup has only its pages that work in a game (Map Sharing,
Multiplayer HUD with the text chat, and Streamer Mode), not INTERNET PLAY,
which would drop the game, nor the rows for the main menu.
END GAME ends the game as its time limit does: the players stay, and after
the carnage report the host picks the next map and gametype (PICK GAME).

HOST CONTROLS is the host's of a network game (internet or LAN), laid out as
the server browser is, over the game dimmed and without its HUD, and in the
lobby too (its HOST CONTROLS, in the details panel, before the game starts),
with six tabs (BOTS, the last, not in co-op, whose tabs are below):

- PLAYERS: everyone in the game, with their team, score, ping and a tag
  (HOST, BOT, OPENH1 or OPENCE; in a Legacy game the host cannot tell OpenH1's
  players from OpenCE's). For the player chosen: KICK, BAN... (then BAN FOR
  AN HOUR, BAN FOR A DAY or BAN FOR GOOD, with ADD A REASON to type why
  first), MOVE TO RED or BLUE, and MUTE... (then for 10 minutes, an hour or
  a day; their text chat, voice and pings, for everyone) or UNMUTE. The host's own
  players are never kicked, banned or muted; KICK on a bot takes it out, one
  bot fewer (`bots.count`), as BOTS's REMOVE BOT does. In the lobby every player can be moved, OpenCE's
  too. In a game a team move is offered in an OpenH1 game of teams with no
  OpenCE player: the player dies (no death counted) and respawns on the
  other team.
- GAME: END GAME NOW and RESTART ROUND (each pressed twice; a restart starts
  the same map and gametype again after a few seconds in the lobby), CHANGE
  MAP... (the MAPS tab; its value the game that plays next), CHANGE
  RULES... (RULES, below), SHUFFLE TEAMS
  (at random, as many on each) and BALANCE TEAMS (as many on each, moving as
  few as it can; in a game, by score too), each pressed twice in a game,
  where those moved die and respawn; ANNOUNCE... (type a message every
  player sees, as a dedicated server's notice; in a game only), SCORE LIMIT
  and TIME LIMIT (left and right: in the lobby they change its game at once;
  during a game they wait for the next one, which the row says), PASSWORD (a
  public internet game's, typed: at once, for new joins), LOCK TEAMS
  (players cannot switch teams in the lobby; the host still moves them),
  ALLOW VOTEKICK (`network.votekick`), LISTING (a public internet game's
  PUBLIC or PRIVATE), MAX PLAYERS (left and right; never fewer than are in
  the game) and ALLOW OPENCE PLAYERS (an OpenH1 game's, for new joins).
- RULES (GAME's CHANGE RULES...; B goes back to GAME): the gametype's rules,
  in the lobby (its game, for every machine) and during a game. VEHICLES (a
  team game's RED VEHICLES and BLUE VEHICLES: default, none, Warthogs,
  Ghosts, Scorpions, Rocket Warthogs, Banshees, Gun Turrets, all the map's,
  and the gametype's own custom counts if it has them) swaps them at once:
  every vehicle nobody rides goes and the new set's are placed at the map's
  vehicle spawns, as the map places them when a game starts (a set the map
  has no spawns for places none); a vehicle somebody rides stays until it is
  empty, then goes, and the new vehicle whose spawn it holds comes once the
  spawn is clear. STARTING WEAPONS (the map's, or CUSTOM's PRIMARY WEAPON and
  SECONDARY WEAPON) and WEAPON SET take effect at each player's next spawn
  (those alive keep theirs) and for the weapons that spawn on the map from
  then. SHIELDS, MOTION TRACKER, INFINITE GRENADES and INVISIBLE PLAYERS
  change at once in an OpenH1 game with no OpenCE player (every OpenH1
  machine is told); in a Legacy game, or one with OpenCE players, they wait
  for the next game, which the row says (NEXT GAME). SAVE AS GAMETYPE...
  (type a name, Enter saves) keeps the rules as your gametype, which MAPS
  and the playlist offer (`saved=<name>`). The game's record keeps the
  changes: a player who joins plays by them, and the next game starts with
  them unless the playlist has another. Not in co-op.
- MAPS: the gametype (left and right step it: first CURRENT, the game's
  own gametype with its score to win, time limit and RULES' changes kept,
  then the built-in gametypes,
  OpenCE's and those you saved, Create Game's CUSTOM, which entries name
  `saved=<name>`: its letters and digits, lowered, `_` between them, as
  `saved=my_ctf_2` for "My CTF #2"), then every multiplayer map, the Xbox's and Custom Edition's
  (`custom_maps`; map sharing gives them to the players without them). For
  the map chosen: PLAY NOW (in a game, pressed twice: the game ends with no
  scores, and every machine goes through the lobby to the new one), AFTER
  THIS GAME (its scores, then the lobby with it, which starts by itself)
  and ADD TO PLAYLIST (with CURRENT, the gametype of the list the game's
  is, at its own settings). In the lobby PLAY IN LOBBY sets the lobby's game.
- PLAYLIST: the games `network.host_playlist` holds, the next marked, and
  first a change asked for (NEXT, with CANCEL CHANGE). After each game's
  scores the next one is set in the lobby and its countdown starts; a change
  asked for comes first, and the playlist goes on after it. For the game
  chosen: PLAY NOW, AFTER THIS GAME, REMOVE and CLEAR PLAYLIST (pressed
  twice). The lobby shows the game after the next one (THEN), and every
  player is told the next game as the scores show.
- BANS: `bans.txt`'s players, when they were banned and why, and UNBAN.
- BOTS: the bots' settings, each written to `config.toml` as it changes
  (as the lobby's rows are), which the game takes at once (refer to
  "Bots"), then the bots playing (their team and score), and for the bot
  chosen REMOVE BOT (one bot fewer: ADD as many as are left playing).
  BOTS (the lobby's choices: NONE, ADD n, FILL TO n; left and right, no
  further at either end): in the lobby the bots join and leave at once; in
  a game a bot joins as a player who joins a game in progress, one every
  few seconds, and leaves as a player who quits. A game the bots leave
  goes on, a team left empty too, for bots added back or players who
  join. SKILL (Easy, Normal, Heroic, Legendary, `bots.skill`) and
  TEAM TACTICS (`bots.tactics`) change every bot's play at once. TEAMS
  (EVEN or AGAINST YOU, `bots.teams`) places the lobby's bots at once; in a
  game, the bots that join from then, and BALANCE TEAMS (a team game's,
  Game's own, pressed twice in a game) moves those playing. In a gametype the bots do not play the rows are there, and apply from
  the next Slayer game, which the panel says. A matchmaking game's count,
  room and fill are its playlist's, and stay; its bots are not removed.
  Nothing new goes to the other machines: a bot is a player to them.

The host's console has the same: `host_map <map> [gametype]` plays a game
now (as PLAY NOW; in the lobby, at once), `host_map_next <map> [gametype]`
after this game (a map alone keeps the game's gametype, score, time and
rules, as MAPS' CURRENT), `host_playlist [entries]` shows or replaces the playlist,
`host_playlist_add <map> [gametype]`, `host_playlist_remove <number>` and
`host_playlist_clear` change it (entries as `server.rotation`'s:
`bloodgulch:ctf+score=5`, `custom_maps\<name>`), `host_say <words>` (and the
chat's `/say <words>`) tells everyone, `host_shuffle_teams` and
`host_balance_teams` arrange the teams, `host_score_limit <score>` and
`host_time_limit <minutes>` set the limits, `host_bots [none|add <n>|fill <n>|<n>]` shows or sets the bots
(as BOTS's choices, n up to 64; a number alone is ADD) and `host_bot_skill <easy|normal|heroic|legendary>` their skill (as BOTS's rows),
`host_vehicles <default|none|warthog|ghost|scorpion|rocket_warthog|banshee|turret|pc> [red|blue]`
sets the vehicles and `host_weapons map` or `host_weapons <primary> [<secondary>]` (`none`,
`random`, `assault_rifle`, `pistol`, `shotgun`, `sniper_rifle`, `rocket_launcher`,
`plasma_pistol`, `plasma_rifle`, `needler`) the starting weapons (as RULES's rows), and
`ban <player> [30m|2h|7d|1w|forever]
[reason]` bans for a while and says why (the duration with its unit).
A list of more than 512 maps leaves the rest out,
and MAPS says how many. Nothing new goes to the other machines: a map change is the lobby's own, a
notice OpenCE knows, so OpenCE players in a Legacy game see it all as any
host's.

A co-op game's host has HOST CONTROLS too (the campaign's pause menu's, and
the lobby's between levels), with PLAYERS (KICK, BAN..., MUTE...; no teams),
GAME (CHANGE LEVEL..., MAX PLAYERS and the internet game's rows), MAPS,
PLAYLIST and BANS; no BOTS, which play no campaign, and no RULES:

- MAPS: DIFFICULTY (left and right step it: Easy, Normal, Heroic,
  Legendary; first the game's), then the campaign's levels whose maps are in
  the maps folder, and Custom Edition's campaign maps (`custom_maps`). For
  the level chosen: PLAY NOW (in a level, pressed twice: the level ends for
  everyone, as a won level ends, every machine goes to the lobby, and the
  new level starts from there by itself, at the difficulty chosen) and
  AFTER THIS LEVEL (when the level is won, that one is set up in the lobby
  in place of the campaign's next). In the lobby PLAY IN LOBBY sets the
  lobby's level and difficulty.
- PLAYLIST: co-op has none; a level asked for after this one (NEXT, with
  CANCEL CHANGE), else the campaign's next level plays.

The console's `host_map <level> [difficulty]` and `host_map_next <level>
[difficulty]` do the same in co-op (`host_map a30 heroic`, `host_map
custom_maps\<name>`; no difficulty: the game's). Nothing new goes to the
other machines: the level and difficulty are the lobby's own settings, sent
as a won level's next one is.

The scoreboard's player menu (a right click on a name) offers the host the
same: Mute for everyone, Kick, Ban (picked twice), Move to the other team,
and Host controls..., which opens Host Controls with the player chosen. The
console's `host_controls` opens it too (`host_controls game`, `host_controls
bans`, `host_controls bots`, `host_controls rules`, `host_controls players <name>`), and `host_controls end` and
`host_controls restart` end or restart the round, `host_controls checkpoints` opens a co-op level's kept checkpoints ("Kept checkpoints"), and `host_controls unban
<name>` unbans. Clients have none of it, but a dedicated server's admins.

A dedicated server's owner may make players admins, by the key their game
proves to that server as it joins (a key for that server alone, made from
`admin.key` beside `config.toml`, so that servers cannot tell one player
apart from server to server) (`docs/dedicated_server.md`, "Admins in
the game": the server's web page, `sv_admin`, `admins.txt`, `server.admins`).
An admin has HOST CONTROLS in the server's game (the pause menu, the
lobby's, the scoreboard's Kick, Ban and Move to the other team): PLAYERS,
GAME (END GAME NOW, RESTART ROUND, CHANGE MAP..., SHUFFLE and BALANCE
TEAMS, ANNOUNCE..., LOCK TEAMS), MAPS, PLAYLIST (the server's rotation) and
BANS, which show the server's game and ask the server for each change, which
it runs as its own command (a refusal is said in the panel). The server's
settings, bots and rules are its owner's. The console's `admin` says whether
the server has you an admin and your key's id there (which the owner names
in `server.admins`), and `admin map <map[:gametype]>`, `admin map_after`,
`admin rotation_add`, `admin end`, `admin restart` and `admin say <words>`
ask the server as Host Controls does. The pause menu takes HOST CONTROLS as
a map loads: an admin made during a game has it from the next map (the
lobby's and the scoreboard's at once).

The carnage report after a game is laid out as Settings is: a line with the
gametype, map and length, the result (each team's score with the winner
marked, or the free for all's winner), and one table of the players with
their place, score, kills, assists, deaths, kills per death, suicides and (in
a team game) betrayals, your own row lit and each team's totals at its
foot. These are the statistics the game keeps of each player; it keeps no
accuracy or sprees. Enter (A) picks the next game and Esc (B) leaves, as
before. The in-game scoreboard has the same rules and lit row, no Ping
column in a game of this computer alone, and its prompts in a footer;
players' names over their heads fade out while it shows. In a Glassed game
(`game.glassed`) holding its control (Back, or tab) shows the island's map
instead. For the scoreboard, with its player menu and all the rest, tap the
control and at once press it again and hold it; the next hold is the map
again. After the match the control shows the scoreboard, as in every other
game.

The port's own screens use the screen's width up to 16:9: Settings,
Multiplayer, the Server Browser (and the LAN list and Join by Link) and the
carnage report. Their lists start at the screen's left and their panels end
at its right, each wider by what the screen adds: Settings' rows (their
values' column most: sliders across it, spinners at its left; a setting of
two or three choices shows them all, the one chosen framed, a click
choosing one; its help panel a little narrower, about a quarter of a 16:10
screen, and under a setting's words its default and, where the host
decides it online, that), the browser's Server, Map and Mode columns and its details panel,
Multiplayer's items and panel, the carnage report's columns, and the
scoreboard's names. The tabs spread across the screen, and the key prompts
keep to its edges. A wider screen (21:9 and up) has the 16:9 layout in its
middle; a 16:10 screen (the Steam Deck) a little less than 16:9's; 4:3 the
640 as before. The PC version's own screens stay in the middle 640. The
layout follows the mouse, the keys, the highlights and the scrolling, and a
part of a split screen narrower than the menus (three or four players) has
the 640's (`port/assets/menus/README.md`, `wide`).
LEAVE GAME of the host still ends the game for everyone. The buttons go into
the map's own pause menu, before LEAVE GAME, so the buttons of a custom map
stay. The Xbox's pause box is drawn as tall as they need (a redraw,
`port/assets/menus/port_svg/pause`), its rows spaced as the campaign's
pause menu's are; a custom map's box keeps its size, and what is below its
list moves down. Both pause boxes keep the Xbox's width while a
controller's buttons are drawn under them, and while the keyboard's keys
are (`input.button_prompts`) are as much wider as the keys' caps and
words of their legends ("Esc = CANCEL Enter = SELECT") are than the Xbox's
pictures and words, so that the room either side of them is the Xbox's,
and the legends' caps and capitals are in the middle of their band. The
few pictures of the settings that come from the main menu's map are not
drawn there.

In a single-player campaign, the pause menu has SETTINGS too, before REVERT
TO SAVED, in the same box: a list with room for it centres its rows, and
one without keeps its size, its rows closer. It opens the same settings,
while the game stays paused, with only Controls, Gamepads, Mouse, Audio and
Video Setup; Gamepads' OK saves the profile at once. In co-op the settings
have Network Setup too, with its in-game pages as in a multiplayer game.

In an online co-op game, the pause menu also has FRIENDLY FIRE ON or
FRIENDLY FIRE OFF, after SETTINGS, in a box drawn taller for it: whether this
computer's players hurt, and are hurt by, the other players
(`network.coop_own_friendly_fire`). A or enter changes it, from that moment.

The menus are XML files in `port/assets/menus` (`tools/ce_menus.py` writes
them from the PC version's tags), which the game contains. To change them,
put files in a `menus` folder next to `config.toml`: a file with the same
path replaces one of the game's, and another `.xml` file is added.
`port/assets/menus/README.md` describes the files. If a file has a problem,
the game uses the Xbox's menus and the log names the file, the line and the
problem.

### Menu pictures

The menus' small pictures of the missions and the multiplayer maps (ui.map's
`sp_levels` and `mp_map_grafix`, 140x114) are drawn again from the
player's own maps, as sharp as the screen shows them (up to 4K). Only the
camera's place for each ships (`port/assets/pictures`), never a picture.

The first time the main menu shows, if any picture is to be drawn (none
yet, a pose or a map changed, a larger screen than the last), the game
draws them itself, in its own window: a bar and "Preparing menu pictures",
"4 of 11", about a second each (11 in about 9 seconds), then the main
menu. Only the pictures that can be made are counted: one whose map is
missing or modded is passed over (its original kept), and with none there
is no such screen at all. Nothing stops it: a picture that fails is passed
at once, its original kept. Each map is loaded as a mission is (and torn down
by the next), the next one's file decompressed meanwhile; its opening
ticks are run at once, the world otherwise stopped, the scene set as the
pose was found with (no HUD, AI, player or letterbox), the pose's
structure, lines and objects, and one frame drawn, waiting for each texture
it draws with, and kept rather than shown. Nothing of the player's is read
or written for it (their saved game, last level, checkpoints, difficulty),
the sound is off, the map's loading screen and its first frame's drawing
through every shader (`display.prepare_shaders`) are left out, and the
view is the pose's own whatever the player's settings (the field of view,
Panini, the lowered reticle, resolution scaling).

The pictures are kept in the data root's `menu_pictures/` (a PNG and a note
of each), and the menus draw each in place of its original wherever they
draw that frame (the campaign's cards, the multiplayer map's picture), cut
to the same frame. The original stays where its map is missing or not the
one the pose was made for (its cache file checksum,
`port/assets/pictures/maps.json`: a modded map), where its render failed
twice (a render is noted as failed before it begins, so that a game gone
in the middle of one tries it once more, then keeps the original), and
until it is ready. Not in runs nobody watches (tests: `debug.hidden_window`,
`exit_after`, `fixed_step`, `test_input`, `network_test`, `menu_open`,
`telnet_console`, `screenshot_every` or `load_trace`; `debug.menu_pictures`
draws them there too), in VR, or with `display.menu_pictures = false`.

The same pass gives the menus their Spartan, which the game draws in a view
of its own among the menus' widgets (`port/linux/game/menu_spartan.c`,
from `port/linux/game/menu_models.h`'s tags): while a stock multiplayer map
is loaded (Blood Gulch, else the first other one the player has; one more
item of the caption), the multiplayer cyborg's and the assault rifle's
models, the cyborg's animation graph, their shaders and the shaders'
bitmaps with their pixels are copied through their tags' schemas into one
file, `menu_models/spartan.bin` in the data root (about 2 MB), with a note
beside it (`spartan.txt`), and two scenery definitions made for them. It is
made again when it is missing, its map another or its format another; ui.map
reads it as its tags load, and the tag validator checks its tags as it
checks a map's. A file that is damaged or refused is deleted, made again at
the next start, and meanwhile the menus draw their pictures.

## Bots

Computer players (bots) can play every multiplayer game you host but
co-op: a game of this computer alone (Multiplayer > CREATE GAME > OFFLINE,
split screen), a system link or an internet one. The lobby's panel has
their rows, the host's:

- BOTS: NONE; ADD n (1 to 16, then by 4s to 64), as many bots beside the
  players, who keep their own places (`bots.count` n, `bots.make_room`
  false); or FILL TO n (2 to 16, then by 4s to 64), bots in the game's
  empty places up to n players and bots, who leave as people join and come
  back as they leave (`bots.make_room` true, `bots.fill_to` n, `bots.count`
  64). Up to 64 bots play, as far as the game's MAXIMUM PLAYERS leaves
  room.
- SKILL (EASY, NORMAL, HEROIC, LEGENDARY: `bots.skill`) and TEAMS
  (EVEN or AGAINST YOU: `bots.teams`).

Each row writes its settings to `config.toml` as it changes, and the bots
join or leave the lobby at once; the next game starts with them too. The
host changes them while the game plays in Host Controls' BOTS tab, which
has the same choices (refer to "Host Controls"). The menus' spinners stop
at their ends, so BOTS never goes round from its most to NONE. For a
gametype the bots do not play (Race) the rows are dimmed and passed over,
and the panel says "Bots play every gametype but Race." More players on this computer join the
lobby with START, as in a network game. In
the Xbox's menus (`display.menus = "xbox"`), Multiplayer > Split Screen is
the game, with the settings as `config.toml` has them (the Xbox's menus
have no rows for them). They are players as you are: in the scores, the respawns
and the game's rules, on the teams that `bots.teams` asks for, and they
follow the teams' changes in the lobby. They look for enemies, aim, fire,
throw grenades and pick up better weapons, as well as `bots.skill` lets
them, and walk the paths that the campaign's AI finds on the maps' walkable
surfaces (`game/bots.c`), by a teleporter when that is the shorter way. They play no other gametypes (but SWAT, Infection
and Gun Game, which are Slayer's: below).

They aim as people do, not as a machine: a bot's aim turns as a hand moves
it (an easy bot flicks past its target and comes back, a legendary one
settles on it), never settles to a perfect shot (a slow wobble of its
skill's size, and good and bad stretches), flinches when it is hit (more
when its shield pops), is caught out for a moment when its target strafes
the other way or jumps, trails a target that crosses its view fast, and
fires while its aim still closes on the target, so some shots miss. It aims
where its weapon is best: the sniper rifle and the pistol at the body to
bring the shield down and at the head once it is down, the rocket launcher and the fuel rod
gun at the feet, anything else at the body; the lower the skill, the less
often it goes for the head. In a fight they play as people do: a grenade
to open on a whole shield, a grenade then in for a blow, the pistol's
shots to bring the shield down then a blow, a blow at the reach they judge
the game's melee to have (now and then too far: a whiff, the easy ones more
often) once they have taken in that the enemy is there, a grenade at middle
range now and then; they strafe one way and
the other about every second and turn about when the enemy's aim comes on
them (as quickly as their skill reacts, the easy ones not always), back
away from an enemy too close or with their shield low, stand their ground
to fire at range now and then (crouched now and then, held), and jump from
a run some three seconds apart, never with a crouch. Each target's
reaction is their own, spread as people's are (now and then a second look
first), and until they have reacted they go on as they were. Their hand
moves as a person's: a flick that ends off the target, past it more often
than short, then smaller corrections; it trails a target crossing their
view by their skill's lag, wanders more the faster the target crosses and
the further off it is, and they fire when their aim is on the target as
they see it. A target that went out of sight they aim at where they saw it
going, not through the wall. `tools/play_log/fights.py` measures all of it
against people's play logs, skill by skill: the normal bots are about as
accurate as the people of an internet game, the legendary ones better (a
skilled player's aim, still trailing and missing), the easy ones worse. Walking, they hold their look and look about now
and then, turning in sweeps. These habits follow a play log of an internet
game (`debug.play_log`, `tools/play_log`): its people's reactions, turns,
strafing rhythm, jumps and firing. On a map with a profile of how people
played it (`port/assets/bots`, made from play logs by
`tools/play_log/profile.py`, which says how) they go where people went and
fought, take the teleporters people took more readily, want the weapons
people picked up and keep the distance people fired each weapon from;
another map takes the general profile's weapons and distances.

A bot knows only what a player in its place could (`game/bots_knowledge.c`):
the enemies its own sight saw and, with `bots.share_sightings`, those its
teammates saw, a callout's delay later (`bots.share_delay`); it goes and
looks where they were, but has no motion tracker of others' places and fires
only at what it sees. It knows the map's item spawns and times them by the
game's clock as a player can, and believes an item is there as it last saw
the spawn. So it backs off to cover to let its shield come back when a fight
goes against it, goes for a health pack when hurt, goes for the power
weapons and powerups (and waits at a spawn for one about to come back,
leaving it to a teammate who goes for it), swaps to the weapon better for
the range, keeps near its teammates now and then, and looks towards an
enemy it knows of as it walks. In Duel a bot fighter is told where its
opponent is once a second, goes to the ground they stand on and looks their
way, through a wall too; it still fires only at what it sees, and believes
in no item spawns, since Duel puts out none. With `bots.tactics` (off by
default) a team's bots also play together (`game/bots_tactics.c`): spacing,
crossfire, focus fire, trading for a fallen teammate, closing in and falling
back together, and sharing out the power items and the escort of a human
teammate. Measured on Team Slayer with bots alone, the team play slowed the
fights and did not win more, so it is a choice, not the default.
On maps with open ground (four of their roaming places under the open sky at
least, the places spanning 80 units: Blood Gulch, Sidewinder, not Damnation)
the bots use the vehicles (`bots.vehicles`, `game/bots_vehicles.c`):
a bot jumps into a teammate's Warthog near it (the gun first, else beside the
driver), and three lives of four drives a Warthog, a Ghost or a Scorpion or
flies a Banshee it finds near, a Warthog's driver waiting a moment for a
teammate on the way to its gun. A driver goes where the enemy was and about
the open places (by ways with a vehicle's height of room, not through a
base, and no more to a place drivers twice got stuck on the way to), runs
players on foot down (not one on a roof or a ledge), and with a gunner circles a fight
at the gun's range; a Ghost's driver fires and strafes, a Scorpion's keeps
its range and leads its shells. A Banshee's pilot flies over the open places,
makes strafing runs (its fuel rod from afar) and pulls away to come round
again, and keeps clear of the ground, of the level and scenery ahead and of
the map's edges. A bot puts an overturned vehicle back on its
wheels, and gets out of one overturned, stuck, left without a driver or
standing still, or, badly hurt beside an enemy, to fight on foot. The minute
line counts the seats taken, the time in them and the kills and deaths there.
The bots play the objective gametypes too (`game/bots_objectives.c`), as
decent players do. In Capture the Flag a third of a team's players defend
(its last bots) and keep about their flag; the others go for the enemy's
flag, take it and run it home, the carrier running more than it fights
(it never fires the flag, which would drop it, but strikes with it), its
teammates escorting it. When their flag is taken the defenders and every
bot nearer the carrier than the enemy's flag hunt the carrier; a flag
dropped is touched back home by the defenders and the bots near it. With one
flag (or Assault) the team without one attacks with every bot and the other
defends. In Oddball every bot goes for a ball lying free; its holder runs to
places away from its enemies and strikes those who close in, and the others
hunt an enemy holder or escort a teammate holding one; in Juggernaut they
hunt the juggernaut. In King of the Hill they go to the nearest hill (each of
Multi-Hill's, a moving hill as it moves), move about inside it and fight
from it. The carrier of a bot's flag, a ball holder and an enemy in a hill
are its preferred targets. A driver takes the flag runs and the hill too,
getting out at the flag to take it; defenders stay on foot. The minute line
counts the bots' flag grabs, captures and returns, their seconds with a ball
and on a hill.
halo.log has a line each minute with each weapon family's rounds that hit
someone of those the bots fired, and `debug.bots_weapon` gives every bot
one weapon, to measure it.

Bots play system link and internet games too, OpenH1 and Legacy, public or
private, from the lobby's rows (above). The host plays them:
each bot is a player of a machine of its own with no connection, whose
input the host's tick gives the others with every other player's, so every
machine sees an ordinary player, OpenCE's in a mixed game too, and an OpenH1
game's bots move at its rate (NETCODE.md, "Bots in network games"). With
FILL TO (`bots.make_room`, the default) the bots make room for people:
no more of them play than leave the game `bots.fill_to` players and bots
(and its MAXIMUM PLAYERS), so a player who joins a game the bots fill takes
a bot's place at once, in the lobby or in the game (the bot of the team
with more players, the lowest scoring), and a bot comes back a few seconds
after a player leaves. With ADD, the bots stay, and MAXIMUM PLAYERS counts
the players alone: a game of 16 with 10 bots takes 16 people. A dedicated
server has the same in its settings: FILL TO 12 is `bots.make_room = true`
and `bots.fill_to = 12` (with `bots.count = 64`), ADD 4 `bots.count = 4`
and `bots.make_room = false`. The
server browser and the local network's list count the people
("6/16", the panel "6/16 · 10 BOTS"), the scoreboard's ping column says BOT
for a bot, and the carnage report names it "(Bot)". The bots stay from game
to game, and go with the host's game; the welcome to OpenCE players goes to
real machines alone.

### Directing the bots

The host can command its bots from outside the game, by hand or from a
script or an AI agent: `halo --bot-control` (or `bots.control`), then
(with `goath1` on the PATH: `halo --install-cli`)
`goath1 bots order red defend red flag`, `goath1 bots set blue aggression 0.9`,
`goath1 bots watch --json`. The bots keep their own aim and movement; orders
are goals. `docs/bot_control.md` has the commands and an agent's loop.

## OpenCE gametypes

Create Game's Select Gametype screen has a bank between STANDARD and
CUSTOM: GOAT H1, the port's own gametypes (`game/game_modes.c`).

| Gametype | Rules |
| --- | --- |
| SWAT | Team Slayer with no shields, in which a shot to the head of any weapon kills (a bullet's, a plasma bolt's, a needle's or a shotgun pellet's, not a melee's or an explosion's). Everyone starts with a pistol and an assault rifle; no weapons are on the map, no one has grenades, and there is no motion sensor. |
| Infection | Team Slayer. Humans are red and keep the map's weapons; zombies are blue, carry the Oddball skull and nothing else, move faster, hit harder with the skull, and cannot drive, pick up grenades or powerups. Once two players are alive the round counts down, then the host chooses the first zombies (a human is always left). A human killed by a zombie, by themselves or by a fall becomes a zombie, one killed by a teammate does not; a zombie respawns a zombie, and a player who joins late is one. The zombies win when no human is left, the humans when the round's time runs out (5 minutes). Each player scores a kill of the other side. The rules follow pull request #420's (`game/infection.c`). |
| Gun Game | Free for all Slayer. Everyone starts with the first weapon of a list (the rocket launcher, the shotgun, the sniper rifle, the plasma rifle, the assault rifle, the needler, the plasma pistol, the pistol, of those the map has); each kill gives the killer the next, and a kill with the last wins. No one picks up a weapon, a weapon emptied is refilled, and a melee kill takes the victim back a weapon (`game/gun_game.c`). |
| Hardcore Slayer, Hardcore CTF, Hardcore Oddball, Hardcore King | The team gametypes with Hardcore's rules: no motion sensor (the flag, the ball and the hill keep their nav points), no aim assist (no autoaim nor magnetism, for controllers and the mouse alike), friendly fire on, and a kill restores the killer's health, and their shields unless an overshield has them past full. |

Edit Gametypes edits them as any gametype, and its GOAT H1 OPTIONS screen
(after TEAMPLAY OPTIONS) gives any gametype these rules: its MODE (NONE,
SWAT, INFECTION or GUN GAME: Slayer only; Infection is played on teams and
Gun Game free for all, which the screen's OK sets), HARDCORE (any game
type), and the mode's own options: Infection's first zombies, zombie speed,
skull damage, zombie respawn time, countdown and zombie shields, and Gun
Game's weapon order (strongest first, weakest first, or random, drawn by
the host for each game) and whether a melee kill demotes. A saved gametype
keeps them with its PC options (`saved games/playlist_profile.c`, version 2
of their block; a gametype saved before them has none), and the network
game carries them to every machine (network version 35, `NETCODE.md`).
Only the host decides each mode's events (Infection's zombies, Gun Game's
weapons, Hardcore's restores); the clients take them from it as they take
the rest of the game. The lobby and Server Setup name the gametype's mode.
`debug.network_test` hosts them by name: `swat`, `infection`, `gun_game`,
`hardcore`, `hardcore_ctf`, `hardcore_oddball` and `hardcore_king`
(`host:bloodgulch:infection`), and `pro_doubles`, PRO 2V2's Pro Doubles, which
Select Gametype does not list (refer to "PRO 2V2").

Three more options of OpenCE's (its pull request #467, by s3anyboy) are in
the gametype editor's own screens:

- Capture the Flag's KILLS SCORE and KILLS PER CAPTURE: with Kills Score
  on, each kill is a point for the killer's team (a betrayal takes one
  away) and a capture is worth Kills per Capture (5 to 100, 25 by
  default); CAPTURES TO WIN stays in captures, so a game of 3 captures at
  25 is won at 75 points. Off, Capture the Flag scores captures alone. A
  gametype of OpenCE's earlier CTF/Slayer type is Capture the Flag with
  Kills Score on.
- King of the Hill's MULTI-HILL: 2 to 5 hills at once (as many as the map
  has), any of which a player holds scores; they move together with MOVING
  HILL. OFF is the one hill.
- Teamplay Options' FORCE TEAM SPAWNS: a team game other than Capture the
  Flag spawns each player only at their own team's Capture the Flag spawn
  points (not on a map without them for both teams).

They are kept in the gametype (Kills Score and Multi-Hill in its game
type's options, Force Team Spawns in its PC options), so a saved gametype
and Host Controls' `saved=<name>` keep them, and the network game carries
them to every machine in fields the earlier versions left empty: network
version 39 is unchanged, and OpenCE's builds play them with this one. The
host sends Multi-Hill's other hills after King of the Hill's state, as
OpenCE's host does. A dedicated server's gametype files and the rotation
take them as `kills_score`, `points_per_capture` (`[ctf]`), `multi_hill`
(`[king]`) and `force_team_spawns` (`[options]`):
`bloodgulch:ctf+kills_score=true+points_per_capture=10`.

## Glassed

Glassed (`game.glassed`) is a battle royale on the island of The Silent
Cartographer, for squads of two or for solos, up to 128 players with bots.
The last squad with anyone left wins.

- The drop. The lobby counts 20 seconds and draws the squads. Pelicans bring
  them in; press jump to leave yours once it is over the island, or it puts
  you out at the end of its run. You steer as you fall, and the landing does
  not hurt. You start with a pistol and two magazines.
- Loot. Weapons, grenades and power-ups lie about the island. Three supply
  pods fall in the first two and a half minutes, each with three of the
  better items; the HUD says when and points to them. Once three squads are
  left, every pod still to come falls at once.
- The fire. A glassing beam stands off one side of the island, a new one each
  match, and the burning ground grows from it. It creeps, and four times it
  surges: at 2:30, 4:00, 5:30 and 6:45 from the start of play. By 7:30
  everything burns. It hurts more after each surge. It also hurts more the
  longer you stay in it: half its damage at first, all of it after 4 seconds,
  then from 10 seconds more and more, up to double at 20. Once you are out,
  that count holds for 6 seconds, then runs down a second for each second. From
  the last surge the fire deals its plain damage, however long you stay. The
  screen's edges glow red when the fire is within about 120 m of you. The
  map's edge gives no glow, but outside the map you burn as in the fire, with
  the same red screen.
- The gulag. Your first death sends you there, once a match: a fight of one
  against one with pistols. Win and a Pelican brings you back; lose and you
  are out. After 60 seconds the one with the most health and shields wins.
  With nobody to fight, you go back after a wait. It is 45 seconds at most
  from when you came in, 35 after the first surge and 25 after the second,
  even while two others fight. While no fight is on, it is 20, 15 or 10
  seconds at most. The screen counts it down. If someone you can fight comes
  in first, you fight them; your squad-mate never counts. It closes at the
  third surge: nobody new goes in, those with a fight to come still have it,
  and anyone else goes back within 5 seconds.
- Coming back. From the gulag or by a beacon, you have what you started with:
  a pistol and two magazines, no grenades, and full health and shields. For
  your first 10 seconds on the ground the fire hurts you half as much. That
  ends sooner if you hurt a player of another squad, or at the last surge.
- Beacons. Three Pelican beacons stand on the beaches. If your squad-mate is
  out, stand at one and hold the action button for four seconds: a Pelican
  brings them back. A squad has one call a match. Letting go, being hit or
  stepping away breaks the call, and a beacon is gone once the fire reaches
  it. A call is no secret. While you hold it the beacon gives one long, high
  whine, at its loudest within about 90 m and heard to about 180 m, and it
  beats on everyone's map. After half a second the other squads' players still
  in the fight read "A SQUAD IS CALLING A PELICAN", at most once in 20 seconds
  for one squad's calls.
- The Covenant. Three to five of the level's own squads guard the island, more
  of them in a bigger game. Two Hunters hold the valley in the middle: kill
  both and a rare weapon or a power-up drops by the last one. A line tells
  everyone it is on the ground, and the map marks it as PRIZE until somebody
  takes it. Four Marines fight at a crashed Pelican. They leave players alone,
  until you hurt one. They and the Covenant there fire at each other from the
  drop, but do each other no harm until a person on the ground is within about
  120 m. Then the fight is real, until 10 seconds after the last person
  leaves. Bots do not count, except in a match with no people. The fire burns
  the squads and the Marines at its plain rate, however long they stand in it.
  It burns the Hunters much more slowly. Left alone, they usually last until
  about two thirds of the way through the match. If the fire takes the last
  Hunter, nothing drops.
- Vehicles. Three Warthogs and three Ghosts, in new places each match. The
  fire destroys the empty ones. Squad-mates share a Warthog's seats. Only an
  enemy can hijack yours.
- The map. Hold the scoreboard's control for the island's map. For the scores,
  tap it, then press again at once and hold. A ping (the middle mouse button,
  or right on the D-pad) marks a place for your squad alone.

New Server Setup's rules choose squads of two or solos, and turn the gulag,
the vehicles, the Covenant (with its Hunters) and the Marines off. The
island's file, `port/assets/glassed/b30.toml`, holds its places and times,
with the fire's build-up (`[fire]`) and the gulag's waits.
`NETCODE.md` has what it sends. A dedicated server's rotation, a playlist and
`host_map` name it `b30:glassed`, and nothing else plays on the island.
The pause menu on the island needs the default menus (`display.menus = "pc"`
and `display.menu_engine = "new"`); with others, START opens nothing there.

The host's log has a line that starts `glassed event:` for each thing that
happens in a match: the match's settings, who is a bot, each landing, each
death with its cause and place, the gulag, the beacons, the Hunters and their
prize, the Marines' fight, and the places and results. A player is a slot
number in them, never a name. Every machine also writes `glassed pool:` lines
about its own fixed-size pools (effects, objects, AI, particles, sounds and
others). One says a pool is full, and whether damage, an object, AI, a picture
or a sound is lost by it: at once the first time, then at most every 10
seconds for each pool. At the results, one for each pool says the most it held.

`debug.match_log` names a file that both kinds of line are also added to. It
is never cleared, so it keeps every match. Give a plain file name, such as
`"matches.log"`, not a full path: it is put in the data folder. As a match
starts, the log says whether the file could be opened.
`python tools/glassed_log.py matches.log` prints a summary of each match in
such a file, or in the game's log, with checks that each match adds up (that
every player has one result, say). With `--check` it exits with 1 if any of
them fails. `--plot deaths.svg` draws the deaths on the island.

## Duel

Duel (`game.duel`) is one against one, in rounds, on any multiplayer map with
Slayer starts. Two players fight and the rest wait in line, watching.

- A round is a countdown of 3 seconds, then up to 60 seconds of fight. Both
  have a pistol and one life; there is nothing to pick up.
- If your opponent dies, you take the point and stay on. The loser goes to the
  back of the line, and the next in line comes in.
- At time up, the one with the most health and shields takes the point. If
  they are equal, the player who was already on stays on and takes it.
- If both die at once, nobody takes the point, and the player who was already
  on stays on.
- If your opponent leaves during the fight, you take the point and stay on. If
  nobody else is there, the game waits for the next player. If they leave in
  the countdown, nobody takes the point.
- The first to win 3 rounds wins the game. The host can change the number, and
  bots can play.

## Settings

The settings are in `config.toml` in the game's folder (the release's
folder, or `build/linux_x86_64/config.toml`; `~/.config/halo-linux/config.toml` for
an installed game: refer to "Packaging"). At the first start, the game writes the file
with a comment for each setting and the setting commented out at its
default (`# vsync = true`): a commented setting follows the default, also a
newer version's. To keep a value of your own, take the `# ` out (or change
it in the Settings menu, which does that). A newer version adds its new
settings the same way. To get the default values again, delete the file.

A file written before this (without the note "A setting commented out ...
is at its default" in its head) keeps its values; the game adds the note,
and a value that was only the older versions' default and has changed
since becomes the new default, once: `vr.hands = "floating"` becomes
`# hands = "arms"`.

The game reads the file at start-up. If a key is not correct, or a value
has the wrong type, the game writes the line to the log and uses the default
value. A key in the wrong section is named with the section it goes under. A
file that cannot be parsed leaves every setting at its default; a word value
needs its quotes (`menus = "pc"`, not `menus = pc`). The Settings menu (Video, Mouse, Audio, Network and Controls Setup)
changes the useful settings, writes them into the file (only their lines
change) and applies them at once, but `display.menus`, from the next main menu.

The Settings menu finds a setting on any tab or page (`display.menu_engine =
"new"`, the default): start typing on any Settings screen (the letters and
digits, but Q and E, the tabs' keys; W, A, S, D, F, R and L are letters
there, and the arrows move the focus), or press Ctrl+F, `/`, a controller's
Y (the on-screen keyboard comes up) or the SEARCH field at the tabs' left.
The rows whose names, help or choices have the words typed are listed
under the way to each (VIDEO › FRAME RATE & SYNC), the names' first, and
change their settings there, kept for OK as a tab's are; a few other words
find rows too (FOV, SENS, FPS, AA: `tools/port_settings.py`'s
`SETTINGS_SEARCH_WORDS`). Esc (B) clears it and goes back to the row it was
opened from. Refer to `docs/menu_engine.md`, "Deliberate differences".

Each setting has an environment variable. The environment variable changes
the setting for one start of the game. It has priority over the file.

| Setting | Default | Environment variable | Function |
| --- | --- | --- | --- |
| `display.mode` | `""` | `HALO_DISPLAY_MODE` | `"fullscreen"`: the display, taken at the mode of `display.resolution` (the nearest the display has), or at its desktop mode. `"borderless"`: a window over the whole desktop, whose mode does not change (on a Mac with a camera housing, over the whole screen, the strip beside the housing too, not in a fullscreen Space, which macOS puts below it: `port/macos/README.md`). `"windowed"`: a window of `display.window_size`. Empty: `display.fullscreen` decides (`true`: borderless). F11 changes between the window and the fullscreen mode. Video Setup sets it. |
| `display.fullscreen` | `true` | `HALO_FULLSCREEN` | `true`: borderless, as `display.mode = "borderless"`. `false`: a window, as `display.mode = "windowed"`. Used when `display.mode` is empty. |
| `display.resolution` | `"native"` | `HALO_RESOLUTION` | What fullscreen and borderless draw at: `"native"`, the display's own resolution, or `"<width>x<height>"`, such as `"1920x1080"`, 640x480 or more. Fullscreen sets the display to it. Borderless draws at it and scales the picture to the display, where the display has room for it. The picture has 480 lines of the game and the width of the resolution's shape. A window draws at its own size instead. Video Setup's Resolution sets it, from the display's modes; it shows with Fullscreen and Borderless. |
| `display.refresh_rate` | `0.0` | `HALO_REFRESH_RATE` | Fullscreen's refresh rate in Hz, as Halo PC's Refresh Rate set it: the display is set to its mode at `display.resolution` (or its own resolution) nearest this rate. `0`: the display's own rate, as before. Only where fullscreen can change the display's mode: Windows, and Linux on an X server's own display. Wayland and XWayland keep the display's rate (their fullscreen modes are emulated), as do gamescope (the Steam Deck's Game Mode), macOS, iOS and Android; there the setting is ignored and Video Setup hides its Refresh Rate row, which otherwise shows while Window shows Fullscreen, listing the display's rates. Borderless and windowed keep the desktop's rate. The frame pacing follows the display's rate once it is set: vsync shows a frame each refresh, `display.max_fps`'s `0` is twice it, and a limit in step with it is found again (`platform_swap_interval`). The log says the mode taken (`display: fullscreen at ...`). |
| `display.resolution_scaling` | `"native"` | `HALO_RESOLUTION_SCALING` | `"native"`: the game draws at the resolution of the window, or of the display (or `display.resolution`) fullscreen. `"original"`: the game draws the 640x480 picture of the Xbox and scales it up to the window or the display, whatever `display.mode` is (and draws no `display.supersampling`). Settings > Video > Advanced Graphics > Render Resolution sets it, with `display.supersampling`. |
| `display.render_scale` | `0` | `HALO_RENDER_SCALE` | The fraction of the screen's pixels the game draws, each way, from 0.25 to 1.0; the display scales the picture up. On a computer only the 3D view is drawn at it; the HUD and menus are always drawn at the display's resolution. With `display.temporal_aa` "fsr", "dlss" or "metalfx", the upscaler takes the view to the display's resolution. With it off, the view is tone mapped, antialiased and put through the Panini pass at the render scale, then stretched into the display's resolution before the HUD: on Vulkan sharply (nearest where the window is a whole multiple of it, else nearest by the next whole multiple and then linear), on Metal linearly. With MSAA the HUD and menus are drawn with one sample. It multiplies `display.supersampling`, and Settings' Render Resolution offers 25% to 75% (with NVIDIA DLSS also Auto and NVIDIA's modes: Ultra Performance 33%, Performance 50%, Balanced 58%, Quality 67%). `0` on Linux and Windows (their default): NVIDIA DLSS's Auto mode while DLSS upscales the ray-traced lighting (`display.temporal_aa` "dlss" with `display.ray_traced_lighting` on an RTX GPU), by the output's resolution as NVIDIA's RTX UI Developer Guidelines recommend: 1.0 (DLAA) below 1920x1080, 0.67 (Quality) up to 2560x1440, 0.5 (Performance) up to 3840x2160, 0.33 (Ultra Performance) above; otherwise 1.0, as before. A set value is kept. On Android the swapchain is that size and the compositor scales it. `0` on a Mac (its default): 0.67 while MetalFX upscales (Apple's quality ratio: 2304x1489 of a 3456x2234 display), else 1.0. `0` on a phone or tablet: the device's; while MetalFX's temporal scaler upscales, 0.5 on an iPhone of 3x pixels and 0.67 on another iPhone or an iPad; without it, 0.67 on an iPhone of 3x pixels, 0.8 on another iPhone, 1.0 on an iPad; on Android 0.8, or about 1080 rows where 0.8 would draw more (a 1440p phone draws 0.75); read at start there. |
| `display.dynamic_resolution` | `false` | `HALO_DYNAMIC_RESOLUTION` | On a computer (#1226): each second the GPU's time a frame is weighed against the display's refresh rate (with `display.vrr` on, VRR's cap under it; or `display.max_fps` where that is lower). The render scale goes down in steps of 0.05, to 0.5 at least, while the GPU takes over 92% of a frame's time, and up a step after two seconds under 75%, up to `display.render_scale`. It changes between frames, so `display.temporal_aa`'s jitter and texture bias follow it. The game plays the same. Settings > Video > Frame Rate & Sync > Dynamic Resolution. |
| `display.window_size` | `""` | `HALO_WINDOW_SIZE` | The size of the window, as `"<width>x<height>"`, such as `"1920x1080"`, 640x480 or more. You can change the size of the window; the game's picture takes its shape. Empty: `display.window_scale` decides. Video Setup's Window Size sets it, from sizes of each shape (4:3, 16:10, 16:9 and 21:9) that fit the desktop; it shows with Windowed. |
| `display.window_scale` | `2` | `HALO_WINDOW_SCALE` | Used when `display.window_size` is empty: the size of the window, as a multiple of 640x480. |
| `display.vsync` | `false` (Linux, Windows, macOS); `true` (iOS, Android, and the Linux builds under gamescope: the Steam Deck's Game Mode) | `HALO_NO_VSYNC=1` sets `false` | `true`: each frame waits for the display. `false`: as many frames as `display.max_fps` allows (twice the refresh rate by default). With Vulkan, `false` presents in mailbox mode where the display has it (no tearing), else immediately. On macOS, `false` shows the newest frame at each refresh, with the older one dropped (no tearing). The VR mode's headset paces itself. With Vulkan and `true`, `display.low_latency` starts each frame just in time for its refresh. |
| `display.low_latency` | `"auto"` | `HALO_LOW_LATENCY` | With vsync on (Vulkan: Linux, the Steam Deck, Windows, Android), the game starts each frame as late as it can and still have it on screen at the next refresh, its input read then, and never queues frames ahead of the display. `"on"` or `"auto"` (the same, on Linux, the Steam Deck, Windows and Android). `"off"` keeps the bound alone: the game starts a frame as soon as at most one waits for the display, its input read then. It needs a driver that says when each frame reaches the screen (`VK_KHR_present_wait`, or `VK_GOOGLE_display_timing`); without one, and whatever the setting, the game with vsync on is never more than a frame ahead of its GPU (refer to "Low latency with vsync"). On the Mac, `"on"` and `"auto"` also start each frame with vsync off just in time for the GPU, with at most one frame before it still unfinished there (as VRR does with Vulkan), so a GPU-bound game no longer runs two frames ahead of it; `"off"` there keeps the GPU's two frames in flight. Video Setup > Frame Rate & Sync > Low Latency. Refer to "Low latency with vsync". |
| `display.vrr` | `"auto"` | `HALO_VRR` | For a display of variable refresh (G-SYNC, FreeSync, VRR). `"on"`: the game presents with vsync (whatever `display.vsync` says) and holds its frames `display.vrr_cap_margin` a second under the display's refresh rate (by default 3: 117 at 120 Hz, 141 at 144 Hz; `display.max_fps` where it is lower), so that the display, inside its range, refreshes as each frame is ready: no tearing, and no frames queued for vsync. The frames are bounded by the display (at most one waits for it), not started just in time for a refresh. `"auto"`: on only where the system says VRR is active: gamescope (the Steam Deck, the Steam Frame: its `GAMESCOPE_VRR_FEEDBACK`, or `GAMESCOPE_VRR_CAPABLE` with `GAMESCOPE_VRR_ENABLED`), or a Linux desktop whose display's DRM CRTC has `VRR_ENABLED` (KWin's, GNOME's, Sway's VRR on), asked again every 2 s; else off. Windows says nothing reliable of it: there auto is off, and a G-SYNC or FreeSync display wants `"on"`. On the Mac (a ProMotion display, or an Adaptive-Sync one set to a variable refresh in System Settings > Displays), each frame is presented in sync as soon as it is ready, not at the display link's refreshes, so the display refreshes for it; auto is on where the window's screen has a variable refresh, and with VRR on the frames start just in time for the GPU whatever `display.low_latency` says. `"off"`: never. Not while battery saver is on. The log says the choice and why (`display: VRR on (...)`). Not on Android or iOS. Video Setup > Frame Rate & Sync > Variable Refresh. Refer to "Variable refresh". |
| `display.vrr_cap_margin` | `3` | `HALO_VRR_CAP_MARGIN` | With `display.vrr` on, how many frames a second under the display's refresh rate the game holds its frames, from 1 to 10: inside the display's VRR range, so that they never reach the refresh rate, where vsync takes over and its queue with it. Lower is closer to the most frames; higher is safer on a display whose range is narrow, or whose refresh the frames overshoot. The same frames a second at any refresh rate: 3 is 2.5% of 120 Hz, 1.2% of 240 Hz. Video Setup > Frame Rate & Sync > VRR Frame Cap (dimmed while Variable Refresh is Off). |
| `display.max_fps` | `0` | `HALO_MAX_FPS` | With vsync off, the most frames each second. `0`: twice the display's refresh rate. `-1`: no limit, which can hang some Intel graphics (Raptor Lake), resetting the desktop's graphics too. On Linux, the display's refresh rate or a whole fraction of it (a half to a quarter), within one frame a second, is shown in step with the display, as vsync shows it, with `display.low_latency` (refer to "Frame rate"). Video Setup > Frame Rate & Sync shows Max FPS while VSync is off: a slider through Auto, the common rates from 30 to 540 and None, with a field to type any limit from 10 to 1000 (Enter keeps it). A press while a frame waits for its time (a key, a mouse or controller button, a trigger or stick pushed or let go, the mouse moved after it was still) begins the next frame at once, so that it is read then: one frame more for each press, at most one an interval; the frame after waits for its time as before. Not the Mac's, whose frames wait for the display. |
| `display.step_in_wait` | `false` | `HALO_STEP_IN_WAIT` | `true`: a tick of the game that falls due while a frame waits for its time (`display.max_fps`, `display.vrr`'s cap, or with vsync and `display.low_latency` the display) runs in that wait, in every game, on the game's thread, in a frame of its own that draws nothing, as late as it can and still end by the frame's time. The frame after it no longer carries the tick, so the pacing's budget shrinks and frames start later, their input fresher; the tick's own input is read no earlier than the frame would have read it. The simulation is the same (the same ticks, in the same order, on the same thread); not with a fixed frame time, in a demo's playback, a movie, paused or in VR. `false`: only in an OpenH1 network game, and only in `display.max_fps`'s wait, as before (refer to "Frame rate"). |
| `display.menu_max_fps` | `0` | `HALO_MENU_MAX_FPS` | While the main menu's map is up (the main menu, its menus and the lobby, over no game), the most frames each second, with vsync on or off: `0` the display's refresh rate (60 where it is unknown), `-1` `display.max_fps`'s alone. With vsync or VRR on, a cap at the refresh rate is the display's own pace already, so only a lower one is applied. A game, its pause menu and the loading screens keep `display.max_fps`. Video Setup > Frame Rate & Sync > Menu Max FPS: Refresh, 30, 60, 120, 144, 240 or Off. |
| `display.menu_galaxy` | `"off"` | `HALO_MENU_GALAXY` | Vulkan only: on the menu screens that declare `sky="galaxy"` (the main menu's, [docs/menu_screens.md](../../docs/menu_screens.md)), replace ui.map's galaxy strip with the GPU particle galaxy. `"auto"` and `"stored"` keep a stored image on every GPU, drawn again over 32 frames at most once a second as the camera turns; `"live"` draws the whole image each time the turn shows. `"off"`, and every non-Vulkan build, retain the map bitmap exactly. On the screens that also declare `sky-layers="baked"` (the main menu's), the sky's stars and star mask under the galaxy are our own procedural tiles, baked once as the menu loads, its nebula keeps the map bitmap's colors with our finer cloud detail over them, and the planet is a sphere lit per pixel, with an atmosphere glow at its limb, its surface taken from the map's sprite. |
| `display.menu_stars_brightness` | `1.0` | `HALO_MENU_STARS_BRIGHTNESS` | With `display.menu_galaxy` on: the menu sky's baked stars and the galaxy's point stars this many times as bright, from `1.0` (as the original) to `4.0`. |
| `display.menu_planet_bump` | `0.0` | `HALO_MENU_PLANET_BUMP` | With `display.menu_galaxy` on: the menu planet's surface relief, read from its own texture's fine detail and lit by its lights, from `0.0` (none, as the original) to `2.0`. A change bakes the planet again (about 0.4 s instead of 0.2 s with a bump). |
| `display.stats_log` | `false` | `HALO_STATS_LOG` | `true`: a line a second in the log with the frame rate, the mode, the map, the renderer and the size of the 3D view (`STATS fps=120.2 mode=Slayer map=bloodgulch gpu="Adreno (TM) 735" res=1068x480`), so a graphics bug's report or two builds compared say which of them was running and at what frame rate. With `display.frame_generation` presenting frames, the line ends with the frames shown a second too (`shown=108.0`: the drawn and the generated; `fps=` stays the game's). Nothing is drawn and nothing is sent. |
| `display.mcc_texture_prepare_mb` | `0` | `HALO_MCC_TEXTURE_PREPARE_MB` | Windows and Linux, MCC only: prepare large non-paletted textures during loading within this estimated GPU-storage budget in MiB, capped at 512. Zero disables it. Quality, palette behavior, and Xbox/CE texture caches are unchanged. Prepared textures remain owned by the MCC texture bridge until map unload. |
| `display.battery_saver` | `"off"` | `HALO_BATTERY_SAVER` | Draw less, for a longer battery and a cooler machine. `"on"`: each frame stays on screen for a whole number of the display's refreshes, 30 to 60 frames each second (60 at 60 or 120 Hz, 45 at 90 Hz), and the settings `display.graphics` chooses that are commented out are drawn at their Classic values; those set keep their own. `"auto"`: on while the machine runs on its battery, off on its charger, as SDL says (a machine without a battery, or one that cannot tell, is taken to be on its charger). `"off"`: never. Not in VR. The game plays the same. Video Setup > Battery Saver. Refer to "Battery saver". |
| `display.graphics` | `"enhanced"` | `HALO_GRAPHICS` | The look of the 3D view, as one choice. `"classic"`: as the Xbox drew it. `"enhanced"`: the port's improvements together, each as far as the machine's GPU does it well. It chooses `display.anti_aliasing`, `display.anisotropic_filtering`, `display.shadow_resolution`, `display.per_pixel_lighting`, `display.model_detail`, `display.dynamic_lights`, `display.ambient_occlusion`, `display.soft_particles`, `display.alpha_coverage` and `display.smooth_lightmaps` where they are commented out; each of them set wins over it. Video Setup > Graphics > Preset. Refer to "Classic and Enhanced". |
| `display.anti_aliasing` | `display.graphics`'s | `HALO_ANTI_ALIASING` | The smoothing of jagged edges, which the Xbox did not have. `"off"`: none, as on the Xbox. `"fxaa"` or `"smaa"`: a pass over the 3D view after the game draws it. The HUD and the menus stay sharp. SMAA is the sharper and costs more. `"msaa2x"` or `"msaa4x"`: each pixel of the 3D view has that many samples (at most the GPU's), and is the mean of their light, not of their codes, so that thin bright edges keep their brightness: each sample made linear in the pass that drew them (Vulkan's local reads, Metal's tile shaders), the mean encoded again; a GPU with neither (Android's Vulkan, Intel's and AMD's Macs) averages the codes. On a computer `"smaa"` looks as good as MSAA for much less of the GPU, and `display.temporal_aa` better still (the menu marks SMAA as BEST there); MSAA is best on phones, whose tile GPUs resolve it in tile memory, and in VR, whose eyes have no pass (the menu marks MSAA 2X there). An older version's `"msaa8x"` is read as `"msaa4x"`, and config.toml is written so. Each combines with `display.supersampling`, at its resolution. The older `"ssaa2x"` (twice the pixels each way, with no pass) is read as `"off"` with `display.supersampling = 2.0`, and config.toml is written so; on Android, macOS and iOS, where it drew no supersampling, as `"off"` alone. On iOS and Android `display.graphics = "enhanced"` gives `"msaa2x"`, which a phone's tile GPU resolves in its tile memory (port/ios/README.md). The VR mode's eyes have neither pass. A change applies from the next frame. Refer to "Anti-aliasing" in "What operates". Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.temporal_aa` | `"off"` (`"metalfx"` on a Mac, iPhone or iPad whose GPU has MetalFX's temporal scaler) | `HALO_TEMPORAL_AA` | A temporal technique over the 3D view: `"off"`, `"fsr"` (AMD FSR), `"dlss"` (NVIDIA DLSS) or `"metalfx"` (Apple MetalFX), at any render scale, the native one included (anti-aliasing alone). With any of them on, each window's 3D view is drawn with a sub-pixel jitter (a Halton (2, 3) sequence of 8; the HUD and menus never) and its motion since the frame before is found (`docs/temporal-aa.md`), which `debug.motion_vectors` shows. `"fsr"` (Vulkan: Linux, Windows, Android) upscales and antialiases the view with AMD FSR 4 where it can be, else AMD FSR 3.1's upscaler (`docs/temporal-aa.md`, "FSR 4"): FSR 4 is AMD's own, from the FidelityFX SDK's signed Vulkan DLLs (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`), which the Linux x86-64 and Windows releases carry in a folder `fsr4` beside the game's executable (the Linux release's `lib/openh1/fsr4`; `HALO_FSR4_DIR` names another); on Linux the build's `libffx_vk_linux.so` (ffx-vk-linux) loads them. AMD's DLLs decide which GPUs get FSR 4 (the log says which version): the Radeon RX 9000 series (FP8), the RX 7000 and RX 6000 series and the Ryzen AI Max (INT8), and the Ryzen AI 300 and 400 series' and Ryzen Z2's GPUs (a smaller INT8 model). FSR 3.1 upscales on every other GPU, and whenever anything of FSR 4 fails, its picture included: where FSR 4's output comes out black where the view is lit (a check of a few samples in the first frames), it is let go of for the run. `HALO_VULKAN_NO_FSR4=1` as without the DLLs. The view is drawn at `display.render_scale`'s fraction, FSR builds it at the display's resolution, and the tone map, Panini pass, HUD and menus are drawn after it at the display's resolution; `display.anti_aliasing` is off while it is on. `"metalfx"` (Metal: macOS, iOS) does the same with Apple MetalFX's temporal scaler. `"off"`: the frames and the work exactly as before. Not in the VR mode's eyes. Settings > Video > Frame Rate & Sync > Upscaler, where the renderer has FSR. |
| `display.frame_generation` | `"off"` | `HALO_FRAME_GENERATION` | A frame generated between each two the game draws, presented between them, for up to twice the frames on screen. `"off"`; `"dlss"`, NVIDIA DLSS Frame Generation (Vulkan on Linux and Windows, an RTX 40 or later, through the DLSS add-on's module, NVIDIA's runtime beside it). It reads `display.temporal_aa`'s motion and depth, so it runs while a technique is on; the frame before the HUD is given too, so the HUD is never warped. The generated frame is presented as soon as it is drawn and the drawn frame half a drawn frame's interval after it (with vsync, a refresh each): the game's own frames, their input and latency are as before, the drawn frame shown about half a frame later. With `display.hdr` the frame and the frame before its HUD are generated from their HDR10 (PQ) encoding, the display-ready signal NVIDIA asks for (not with scRGB's output). Not in split screen, with battery saver's intervals or in VR (the frames presented as before). The log says every 5 seconds the frames drawn and shown a second (`docs/temporal-aa.md`, "Frame generation"). Settings > Video > Frame Rate & Sync > Frame Generation, where it can run. |
| `display.temporal_aa_sharpness` | `0.8` | `HALO_TEMPORAL_AA_SHARPNESS` | How much `display.temporal_aa = "fsr"` or `"metalfx"` sharpens, `0` to `1`: AMD FSR's own sharpening (RCAS, the SDK's sharpness), part of the upscale, before the tone map; MetalFX's output goes through the same RCAS (ported to Metal) on its way to the screen. It offsets the softness of a render scale below 1. `0` none (the pass is not run). DLSS ignores it. Settings > Video > Frame Rate & Sync > Sharpness (Off, 0.1 to 1). |
| `display.supersampling` | `1.0` | `HALO_SUPERSAMPLING` | Desktop builds (Linux, Windows, macOS), not iOS or Android. The game draws its targets the size of the screen (the 3D view, the HUD, the menus) at this many times the display's resolution in each direction, 1.0 to 2.0, and the last pass scales the frame down by its area: each pixel the mean of the light of the frame's pixels under it, not of their codes, so thin bright details (sparks, plasma, lit edges) keep their brightness (2.0 averages each 2x2). 1.5 at 2560x1440 draws 3840x2160, 2.25 times the pixels; 2.0 four times. Each target's pixels are its size times the scale, rounded. `display.anti_aliasing`'s pass (FXAA, SMAA) or samples (MSAA) are drawn at the larger resolution, before the HUD, and the HUD over them; then the whole frame is scaled down. Values outside 1.0 to 2.0 are brought inside (the log says so). The supersampling drawn is the most of this, an older `"ssaa2x"`'s 2.0 and `display.panini`'s, at most as many pixels as the GPU's largest target has (the log says what it draws: `screen: ... drawn at ..., supersampled ...`). Not with `display.resolution_scaling = "original"`, which draws 640x480. Settings > Video > Advanced Graphics > Render Resolution, whose 125% to 200% are `display.supersampling`'s 1.25 to 2.0 (and Xbox 640x480 `display.resolution_scaling = "original"`). A change applies from the next frame. |
| `display.prepare_shaders` | `true` | `HALO_PREPARE_SHADERS` | `true`: as a map loads, its first frame is drawn unseen through every shader its tags hold, in each way the game's code draws them, so that the renderer makes their shaders and pipelines during the loading screen, not in play; each of the map's other structures' own walk, recorded into the map's record (as the first start's pass switches to it for a stock map's, else as the game first switches to it), is played back with it, so that a load zone's switch has nothing to make (`port/assets/render/README.md`, "A map's enumeration"). `false`: each is made the first time a draw needs it, which the draw waits for. |
| `display.interpolation` | `true` | `HALO_INTERPOLATION` | `true`: one frame for each refresh of the display. `false`: 30 frames each second, as on the Xbox. Refer to "Frame rate". |
| `display.menu_cursor` | `"on"` | `HALO_MENU_CURSOR` | The menus' pointer for the mouse (Settings > Controls > Menu Cursor): `"on"` for the game's blue arrow, as tall a part of the screen as Halo PC's at any resolution, or `"off"` for the system's pointer. The old `"small"`, `"medium"`, `"large"` and `"extra_large"` still work; `"medium"` is the same as `"on"`, and the others keep their heights while the size is 1. Linux, Windows and macOS. Refer to "Controls". |
| `display.menu_cursor_scale` | `1.0` | `HALO_MENU_CURSOR_SCALE` | The menus' blue arrow this many times Halo PC's size (Settings > Controls > Menu Cursor > Size), from 0.1 to 64, at most 2048 pixels tall. Linux, Windows and macOS. |
| `display.menu_scroll_speed` | `1` | `HALO_MENU_SCROLL_SPEED` | With GOAT H1's menus (`display.goat_menus`): the rows GOAT Settings' list moves for each notch of the mouse wheel, `1` to `5` (its table's `wheel`, the `goat.menu.wheel` binding). Settings > System > Menus > Menu Scroll Speed sets it. Linux, Windows and macOS. |
| `display.menu_smooth_scroll` | `true` | `HALO_MENU_SMOOTH_SCROLL` | With GOAT H1's menus (`display.goat_menus`): their lists and tabs glide by the pixel as the wheel or the d-pad scrolls them (`port/linux/game/menu_scroll.c`). `false` moves them at once, for less motion. Settings > System > Menus > Smooth Scrolling sets it. |
| `display.direct_camera` | `true` | `HALO_DIRECT_CAMERA` | (Off for every player in a Pro 2v2 Classic game, whatever this says, as its host's word: refer to "PRO 2V2"; the setting is left as it is.) `true`: in first person, on foot, the view points where the player aims in each frame, not where the last tick left it; and (not in the VR mode) the view stands where the newest step left the player, and the gun and hands show the newest step's pose (a shot, a step, a reload seen 33 ms sooner). In a vehicle's seat (first or third person, not in the VR mode) the vehicle, its riders and the view from it are drawn as the vehicle's newest step left it, the view aimed where the player aims. On Android and iOS too, with the touch controls' swipe and gyroscope. Refer to "Frame rate". |
| `display.fov` | `0.0` | `HALO_FOV` | The view's field of view on foot, in degrees across at 16:9, from 20 to 150, or to 160 with `display.panini` on (150 while it is off). `0`: the stock view. A seat seen in first person (a passenger's, the Shade's turret) takes it too; the third-person seats take `display.vehicle_fov`'s. Video Setup's Field of View is a slider through Default and 80 to 160, with a field to type any from 20 to 160 (Enter keeps it). Refer to "Field of view". |
| `display.scale_scoped_fov` | `false` | `HALO_SCALE_SCOPED_FOV` | How far a scope zooms at a field of view other than the stock one (`display.fov`, `display.vehicle_fov`). `false`: as the Xbox did, every zoom level is the weapon's own angle (the stock view over its magnification), whatever the player's view is. `true`: each zoom level magnifies the player's view as much as the Xbox's magnifies the stock view: the tangent of half the zoomed angle times the tangent of half the player's angle over the stock one's, so the reticle's scale and the scope's picture keep together. Classic and Enhanced both leave it off. First Person's Scoped Field of View (XBOX or SCALED), under Vehicle Field of View. Refer to "Field of view". |
| `display.vehicle_fov` | `"default"` | `HALO_VEHICLE_FOV` | The view's field of view in a vehicle's seat seen in third person (a driver's, a gunner's, a passenger's with `display.passenger_third_person`), and getting in and out of it. A seat seen in first person (a passenger's, the Shade's turret) takes `display.fov`'s, as on foot. `"default"`: the stock view, the reticle at its stock size. `"match"`: `display.fov`'s. A number (`110`, unquoted or quoted): degrees across at 16:9, from 20 to 160, as `display.fov` reads it (above 150 with `display.panini` on; another number, the stock view). Getting in or out, or changing between a first-person and a third-person seat, the view eases between the two in half a second. First Person's Vehicle Field of View is a slider through Default, Match and 80 to 160, with a field to type any from 20 to 160. Refer to "Field of view". |
| `display.panini`, `display.panini_vertical` | `0.0`, `0.0` | `HALO_PANINI`, `HALO_PANINI_VERTICAL` | The 3D view drawn through the Panini projection at this strength (Panini's d, `0` to `1`; `0`: off, the flat view as ever), and its vertical compression (s, `0` to `1`). First Person's Panini Projection (Off, 0.25 to 1) and Panini Vertical, sliders with a field to type any from 0 to 1. Not in the VR build. Refer to "Field of view". |
| `display.draw_distance` | `1024.0` | `HALO_DRAW_DISTANCE` | How far the world is drawn: the far clip plane, in world units (about 3 m each), from `1024` (the game's own) to `10000`. Drawing alone: the simulation, the AI's sight and the network are the same at any distance. A fog that is whole nearer still ends the view there. A far clip a script or the console sets (`rasterizer_far_clip_distance`) nearer than 1024 is kept; otherwise the farther of the two. First Person's Draw Distance is a slider through Default and 1536 to 10000, with a field to type any from 1024 to 10000. Refer to "Draw distance". |
| `display.viewmodel_fov` | `0.0` | `HALO_VIEWMODEL_FOV` | The first-person weapon's and hands' field of view, in degrees across at 16:9, from 20 to 150. `0`: the weapon's stock view, also when `display.fov` widens the world. First Person > Weapon & Body's Weapon Field of View is a slider like Field of View's. Refer to "Field of view". |
| `display.viewmodel_offset_x` | `0.0` | `HALO_VIEWMODEL_OFFSET_X` | The first-person weapon and hands moved right (negative: left) along the view, in centimeters, from -20 to 20, for every weapon; with `display.viewmodel_fov`, as far on the screen as at the stock angle (the move is multiplied by the ratio of the angles' tangents). `0`: where the game draws them. Only this machine's drawing changes; not in the VR mode. First Person > Weapon & Body > Weapon Position's HORIZONTAL is a slider (-20 to 20, any value between typed). Refer to "Field of view". |
| `display.viewmodel_offset_y` | `0.0` | `HALO_VIEWMODEL_OFFSET_Y` | The same, up (negative: down), as far on the screen at any `display.viewmodel_fov`: Weapon Position's VERTICAL. |
| `display.viewmodel_offset_z` | `0.0` | `HALO_VIEWMODEL_OFFSET_Z` | The same, forward, away from the view (negative: closer; the weapon's near plane comes as much closer), the same centimeters at any `display.viewmodel_fov`: Weapon Position's DEPTH. |
| `display.viewmodel_pitch`, `display.viewmodel_yaw`, `display.viewmodel_roll` | `0.0` | `HALO_VIEWMODEL_PITCH`, `_YAW`, `_ROLL` | The first-person weapon and hands turned, in degrees from -15 to 15, about the middle of their nodes: the muzzle up, the muzzle right, the top to the right (negative: the other way). Drawn only, with the move above; the aim and the reticle stay. First Person > Weapon & Body > WEAPON POSITION's PITCH, YAW and ROLL. |
| `display.viewmodel_weapon."<tag path>"` | none | none | A weapon's own offsets, added to the ones above (the sums held at their ranges): a table of `x`, `y`, `z` (centimeters), `pitch`, `yaw` and `roll` (degrees) for the weapon of that tag path, any case, `/` for `\`, so a modded map's weapons have theirs too: `[display.viewmodel_weapon."weapons\\pistol\\pistol"]`. Set in a game from the pause menu's Settings, First Person > Weapon & Body > WEAPON POSITION's THIS WEAPON rows, for the weapon held (RESET THIS WEAPON takes its table out); every local player's weapon takes its own. |
| `display.lowered_reticle` | `false` | `HALO_LOWERED_RETICLE` | `true`: the reticle is drawn below the middle of the view, as Halo 2's and Halo 3's are, and the view looks that much above the aim, so shots go where the reticle points. On foot and in a seat, first or third person; a scope's zoom brings it back to the middle. Only this machine's view changes; not in the VR mode. First Person's LOWERED RETICLE. Refer to "Field of view". |
| `display.lowered_reticle_amount` | `10.0` | `HALO_LOWERED_RETICLE_AMOUNT` | With `display.lowered_reticle`, how far below the middle the reticle is, in percent of the view's height, from 0 to 30 (about 9 is Halo 2's, 11 Halo 3's). First Person's RETICLE LOWERED BY is a slider (1 to 25, any of 0 to 30 typed). |
| `display.headshot_indicator` | `false` | `HALO_HEADSHOT_INDICATOR` | A red dot in the stock pistol's and sniper rifle's reticle when the shot, with the game's autoaim, would hit the head of the aim assist's target (red reticle or not), in place of the sniper rifle's own; only with `display.high_res_hud`. Not on a map's own weapons or reticles. First Person's HEADSHOT INDICATOR. |
| `display.viewmodel_visible` | `true` | `HALO_VIEWMODEL_VISIBLE` | `true`: the first-person weapon, hands and what is attached to them are drawn. `false`: they are not; firing, animation, sound and lights go on, and other players' models are drawn. |
| `display.passenger_third_person` | `false` | `HALO_PASSENGER_THIRD_PERSON` | Third-person view for the Warthog's passenger and the Scorpion's four passengers. Uses the gunner's camera on the Warthog and the driver's on the Scorpion, within the passenger's firing arc. Smooth entry and exit; weapon zoom is disabled while riding. The reticle follows the shot's centre ray. Local view only. In the campaign and co-op only: not in multiplayer, where seeing around the vehicle would be an advantage. Never in VR, which stays in first person in every seat. |
| `display.viewmodel_shield` | `false` | `HALO_VIEWMODEL_SHIELD` | `true`: the energy shield's flare is drawn on the first-person arms too, as on the body, with the unit's own shield shader, kept closer to the arms than to the body. The stock game draws it on the body only. The flare is the shield's hits: it shows as the shield takes damage and fades over the next second or two (the unit's recent shield damage), so a full shield that nothing hits shows none, on the arms as on the body. An overshield stays lit on the arms with `display.overshield_effect` (OVERSHIELD, on the same screen). |
| `display.first_person_legs` | `true` | `HALO_FIRST_PERSON_LEGS` | `true`: your own body is drawn in first person but its head and arms, with its shadow, so you see your chest, belly and legs when you look down, moving as the body's animation moves them, its feet where they stand; its lower body stays planted as you turn and faces the way you walk, on your screen alone. Refer to "Field of view". |
| `display.shield_color` | `default` | `HALO_SHIELD_COLOR` | Your energy shield's flare as this machine draws it: `default` (the shield's own) or a multiplayer armor color (`white`, `black`, `red`, `blue`, `gray`, `yellow`, `green`, `pink`, `purple`, `cyan`, `cobalt`, `orange`, `teal`, `sage`, `brown`, `tan`, `maroon`, `salmon`), whatever the armor's, on the body and, with `display.viewmodel_shield`, on the first-person arms. The shield's own shader is drawn with its two colors replaced at their brightness; the flare is added to what is behind it, so `black` is drawn a faint grey. Only this machine sees it. |
| `display.spartan_link` | `"medium"` | `HALO_SPARTAN_LINK` | The Spartan link: live feeds of your living teammates' views beside the motion tracker (up to four), shown and hidden with `controls.spartan_link` (B; a controller's D-pad Down in the stock layouts); co-op and team games only, not Pro 2V2 nor a team game whose host turned it off (`game.spartan_link`). `"small"`, `"medium"` or `"large"` feeds; `"off"`: the key does nothing. FEED SIZE in Settings > Interface > Spartan Link. Refer to "Spartan link". |
| `display.spartan_link_position` | `"bottom"` | `HALO_SPARTAN_LINK_POSITION` | Where the Spartan link's feeds are: `"bottom"`, in a row beside the motion tracker; `"top"`, hung from the view's top edge between the HUD's panels. POSITION in Settings > Interface > Spartan Link. |
| `display.spartan_link_stats` | `true` | `HALO_SPARTAN_LINK_STATS` | The teammate's name, shield and health under each Spartan link feed; false, the feeds alone. TEAMMATE STATS in Settings > Interface > Spartan Link. |
| `display.spartan_link_shown` | `false` | `HALO_SPARTAN_LINK_SHOWN` | Whether your Spartan link is on: the key turns it on and off and it stays so from game to game (each player profile's own). SPARTAN LINK in Settings > Interface > Spartan Link. |
| `display.spartan_link_hint` | `false` | `HALO_SPARTAN_LINK_HINT` | Whether the Spartan link's key has been shown to this player profile (once, beside the motion tracker, in its first game that has the link). |
| `display.hd_effects` | `true` | `HALO_HD_EFFECTS` | `true`: stock effects (the Assault Rifle's first-person muzzle flash and the blood's decals and particles) are drawn from sharper redraws, 4x, made once from the player's own maps and kept in the data folder's `hd_effects` (11.2 MB of textures for the flash, 23.7 MB for the blood). A mod's bitmap of the same effect, or a map's own one, is drawn instead. `false`: the maps' own bitmaps. Video's ADVANCED GRAPHICS, HD EFFECTS. |
| `display.mcc_import` | `true` | `HALO_MCC_IMPORT_ON` | `true`: what Online › MCC Packages' IMPORT FROM MCC built from the player's own MCC install (weapon and vehicle textures baked from MCC's preview meshes at up to 2048, the Spartan's armor from its own textures in our layout, their `.normal.png`/`.orm.png` material maps, MCC's English dialogue as Ogg Vorbis at 44.1 kHz, q6), kept in the data folder's `mcc_import`, is drawn and played under every mod, a bitmap only over the map's stock one (its pixels' CRC). `false`: the maps' own. Nothing of MCC's ships; `port/assets/mcc_import/mcc_import.json` holds only the fits (`docs/mcc-import.md`). A test run imports as its first map loads with `HALO_MCC_IMPORT=<mesh words or all>` (`HALO_MCC_IMPORT_VOICES=1` for the dialogue too). |
| `display.high_res_hud` | `true` | `HALO_HIGH_RES_HUD` | `true`: the HUD (meters, counters, panels and their outlines, reticles, waypoints, scopes, the message icons and their pictures of the weapons, the reticle's warnings, the multiplayer icons) is drawn from the high-res assets in `port/assets/hud`, 4x the size of the maps' bitmaps: Aerocatia's and Jessie's art from Halo PC Restored (`port/assets/hud/NOTICE.md`); the motion sensor and the health meter's base, which it has no larger, from redraws at 8x. Another language's text (the message icons' words, the warnings, the seat plates) is upscaled from its maps' own pixels without changing their layout. `false`: the maps' own bitmaps. |
| `display.hud_button_style` | `classic` | `HALO_HUD_BUTTON_STYLE` | Gameplay controller icons while High-Res HUD is on: `classic` (the Xbox's flat faces, their letters cut out: Aerocatia's and Jessie's stencils from Halo PC Restored), `gems` (shaded Xbox faces), or `menu_gems` (Dark Gems). |
| `display.menu_pictures` | `true` | `HALO_MENU_PICTURES` | `true`: the menus' small pictures of the missions and the multiplayer maps (ui.map's 140x114 `sp_levels` and `mp_map_grafix`) are drawn again, sharp, from the player's own maps, once, as the main menu first shows ("Preparing menu pictures", about a second each), and kept in the data root's `menu_pictures/` ("Menu pictures"). `false`: the originals. |
| `display.high_res_text` | `true` | `HALO_HIGH_RES_TEXT` | `true`: the menus', HUD's and console's text is drawn with the fonts in `port/assets/fonts` (Cyborg Interface Gothic by fizzy, in place of the maps' Interstate, Overpass for the few characters it lacks; Hack, a monospaced font, in place of the console's bitmap font) at the resolution the game draws at, laid out where the game puts it, each run of text with the font's own spacing; the menus' titles are drawn from the high-res pictures in `port/assets/titles`, and the controller button icons from those in `port/assets/buttons`. `false`: the maps' bitmap fonts, titles and button icons. |
| `display.high_res_text_fit` | `false` | `HALO_HIGH_RES_TEXT_FIT` | `true`: with the high-res text, a run of text the font sets much wider than the map's font tag (more than a tenth of the font's ascent closer each character would take, such as a digit before Cyborg Interface Gothic's degree sign, a whole em wide) has its characters that much closer, then its widest gaps between letters narrowed, no lower than its narrowest, until it fits the room the game gives it (`source/rasterizer/rasterizer_text.c`). `false`: such a run is laid with the font's own spacing, centred on the tag's, its overflow over the space either side. |
| `display.shadows` | `"classic"` | `HALO_SHADOWS` | The objects' shadows on the level: `"classic"` as the game draws them, or `"ray_traced"`, traced by the GPU's ray queries through the objects' collision shapes, in the same direction and darkness, soft at the edges, with none of the classic shadows' work on the processor (`docs/world-ao.md`, "Ray-traced shadows"). Vulkan where the device has `VK_KHR_ray_query`; `"classic"` elsewhere, Metal included. Video Setup > Frame Rate & Sync > Ray Traced Shadows, shown where it can be drawn. |
| `display.rt_reflections` | `false` | `HALO_RT_REFLECTIONS` | Reflections traced by the GPU's ray queries in place of the shiny surfaces' fixed cube maps (the level's reflection pass, models with a reflection cube map lit for each pixel, water, the level's glass), through the game's own masks, fresnel and tint: the traced color (the hit's base map times its lightmap) stands in for the cube map's texel alone, the cube map where a ray leaves the scene, fading to it toward 25 world units. Mirror-like rays along the game's own reflection vector (bump maps included); a model's material roughness keeps the cube map above 0.35. Vulkan where the device has `VK_KHR_ray_query`; the cube maps elsewhere, Metal included. Best with `debug.rt_render_geometry` (`docs/rt-plan/2-reflections.md`). |
| `display.contact_shadows` | `true` | `HALO_CONTACT_SHADOWS` | Small, sharp shadows where the objects meet the level (under their feet, against a wall), beside the classic shadows: from each pixel of the level inside a caster's volume (the classic shadows' casters, the 48 largest on screen), 12 steps over half a world unit toward its light (its classic shadow's direction), each projected into the depth; a step behind what the depth holds by less than a quarter of a world unit shadows the pixel. Fades out from 8 to 20 world units away; the same each frame, no history. Where a classic shadow falls too, the pixel keeps the darker of the two, not both (the light is taken before the classic receivers, and the pass after them keeps the lesser of what they left and that light times its shadow). Not drawn where `display.shadows` is `"ray_traced"`. Vulkan; Metal draws none yet (`docs/dynamic-shadows-plan.md`, stage 2). Settings > Video > Advanced Graphics > Contact Shadows. |
| `display.shadow_resolution` | `display.graphics`'s | `HALO_SHADOW_RESOLUTION` | The size of the maps that the shadows of the objects are drawn in, in pixels each way: `128`, `256`, `512` or `1024` (other values go down to one of these). The game draws the shadow of each object into a map of 128x128 pixels, blurs it and projects it onto the ground. On a large screen, the edges of these shadows show steps that move when the object moves. A larger map makes the edges smooth; the blur is made wider to match, so the shadows are as soft as on the Xbox. Each doubling adds two passes of the blur, which up to `512` are drawn once a frame for all the objects (the shadow atlas: 2048x2048 at `512`, two of them, and nine maps, 41 MB of the GPU's memory; 10 MB at `256`). `128`: as on the Xbox. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.menus` | `"pc"` | `HALO_MENUS` | `"pc"`: the PC version's menus, from the files in `port/assets/menus` and a `menus` folder next to `config.toml`. Refer to "Menus". `"xbox"`: the Xbox's menus. |
| `display.menu_engine` | `"new"` | `HALO_MENU_ENGINE` | What runs the PC menus' generated screens (`port/assets/menus`, with `display.menus = "pc"`). `"classic"`: the game's widgets, built from the menus' files (`game/menu_tags.c`). `"new"`: the port's menu engine (`game/menu_engine.c`), from the menus' model (`port/assets/menus/model`), drawn with the same pictures, text and sounds; the in-game pause menu stays the game's. Refer to `docs/menu_engine.md`. Interface's MENU ENGINE row sets it, from the next screen opened. |
| `display.goat_menus` | `true` | `HALO_GOAT_MENUS` | Settings in the GOAT layout, with `display.menu_engine = "new"`: one screen (`port/assets/menus/screens/goat_settings.xml`) whose tabs (DISPLAY, GRAPHICS, AUDIO, CONTROLS, GAMEPLAY, ACCESS, SYSTEM) gather the rows of Settings' tabs and pages (`port/assets/menus/model/goat_settings.xml`, from `tools/port_settings.py`'s `GOAT_TABS`). Left and right change a row in place, A opens a row's page, Y (APPLY) keeps the changes and B lets go of them. `false`: Settings' own tabs and pages. Refer to `docs/menu_screens.md`. |
| `input.menu_repeat_delay` | `500` | `HALO_MENU_REPEAT_DELAY` | With GOAT H1's menus (`display.goat_menus`): how long a held stick in the menus, or a held D-pad on the screens `source/interface/ui_widget.c` draws, waits before it repeats, in milliseconds (`150` to `2000`). A stick no longer posts again each time one axis wavers across its threshold. Without them, the stock repeats (`source/interface/event_manager.c`'s `event_manager_port_stick_pace`). |
| `input.menu_repeat_speed` | `10` | `HALO_MENU_REPEAT_SPEED` | With GOAT H1's menus: how many times a second a held stick, or a held D-pad on the screens `ui_widget.c` draws, repeats after `input.menu_repeat_delay` (`2` to `30`) (`port/linux/src/port_config.c`'s `menu_repeat_milliseconds`). Without them, the stock repeats. |
| `display.safe_area` | `100` | `HALO_SAFE_AREA` | The part of the screen, in percent of its width and height (`85` to `100`), that the menus and the HUD keep inside, for a TV that cuts off its picture's edges (overscan). `100` is the whole screen (a monitor's); `90` a TV's usual safe area. The menus are scaled to fit inside it and the HUD's corners moved in to it (port/linux/game/safe_area.inc). Settings > Video > Display > Safe Area sets it, with `display.goat_menus` on. |
| `display.menu_pins` | `""` | `HALO_MENU_PINS` | The rows pinned in GOAT Settings (`display.goat_menus`), listed in its PINNED tab, which is shown only while a row is pinned: their ids (`"<page>:<key>"`, the row's page's screen and its key there) split by spaces, in the order pinned. R3, or a click on a row's pin mark, pins the row or unpins it, and is written at once. |
| `display.menu_language` | `"maps"` | `HALO_MENU_LANGUAGE` | The PC menus' language. `"maps"`: the language of the Custom Edition whose `loc.map` is in `custom_maps` (English without one). `"english"`: English. The port's own lines are English. With GOAT H1's menus (`display.goat_menus`), Settings > System > Language > Menu Language sets it. |
| `display.player_names` | `"all"` | `HALO_PLAYER_NAMES` | In multiplayer, whose names are drawn above their heads: `"all"`, `"allies"`, `"enemies"` or `"none"`. An ally's name is drawn above the triangle the game shows over teammates. An enemy's name shows only within the motion sensor's reach, while the enemy is in sight and not camouflaged, so it never shows where an enemy hides. The gametype's motion tracker setting also applies: no names if it shows no players, only allies' if it shows only friends. |
| `display.player_name_scale` | `0.75` | `HALO_PLAYER_NAME_SCALE` | How large the players' names are drawn: `1.0` is three quarters of the size of the HUD's text, from `0.25` to `4`. With high-res text, the letters are drawn from distance fields at any size, so they stay sharp. |
| `display.perf_overlay` | `"off"` | `HALO_PERF_OVERLAY` | The performance overlay, in the corner `display.perf_overlay_corner` names (the bottom right by default). `"simple"`: the frames drawn a second, averaged over half a second (green at 30 and over, red under it), as the console's `display_framerate true` draws it; with `display.frame_generation` presenting frames, the frames drawn and the frames shown a second (`54 drawn / 108 shown`: the generated ones counted as they are presented). `"detailed"`: above it, the frame's time and the GPU's (the backend's timestamps), the render thread's, the wait for the display and the game thread's milliseconds a frame over the last half second, and the 1% low over the last 10 seconds. PERFORMANCE OVERLAY in Settings > Video > Frame Rate & Sync > Performance Tools. An older version's `display.show_fps` or `display.show_frame_rate` set to `true` reads as `"simple"`. Refer to "Frame rate". |
| `display.perf_overlay_corner` | `"bottom_right"` | `HALO_PERF_OVERLAY_CORNER` | The performance overlay's corner: `"bottom_right"` (where the console's `display_framerate` draws it), `"bottom_left"`, `"top_right"` or `"top_left"`. The frame rate sits in the corner, the detailed view's times beside it, toward the middle; the other corners share the HUD's (the motion tracker, the ammo, the shield). OVERLAY CORNER in Settings > Video > Frame Rate & Sync > Performance Tools, with `display.goat_menus` on, dimmed while PERFORMANCE OVERLAY is OFF. |
| `display.benchmark_pacing` | `"uncapped"` | `HALO_BENCHMARK_PACING` | The built-in benchmark's frame pacing (BENCHMARK PACING and RUN BENCHMARK in Settings > Video > Frame Rate & Sync > Performance Tools, or `halo --benchmark [uncapped\|settings]`: `port/linux/game/benchmark.c`). `"uncapped"`: vsync, variable refresh and the frame cap off for the run (a cap of 1000), what the computer can draw; `"settings"`: as they are set, what you see as you play. The benchmark plays a fixed minute of `display.benchmark_map` with `display.benchmark_bots` bots and `display.benchmark_player`'s player (a fixed seed), refuses a match that is frozen or not being fought, writes `benchmarks/<date>_<time>-<map>.txt` beside `reports/` (the average, the 1% and 0.1% lows by frame count, the frame time's percentiles and their P1 to P99 spread, the GPU's and the CPU's time a frame, under PresentMon's names where it has one, what held the frames back, the settings and the computer) and shows its results screen (`screens/benchmark.xml`, the new menus'). |
| `display.benchmark_map` | `"bloodgulch"` | `HALO_BENCHMARK_MAP` | The map the built-in benchmark plays (BENCHMARK MAP in Settings > Video > Frame Rate & Sync > Performance Tools, which lists the stock multiplayer maps in the maps folder): a stock multiplayer map's name; another plays Blood Gulch. The results' file is named after it and its Scenario line names it. |
| `display.benchmark_bots` | `40` | `HALO_BENCHMARK_BOTS` | The bots in the built-in benchmark's match (BENCHMARK BOTS), at most as many as its map takes: 40 on the big maps (Blood Gulch, Sidewinder, Death Island, Infinity, Timberland, Danger Canyon), 32 on Ice Fields and Gephyrophobia, 24 on Boarding Action, 16 on Hang 'Em High, Damnation, Derelict and Chiron TL-34, 12 on Battle Creek, Chill Out, Prisoner and Rat Race, 8 on Wizard and Longest (`benchmark.c`'s `benchmark_maps`). The results say how many played, and how many were asked for when the map took fewer. |
| `display.benchmark_player` | `"bot"` | `HALO_BENCHMARK_PLAYER` | The player the built-in benchmark measures (BENCHMARK PLAYER): `"bot"`, a bot of its own that plays as the others do (`debug.bot_player` with `debug.bot_player_skill`, at the benchmark's normal skill), deciding at the game's ticks from its own seeded random numbers, so a run plays the same at any frame rate; `"scripted"`, the scripted walker of earlier results (`debug.test_input` `bot:1`), which turns by each frame's time and so plays a little differently each run, to compare with them. The results name it. |
| `display.hide_hud` | `false` | `HALO_HIDE_HUD` | `true`: the HUD, the reticle, the clock, the teammates' marks and the names over the players are hidden, for clean footage and screenshots. The Hide HUD key (`controls.hide_hud`, F3) shows and hides them in a game, and its choice lasts over map loads; this setting is the state as the game starts. The HUD's sounds stay, and scripts still hide the HUD in cutscenes. No Settings row (Interface has no room); its key is HIDE HUD in Settings > Controls > Key Bindings, ACTIONS. |
| `display.match_timer` | `false` | `HALO_MATCH_TIMER` | `true`: a multiplayer game draws its clock at the bottom right, counting up from the game's first tick, which the items' respawn periods count from too: a weapon is back on the map at every multiple of its period on the clock. In the campaign and co-op it is the mission's timer: the level's game time, which stops while the game is paused and which a checkpoint's revert takes back. Hidden in cinematics. MATCH TIMER in Settings > Interface, under HUD. |
| `display.text_chat` | `true` | `HALO_TEXT_CHAT` | Show the text chat of network games (Settings > Network Setup > Multiplayer HUD > TEXT CHAT). `false` hides its lines, and its keys and a controller's D-pad Up open nothing. Refer to "Text chat". |
| `display.chat_style` | `"colors"` | `HALO_CHAT_STYLE` | The text chat's colours (Settings > Network Setup > Multiplayer HUD > CHAT TEXT): `"colors"`, the player's name in their team's colour and the text a pale blue; `"white"`, all of it white, as Custom Edition. |
| `display.movies` | `false` | `HALO_MOVIES` | `true`: the game plays the Xbox's Bink movies from the game data's `bink` folder (`bink/intro.bik` as it starts, `attract1.bik` to `attract3.bik` on a main menu left idle, `credits.bik` after the campaign; the language's own, `intro_de.bik` and the rest, first), decoded by FFmpeg's Bink decoders in the game (`port/linux/src/bink_ffmpeg.c`, `port/third_party/ffmpeg`). Any button or key skips the intro. No movies ship with OpenH1: they come from your own copy of the Xbox game's disc, and a missing one is skipped. `false` (the default) goes straight to the menus. The first start extracts the `bink` folder with the maps from the disc image (`src/xiso.c`; a disc without it has none), and writes where the image was in `disc_image.txt` beside them; a data root with no movies has them copied from that image, in the background, when the setting is on (`src/bink_import.c`), or else wants the disc's `bink` folder put beside `maps`. STARTUP MOVIES in Settings > Video, under Display. |
| `display.scoreboard_team_layout` | `"teams"` | `HALO_SCOREBOARD_TEAM_LAYOUT` | How the multiplayer scoreboard (hold BACK, or tab) lists a team game's players. `"teams"`: a column for each team, red on the left and blue on the right. `"score"`: all the players in order of score. With more players than fit, the mouse wheel and Page Up / Page Down scroll the scoreboard. |
| `display.scoreboard_background` | `true` | `HALO_SCOREBOARD_BACKGROUND` | `true`: the multiplayer scoreboard (hold BACK, or tab) has a panel behind its text, for clearer text. |
| `display.scoreboard_background_color` | `"6, 20, 48, 190"` (the menus' dark blue) | `HALO_SCOREBOARD_BACKGROUND_COLOR` | The color of the scoreboard's panel: `"red, green, blue, alpha"`, each from `0` to `255`. Alpha `0` is see-through, `255` is solid. |
| `display.anisotropic_filtering` | `display.graphics`'s | `HALO_ANISOTROPIC_FILTERING` | Textures seen at a grazing angle (floors, walls, terrain) are sampled along the angle from finer mip levels, so they stay sharp; the Xbox game asks for none. `0` or `1`: as on the Xbox. `2`, `4`, `8` or `16`: at most that many samples (at most the GPU's); `4` keeps most of `16`'s sharpness at less cost on slower GPUs. It applies to the textures of the map that have mip levels and are filtered linearly (base, detail, bump and environment maps; lightmaps have no mip levels), not to what the game renders, such as the water's ripples. With Vulkan (Linux, Windows, Android), only where the GPU has `samplerAnisotropy`. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.latency_meter` | `false` | `HALO_LATENCY_METER` | `true`: in a network game, your round trip to the host in milliseconds at the top right of the screen, "Ping 45 ms" with four bars: green below 80 ms, yellow below 150, red from 150. The host shows "Max ping", its slowest player's. A player's machine that has heard nothing from the host for two seconds shows "Connection problem". The round trip includes each machine's wait for its next tick, so a LAN reads 15 to 35 ms. Not shown in the menus, after the game, in a co-op cutscene or when the host plays alone. The scoreboard's pings take the same colours, and show the round trips this machine times itself (the host: each player's; a player: their own), so they agree with the meter. Nothing more is sent. Only in config.toml, not in the menus. |
| `display.per_pixel_lighting` | `display.graphics`'s | `HALO_PER_PIXEL_LIGHTING` | `false`: the models (characters, weapons, vehicles, scenery) are lit at each vertex and the light is blended between them, as on the Xbox. The light across a curved surface then shows facets, and a point light that passes close lights only the vertices it reaches. `true`: the models are lit at each pixel by the same lights (the ambient light, two distant lights and two point lights), which changes their look. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.structure_culling` | `31` | `HALO_STRUCTURE_CULLING` | Which tests skip the triangles of the level (its walls, floors and terrain) that the camera cannot see before they are drawn, as bits added together: `1`, triangles outside the view; `2`, groups of triangles that all face away from the camera; `4`, single triangles that face away; `8`, smaller groups, so that more of them are skipped whole; `16`, the rooms nearest the camera first. Each test is conservative: the picture is the same, with fewer triangles drawn. `0`: the original walk, which draws every triangle of each visible room. The console's `structure_culling <bits>` changes it until the game quits, and `debug_structure_culling true` shows what was skipped (red: outside the view, blue: facing away). In the VR build the game culls once from the head's centre for both eyes, so the tests allow for them: they hold for every point within the farthest eye's distance from the centre, plus 3 cm the head may move before the late latch draws the frame (about 6 cm, in world units by `vr.world_scale`); the view's planes are the camera's own, moved out by that much, not a portal's, and there is no far plane (`game/vr_render.c`, `structure_culling_set_camera_radius`). |
| `display.model_detail` | `display.graphics`'s | `HALO_MODEL_DETAIL` | Which level of detail (of up to five) each model is drawn at. The game measures a model by its size in the lines of its 480-line screen, at any resolution, so at 1440 lines a model three times larger than the levels were made for is drawn as the Xbox drew it. `"stock"`: as on the Xbox. `"native"`: measured in the lines of the display (not supersampling's), so more detail is kept at a distance at high resolutions, and small far models that the Xbox left out are drawn. `"highest"`: measured as `"native"` for which models are drawn, and those drawn at their most detailed level. `"auto"`: `"native"`, on a display and in the headset's eyes in VR alike, so that a model close by at a high resolution is not drawn at the Xbox's coarse level. With either, a part that has no geometry at the level chosen draws its most detailed level below that has some, and a level made for close-ups (one for a size over 1000 pixels, as the top level of a10's cryotubes, the Master Chief lying in the tube) is drawn only where the Xbox drew it, at the model's size in its 480 lines. Models whose map gives one level (the trees and rocks of b30) do not change. Android renders at its drawable's native resolution, so `"native"` uses those pixels too. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.shield_glow` | `false` | `HALO_SHIELD_GLOW` | `true`: as a unit's energy shield flares (hit, charging, falling), it lights what is around it and itself, as a plasma bolt does, in the shield shader's own color (a Spartan's gold, an Elite's blue), rising and falling with the flare seen on the body. An ordinary dynamic light of the game's, drawn with a light definition the map has (`shield_glow.c`). Up to 8 units near the camera. Video Setup's Extra Effects screen sets it. In a network game, the host's `network.shield_effects` decides, unless it is `players` (each player's own). |
| `display.shield_glow_intensity` | `default` | `HALO_SHIELD_GLOW_INTENSITY` | The shield glow's reach and brightness: `default`, or `light_show` (three times as far, and at full strength from a third of the flare: a light is no brighter than full). The units glowing are those near any local player's camera, so each of a split screen's views has the same. Video Setup's Extra Effects screen sets it. In a network game, the host's `network.shield_effects` decides, unless it is `players` (each player's own). |
| `display.overshield_effect` | `true` | `HALO_OVERSHIELD_EFFECT` | `true` (the default): the overshield's flare rises up the body from the feet as it charges, with a soft edge (2 seconds, the charge's time from a full shield; 3 from a shield that was down; 2 from any other), then stays lit, whole, for as long as the overshield lasts, its energy moving at 30% of its speed, in its own color, whatever shield color its player chose: by `display.overshield_layer_color`, its top layer's as the HUD's shield meter shows it (green, 78, 253, 116, while the second layer lasts; red, the powerup's, 253, 78, 116, once only the first is left); the shield's own flares are not drawn over it, and its glow (`display.shield_glow`) rises and stays with it. With `display.viewmodel_shield` it comes up on the first-person arms as the rise reaches them. A hit on it plays what the projectile plays on an Elite's shield (its sound, sparks and light), when the map has that effect and it only shows and sounds. `false`: the overshield as the stock game draws it, with no flare of its own. Only this machine's drawing and sounds change (`overshield_effect.c`; the rise is a fade in the vertex shader, `d3d8_gl_set_height_fade`, which the Vulkan and Metal renderers do not draw yet: on the body the flare is lit whole from the charge's start, and on the arms it comes up over the rise). OVERSHIELD in Settings > Video > First Person > Weapon & Body sets it. In a network game, the host's `network.shield_effects` decides (`overshield` by default, which shows it to everyone), unless it is `players` (each player's own). |
| `display.overshield_layer_color` | `true` | `HALO_OVERSHIELD_LAYER_COLOR` | `true` (the default): the overshield's flare (`display.overshield_effect`), on the body, the arms and in its glow, is the color of the layer the HUD's shield meter shows on top: green while the second layer lasts (a shield past 2), then red, the powerup's, once only the first is left (the meter's further layers, yellow and purple, past 3 and 4). `false`: red throughout. Only this machine's drawing changes (`overshield_effect.c`). OVERSHIELD COLOR in Settings > Video > First Person > Weapon & Body sets it. |
| `display.dynamic_lights` | `display.graphics`'s | `HALO_DYNAMIC_LIGHTS` | The light of plasma bolts, needles, muzzle flashes, grenades and explosions. `"classic"`: the game's own. `"enhanced"`: the structure and the models are lit for each pixel by the lights near each pixel (a grid of the lights about the camera, not a cap of two lights an object), the structure through its bump maps; in linear light, falling off as the inverse square of the distance with a soft core, to nothing at the light tag's radius, under a soft shoulder that never clips (a light's color and radius are its tag's); placed where the objects are drawn between ticks; lighting the first-person weapon and hands; with a soft glow about each plasma bolt in flight (a projectile with no model). Bolts and needles light too (the game draws only their lens flares). Vulkan and Metal: the Linux builds, Windows and Android (Vulkan) and macOS and iOS (Metal). The structure's spotlights and gelled lights (a flashlight's, a headlight's, the Pillar of Autumn's turning alarm lights') keep the game's own pass, which draws their gels. Refer to "Dynamic lights" under "VR". Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.dynamic_light_bounce` | `false` | `HALO_DYNAMIC_LIGHT_BOUNCE` | With `display.dynamic_lights` `"enhanced"` (Classic is untouched): bounced light. The strongest few dynamic lights near the view (plasma, explosions, muzzle flashes, rockets) each cast six rays on the CPU through the level's collision BSP; where one meets a wall in reach, a dim, wide light is placed just off it, facing out, in the light's color times the wall shader's average base-map color, so a blue bolt's spill on a red wall turns purple. At most 32, after every other light, in the room they leave. Only dynamic lights bounce (the lightmaps hold the static bounce). Any GPU, Vulkan or Metal (`dynamic_lights_bounce.c`). No Settings row yet. |
| `display.rt_bounce` | `false` | `HALO_RT_BOUNCE` | With `display.dynamic_lights` `"enhanced"` and `display.ambient_occlusion` `"world"` or `"ray_traced"`, where Vulkan has ray queries: bounced light from the dynamic lights traced on the GPU (docs/rt-plan/3-gi.md, stage 3). A few pixels a frame trace one ray each through the ray-traced scene; the surface hit is lit by the chosen lights (one picked by its share, with a shadow ray) times its base map, into a world-space cache around the camera that the surfaces read. Replaces `display.dynamic_light_bounce` where it runs. No Settings row yet. |
| `display.ray_traced_lighting` | `false` | `HALO_RAY_TRACED_LIGHTING` | Experimental: the level's lights, the flashlight and the sun traced on the GPU, with the enhanced dynamic lights' newer light model (`docs/lt2.md`): the still world's light baked once as a level loads, behind its loading screen ("BAKING LIGHT n%": a level is never played on a bake under way), and kept in the cache folder (`$XDG_CACHE_HOME/openh1/lt2_bake`, else `~/.cache/openh1/lt2_bake`; `%LOCALAPPDATA%\OpenH1\lt2_bake` on Windows; `HALO_LT2_BAKE_CACHE` another folder, empty none) for its next load, what moves or changes traced each frame. Still in progress: expect visual bugs and a lower frame rate. Vulkan where the GPU has ray queries, with `display.dynamic_lights` `"enhanced"`; off elsewhere |
| `display.ambient_occlusion` | `display.graphics`'s | `HALO_AMBIENT_OCCLUSION` | Ambient occlusion, which the Xbox did not have, found in the world (`docs/world-ao.md`): from the level's distance field and the objects' shapes (spheres, capsules, boxes), multiplied into the opaque surfaces' ambient light alone, as they shade, never into what a light adds (the flashlight, the dynamic lights). An object (a character, a vehicle, scenery, a weapon on the ground) is occluded by the level and by the other objects about it; the level, whose radiosity lightmaps hold its own occlusion, only by objects (a Warthog on the sand, a marine at a wall), so its corners keep their baked light. Self-illuminated surfaces and the first-person weapon keep their light. Nothing is read from the screen, so it draws the same in the VR mode's eyes and with multisampling. `"off"`: none, as the game draws. `"world"`: on. `"ray_traced"`: `"world"`, with the dynamic objects' occlusion found by the GPU's ray queries through their collision meshes (the level's collision mesh stopping the rays) in place of the distance-field scene's rays: where the GPU and its Vulkan driver have `VK_KHR_ray_query` (desktop RTX, RDNA 2 and later, Arc; refer to `docs/world-ao.md`, "Hardware ray queries"); elsewhere, Metal included, it draws as `"world"` and says why once in the log. The older `"subtle"` and `"strong"` (found from the 3D view's depth, removed) are read as `"world"`, and config.toml is written with `"world"` in their place. Vulkan (the Linux builds, Windows, Android) and Metal (macOS, iOS). Video Setup > Advanced Graphics > Ambient Occlusion. Off by default, Enhanced included, while its cost on slower GPUs is brought down (#671). Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.soft_particles` | `display.graphics`'s | `HALO_SOFT_PARTICLES` | Smoke, dust, steam and weather (an effect shader's groups) fade where they meet walls and floors on a flat screen, as the VR mode's eyes draw them (#1116): the same groups and the same fade, soft alone (never thick), not one drawn without depth (`source/rasterizer/xbox/rasterizer_xbox_transparent_geometry.c`, `src/d3d8_device.c`'s `soft_effect_key`). The first-person weapon's effects (the plasma pistol's shot) are soft over the weapon's own pixels against its depth, the fade their depth test there, so that a flat sprite meets the gun without a straight cut (`src/xgpu.h`'s `xgpu_effect_untested`); elsewhere they are drawn as the Xbox drew them. Each such pixel reads the depth target it is tested against, at the frame's resolution (render scale and supersampling included), with no copy: the draws are in a pass that writes no depth (a pass ends and begins again where the transparent draws move between effects and depth writes), and a multisampled depth is resolved as for VR. Its cost: a depth fetch, a thickness sample and an unprojection a pixel, the pass breaks, and each effect bitmap's thickness baked once as the map is prepared. Vulkan's, not Android's (a tile GPU would store and load its tiles at each break) nor Metal's; there `false` in effect. `false`: as the Xbox drew, the draws unchanged. Video Setup > Brightness > Soft Particles. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.alpha_coverage` | `display.graphics`'s | `HALO_ALPHA_COVERAGE` | Distant fences, grates and tree leaves (an alpha-tested texture) keep their density instead of thinning out and shimmering (#1223). A texture whose alpha a draw's alpha test reads alone, in a draw that does not blend by it, is drawn from a copy of its own whose smaller levels pass the test on as large a share of their texels as the first level does, at the test's own reference (I. Castaño's coverage-preserving mipmaps; `src/xgpu.h`, "levels that keep an alpha test's coverage"); a texel that passes now where the stored level cut it out takes the first level's color there. The copy is made once as the texture is read (as the map is prepared), decoded to BGRA; the other draws of the texture (blended ones, an environment's lighting passes) keep the stored one. Not a cube map, a volume, a high-res replacement or an MCC map's image. Vulkan and Metal. `false`: the levels as stored, as the Xbox drew them. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.smooth_lightmaps` | `display.graphics`'s | `HALO_SMOOTH_LIGHTMAPS` | The level's baked lighting filtered smoothly, so that its coarse texels don't show as stair steps and diamonds on walls and floors at 1440p and 4K (#1225). The structure's lightmap pass samples its lightmap with a uniform cubic B-spline over the 4x4 texels about the point, in four bilinear lookups, instead of bilinear's 2x2; a flat area is as it was (`src/xgpu.h`, `XGPU_TEXTURE_MODES_LIGHTMAP_CUBIC`). Vulkan and Metal. `false`: bilinear, as the Xbox drew it. Commented out, `display.graphics` chooses it (refer to "Classic and Enhanced"); set, it wins over `display.graphics`. |
| `display.hdr` | `"auto"` | `HALO_HDR` | High dynamic range. `"auto"`: on while the window's display shows HDR (an XDR or HDR display: macOS's EDR headroom past 2, which an SDR panel's dimmed white never reaches); `"on"`: always (on an SDR display the highlights are rolled off under its white); `"off"`: never. The frame is drawn in half floats, which keep the light that the game's additive effects (plasma, explosions, muzzle flashes, the dynamic lights, lens flares, the sun) add past white, and an HDR display shows it brighter than paper white, its SDR white. Surfaces, the HUD and the menus stay where they are; the first-person weapon's displays and the HUD's flashes and motion tracker glow a little past paper white, the screens, door panels and Forerunner glyphs that light themselves (their self-illumination) up to twice it. Off, and with `"auto"` on an SDR display, the picture is the 8-bit one, unchanged. Metal (macOS) and Vulkan (the Linux desktop and Windows, where the device reads its colour attachments, `VK_KHR_dynamic_rendering_local_read`, and the compositor gives the swapchain an HDR colour space: HDR10 or scRGB; `"auto"` follows SDL's HDR state); Android and the VR mode draw SDR, and Video Setup's Brightness page shows its HDR rows (HDR, HDR Mode, Paper White, UI Brightness and the display's peak) only where the renderer draws HDR. The design: [docs/hdr.md](../../docs/hdr.md). A change applies from the next frame. |
| `display.hdr_mode` | `"faithful"` | `HALO_HDR_MODE` | With HDR: `"faithful"`: the picture as the game draws it, only its highlights brighter (what was under white stays exactly so); `"punchy"`: the whole scene and its bright parts lifted, each colour keeping its hue, for a brighter, remastered look. |
| `display.hdr_paper_white_nits` | `0` | `HALO_HDR_PAPER_WHITE_NITS` | With HDR, how bright paper white (white surfaces, the HUD, the menus) is, in nits, `80` to `500` (the Brightness page's Paper White row: System, or 80 to 500 nits in steps of 20). `0`: the system's SDR white (on Vulkan, SDL's, which follows Windows' SDR content brightness and the desktop's; 203 nits, BT.2408's reference white, where the system gives none). macOS and iOS give no nits for their SDR white, which follows the display's brightness: it is taken as 100 nits, as their reference modes have it. The highlights keep the rest of the display's headroom; paper white is never brighter than the display can show. |
| `display.hdr_paper_white` | `100` | `HALO_HDR_PAPER_WHITE` | Deprecated: paper white in percent of the system's SDR white, `50` to `250`, the setting before `display.hdr_paper_white_nits`. Still read while that is `0`, so that a config.toml that sets it keeps its picture. |
| `display.hdr_sdr_curve` | `"auto"` | `HALO_HDR_SDR_CURVE` | With HDR, the curve the picture's SDR colors are shown by, as an SDR display of the platform would show them (the Brightness page's SDR Curve row): `"2.2"`, most PC monitors' and TVs' (the darkest shadows far darker: code 1 sixty times, code 10 four times), `"srgb"`, a Mac's, or `"auto"`: sRGB on macOS and iOS, 2.2 elsewhere. Only the shadows differ: from code 51 up both are sRGB's curve (docs/hdr.md). |
| `display.hdr_peak_nits` | `0` | `HALO_HDR_PEAK_NITS` | With HDR, the display's peak in nits, `200` to `10000` (the Brightness page's Peak Brightness row: System, or 200 to 4000 nits), for a display that reports a wrong one. `0`: the system's, the picture as before. Only the highlights change. With a peak of your own, Windows' reported full-frame peak and black (DXGI's, the HDR Calibration app's values where it has run) shape the highlights and lift the deepest shadows into the display's range (docs/hdr.md). On macOS and iOS no brighter than EDR's headroom. |
| `display.hdr_highlight_boost` | `0` | `HALO_HDR_HIGHLIGHT_BOOST` | With HDR, a gain on the game's own lights, `0` to `4` (the Brightness page's Highlight Boost row: Off, Low, Medium, High, Max): the lens flares and the sun's glow, glows, self-illuminated particles, and the self-illumination of models and level geometry (vehicle lights, panels). Each level adds a quarter of their light, never past the ceilings they already have (3 times paper white's light; the first-person weapon's effects 1.75; self-illumination 2). `0`: the picture as before, exactly. The HUD, the menus, fog and the screen flashes stay at paper white. |
| `display.hdr_gamut` | `"srgb"` | `HALO_HDR_GAMUT` | With HDR, the highlights' colors (the Brightness page's Highlight Colors row): `"expanded"` scales the chroma of what is past paper white out in Oklab, by up to half again, keeping its hue and lightness, softly compressed into the display's gamut (DXGI's primaries on Windows, Display P3 on macOS and iOS, DCI-P3 elsewhere; never past BT.2020) and its peak; `"srgb"`: the picture as before. Colors at or under paper white (or the UI's white, the brighter) never change. |
| `display.hdr_ui_nits` | `0` | `HALO_HDR_UI_NITS` | With HDR, how bright what is drawn over the game's picture is (the HUD, the menus, the scope's reticle and frame, the screen flashes), in nits, `80` to `500` (the Brightness page's UI Brightness row: Paper White, or 80 to 500 nits in steps of 20), so that the HUD can be dimmed or brightened apart from the picture. `0`: paper white's, as before. The HUD's glows keep their ratio above it; the first-person weapon's displays and the self-illumination stay with the scene. Never brighter than the display can show; on Linux relative to the compositor's SDR white, as paper white is. Below it, the Display Peak row shows the display's peak and SDR white as the system reports them (logged as `hdr: display peak …`). |
| `display.output_depth` | `"auto"` | `HALO_OUTPUT_DEPTH` | The SDR picture's depth (#1152): `"10"` draws the frame in 16 bits a channel (RGBA16, clamped and blended as 8 bits are, so the picture is the same but for its steps) and the last pass dithers it to the display's: 10 bits where the window's surface lists a 10-bit SDR format, else 8. `"8"` draws it in 8 bits as before, half the memory and bandwidth (3840x2160: 33 MB a buffer, against 66). `"auto"`: 10 on a computer, 8 on Android and iOS or with `display.battery_saver` on. Not with HDR (its frame is half floats already), not in VR, and 8 where the backend has no 16-bit target. A change applies from the next frame. |
| `display.gamma` | `1.0` | `HALO_GAMMA` | The picture's gamma, `0.5` to `2.0`, as Halo PC's: above 1 brighter (the dark parts lifted most), below 1 darker; black and white stay. Each colour channel of the whole frame, the HUD, the menus and the loading screen with it, is raised to one over it as the frame is shown: on Metal (macOS, iOS) in the presentation's own draw into the window, on Vulkan (Linux, Windows, Android) in a pass before the swapchain's copy. `1.0`: none, no pass, the frame shown as before. Not with an HDR swapchain or EDR layer (`display.hdr` on an HDR display: Paper White is its brightness), not in the VR build, and not in screenshots, which keep the frame as drawn (as Halo PC's gamma ramp did). Video Setup > Brightness > Gamma, a slider in steps of 0.05 with a field to type any from 0.5 to 2.0. A change applies from the next frame. |
| `display.color_filter`, `display.color_filter_strength` | `"off"`, `100` | `HALO_COLOR_FILTER`, `HALO_COLOR_FILTER_STRENGTH` | A color-blind correction over the whole frame, the HUD and the menus with it: `"protan"` or `"deutan"` (reds and greens told apart) or `"tritan"` (blues and yellows); `"off"`: none. One 3x3 matrix over each pixel's linear light in the frame's last pass, a correction (daltonisation), not a simulation: the colours a dichromat confuses are pushed into the channels they still tell apart, and whites, greys and Rec.709 luminance keep. The strength, `0` to `100` percent, scales it. On Vulkan and Metal; not in the VR build. Settings > Audio > Subtitles & Advanced Audio > Color Filter and Filter Strength (dimmed while off), with `display.goat_menus` on. A change applies from the next frame. |
| `display.astc_textures` | `"auto"` | `HALO_ASTC_TEXTURES` | The builds with a host only, where the GPU cannot sample the maps' DXT (BC) textures: iPhones (Metal) and most Android phones (Vulkan). Checked on Android on a Pixel 11 Pro (PowerVR, no BC); the Android emulator, whose ASTC is emulated, draws those textures black. `"auto"`: where the GPU samples ASTC and not DXT, the DXT textures are transcoded to ASTC 4x4, a quarter of the memory and bandwidth of the decoded textures drawn before, and the same picture (within a third of an 8-bit step for nearly every block; the rest are encoded, at 39 to 43 dB of PSNR against their DXT texels, on worker threads the first time a texture is drawn, the texture drawn decoded meanwhile, and kept in the app's caches folder, 256 MB at most). `"always"`: wherever the GPU samples ASTC, beside DXT too (an Apple silicon Mac's, to try it). `"off"`: decoded, as before. Linux and Windows draw DXT as it is. Read by the host from the file at the start (`port/linux/astc/xgpu_astc.h`). |
| `display.picture_position` | `"center"` | `HALO_PICTURE_POSITION` | Android only. Where the picture sits on a screen taller than it (a folding phone's inner screen, a tablet, a window in split screen): `"center"`, with black above and below, `"top"`, with all the black below it, where the touch controls are, or `"bottom"`, with all the black above it. Refer to [port/android/README.md](../android/README.md). |
| `display.orientation` | `"landscape"` | `HALO_ORIENTATION` | Android only. Which way up the game is held: `"landscape"`, `"portrait"` (a strip along the top, the picture under it and the touch controls below it), or `"auto"`, whichever way the device is held, as its own rotation lock allows. A change applies at once. Refer to [port/android/README.md](../android/README.md). |
| `display.picture_shape` | `"4:3"` | `HALO_PICTURE_SHAPE` | Android only. The picture's shape on a screen taller than it: `"4:3"`, the Xbox's, or `"16:9"`, which sees more to the sides and leaves more of the screen to the touch controls. |
| `display.frame_style` | `"plain"` | `HALO_FRAME_STYLE` | Android only. The look of the screen around the picture in portrait: `"plain"` black, `"halo"` (navy, with the HUD's cyan lines and rings) or `"xbox"` (ribbed black, with green). It is never drawn over the picture. |
| `audio.enabled` | `true` | `HALO_NO_AUDIO=1` sets `false` | `false`: no sound. The game's sound plays on in silence, in time. A game started with it `false` opens no audio device. Changed as the game plays (Settings > Audio's SOUND), the sound fades out or in at once, and a game that started without a device opens one. |
| `audio.volume` | `1.0` | `HALO_VOLUME` | The master volume, 0.0 to 1.0 (Settings > Audio shows it as 0 to 200%, evenly loud along the slider; past 100% the percentage is the amplitude's: menu_functions.c's settings_volume_amplitude); 1.0 (100%) is the Xbox's own level. Up to 2.0 is louder: 2.0 is as loud as before the Xbox's level was matched (6 dB louder), the limiter keeping the loudest moments under full scale. |
| `audio.music_volume` | `1.0` | `HALO_MUSIC_VOLUME` | The music's volume, of the master volume. |
| `audio.dialogue_volume` | `1.0` | `HALO_DIALOGUE_VOLUME` | The characters' speech's volume (the units' lines, Cortana's and the cutscenes' dialogue: the sound classes marked speech), of the master volume. |
| `audio.effects_volume` | `1.0` | `HALO_EFFECTS_VOLUME` | The volume of the other sounds (weapons, vehicles, the world), of the master volume. |
| `audio.menu_sounds` | `true` | `HALO_MENU_SOUNDS` | The menus' sounds as a choice moves, is made or goes back (the Xbox's cursor, forward, back and failure, `ui_play_audio_feedback_sound`); `false` plays none. Settings > Audio > Subtitles & More > Menu Sounds sets it, with `display.goat_menus` on. |
| `audio.background_volume` | `1.0` | `HALO_BACKGROUND_VOLUME` | The volume while the game's window is in the background (#1212): shown without the focus, another window in front of it or minimized. `0.0` to `1.0` of what is played (Settings > Audio > BACKGROUND VOLUME, 0 to 100%); `0.0` mutes it. The output's gain fades there and back over 10 ms, no click, after the limiter, the mix and a network game going on as before. `1.0`: as before, the same in the background. Not in VR (the headset is looked at, not the window). Desktop builds only: on Android and iOS the game waits in the background and the system stops its sound. |
| `audio.buffer_frames` | `0` | `HALO_AUDIO_BUFFER_FRAMES` | The frames the sound device asks for at a time, at 48 kHz, from `64` to `8192`: smaller is heard sooner, larger rides out stalls that would cut the sound out (256 is 5.3 ms, 1024 is 21 ms). `0`: automatic, `256` to start (on Windows the device's smallest period, or the step nearest 256), doubled up to `2048` each time the device runs dry, which the log says. Refer to "Sound delay". Read as the sound device first opens: a change takes effect at the next start. Not on Android or iOS (1024). |
| `audio.channels` | `"auto"` | `HALO_AUDIO_CHANNELS` | `"stereo"`, `"2.1"` (stereo on two speakers and a subwoofer: the device opened at 3 channels, both speakers' bass below `audio.crossover_hz`, else 80 Hz, on the subwoofer through the same crossover; never chosen by `"auto"`, since a PC's 2.1 set takes stereo and splits it itself), `"7.1"` (with `audio.speaker_render` `"panned"`; with `"xbox"` it plays 5.1), or `"5.1"` for surround sound as with Dolby Digital on the Xbox: the world's sounds from the front and back pairs of speakers as the Xbox's (through the HRTF, or panned with `audio.spatial` `"speakers"`), never the center or the LFE, the game's 2D sounds on the speakers it sends them to, nothing on the LFE (the game sends it none). `"auto"`: 7.1 on a device of 8 or more channels when panned, else 5.1 if the sound device has 6 or more channels (the host's SDL says how many the device plays: a 5.1 or 7.1 receiver or headset), else stereo. Read when the game starts. Not on Android. With GOAT H1's menus (`display.goat_menus`), Settings > Audio > Output > Speakers sets it (on a computer). |
| `audio.speaker_render` | `"xbox"` | `HALO_AUDIO_SPEAKER_RENDER` | On 5.1 and 7.1, how the world's sounds are placed on the speakers. `"xbox"`: from the front and back pairs, as the Xbox's Dolby Digital did (`audio.spatial` chooses the HRTF or the pan; 5.1 only). `"panned"`: each from its direction over every speaker round you, the center and the sides included (VBAP between the two speakers either side, spread over at least half the smallest gap between speakers, so a sound going round stays even; a sound above or below from its direction on the ring, fading into an even spread straight up or down); not through the HRTF; on 7.1 too, the game's own 5.1 sounds each from its channel's direction. Read when the game starts. Not on Android. |
| `audio.crossover_hz` | `0` | `HALO_AUDIO_CROSSOVER_HZ` | With `audio.speaker_render` `"panned"` on 5.1 and 7.1, bass management: the bass of every main speaker below this frequency (`40` to `200` Hz; `80` suits most small speakers) moved to the subwoofer, through a 4th order Linkwitz-Riley crossover (each main high passed, their sum low passed into the LFE 10 dB down, as the LFE plays 10 dB up), so the two add up flat; the LFE then has its own slow limiter (5 ms attack, 200 ms release, -3 dBFS ceiling), so the same bass from every speaker at once does not make the master limiter turn the whole mix down. For speakers too small for bass where the receiver does not manage it. `0`: off (on `audio.channels` `"2.1"`: 80 Hz). Read when the game starts. Not on Android. |
| `audio.reverb` | `true` | `HALO_REVERB` | `true`: the sounds of the world reverberate as the place the player is in does: the sound environments of the maps (a corridor, a cave, a large hall, outdoors) set the reverberation, as the I3DL2 reverb of the Xbox did. A sound behind a wall or a door is muffled in it too. `false`: no reverberation (sounds behind a wall are still muffled). |
| `audio.doppler` | `true` | `HALO_DOPPLER` | `true`: a sound of the world moving towards the player rises in pitch and one moving away falls (a Banshee or a Ghost passing by, a plasma bolt), from the velocities the game gives each sound, as the Xbox's DirectSound shifted them (the speed of sound 343 m/s, the shift held to an octave either way). `false`: each keeps its pitch. |
| `audio.stereo_spread` | `0.5` | `HALO_AUDIO_STEREO_SPREAD` | How wide a stereo sound placed in the world is heard (Settings > Audio > STEREO SPREAD), `0` to `1`: only a mod's or a loose tag file's stereo sound in place of a map's sound, or a Custom Edition map's own; the game's own stereo sounds (flybys, the Pelican's wind, sound scenery) play as the Xbox played them, unplaced, at any value. Its left and right channels are heard from either side of where it is, each through its own HRTF (or pan, or 5.1 split), `atan(spread x minimum distance / (2 x distance))` either side, at most 45 degrees (the whole 45 at the listener, as a first-person sound), narrowing to one point as it goes away; distance, Doppler, obstruction and reverb are the sound's. `0`: its channels mixed to one, to the bit as before. |
| `audio.spatial` | `"auto"` | `HALO_AUDIO_SPATIAL` | How the world's sounds are placed around you (Settings > Audio > 3D AUDIO; "3D audio"): `"auto"` and `"headphones"` through a model of a head (HRTF), each from its direction, ahead, behind, above or below, as the Xbox's 3D audio was on stereo, speakers or headphones; `"speakers"` panned left and right. The menus, music and HUD are not placed. On 5.1 the same, on the front and back pairs of speakers, as the Xbox's Dolby Digital; the VR mode keeps `vr.hrtf`. `"transaural"` (stereo only, not in the settings menu): for two speakers 30 degrees either side of a listener seated centred between them, the HRTF's output through a crosstalk canceller worked out from the HRTF in use when the game starts (128 taps a path, 0.7 ms of delay, no boost where the two speakers' paths to the ears are alike), so each ear hears its own side and sounds are heard from beyond and behind the speakers; turning the head or sitting off centre loses it. Only the HRTF's sounds are cancelled: the menus, music, HUD, reverb and early reflections play as plain stereo. |
| `audio.hrtf_file` | `""` | `HALO_AUDIO_HRTF_FILE` | A SOFA file (AES69, the `SimpleFreeFieldHRIR` convention, as published for many measured heads and dummy heads) to hear the world's sounds through with `audio.spatial`'s HRTF, in place of the Xbox's: when the game starts, its measured responses are fitted into the same table the Xbox's HRTF is (each ear's level in the same nine bands and one delay between the ears, at the directions the Xbox was recorded from: the measured direction nearest each, or the three nearest blended; the levels set so a sound ahead is as loud overall as the Xbox's), so the mixing and its cost are unchanged. Narrow notches finer than the bands are not kept. Not in the settings menu (a path). A file that cannot be read or fitted is logged once (`audio: audio.hrtf_file ... is not read`) and the Xbox's HRTF is used. Empty: the Xbox's. Read when the game starts. |
| `audio.resampler` | `"xbox"` | `HALO_AUDIO_RESAMPLER` | How the sounds are converted to the output's rate (48 kHz): `"xbox"` as the Xbox did, through its short low pass (eight taps, at the sound's own Nyquist rate, as recorded on an Xbox), which lets a little of the images above the sound's own rate through; `"sinc"` with a band-limited low pass, which keeps out the images above the sound's own rate; `"linear"` between neighbouring samples, which lets some of them through and sounds brighter for it. Audio Setup's SOUND PROCESSING screen sets it, with `audio.reverb`. |
| `audio.propagation` | `"xbox"` | `HALO_AUDIO_PROPAGATION` | How the world's sounds reach you past walls and doors: `"xbox"` as the Xbox did, muffled whenever one line from the sound to you is blocked; `"enhanced"` through the level's shape (its BSP and cluster portals): heard through an open doorway from the doorway, through a thin wall or glass less muffled than through rock, and fading smoothly as a corner comes between you. Closed doors block their portals. Objects (vehicles, crates) do not block it yet. `"inhouse"` (a test): `"enhanced"` with the in-tree engine's newer parts: the air's absorption over distance by band (ISO 9613-1), and what stands in the way graded by the share of the sound's face it hides. |
| `audio.inhouse_sound_reach` | `1.0` | `HALO_AUDIO_INHOUSE_SOUND_REACH` | How far the loud sounds of the world carry in `"inhouse"` (a test), `1.0` to `4.0` times their own maximum distance: projectile impacts and detonations, weapon fire and vehicles that much farther, unit dialog half as much farther, the rest unchanged. Past their own reach they go on fading by DirectSound's inverse distance, with the air's absorption, occlusion and reflections. `1.0` keeps the Xbox's reach; other modes always do. |
| `audio.inhouse_rain_level` | `0.25` | `HALO_AUDIO_INHOUSE_RAIN_LEVEL` | How loud rain is heard in `"inhouse"`, `0.0` (none) to `1.0`, where the game's rain falls on the player: a soft, slowly patterning hiss above 3 kHz (about -46 dBFS at `0.25`, -34 dBFS at `1.0`), each ear its own, and far sounds' highs masked a little (up to 6 dB past 80 m at `0.25`). Read from the level's weather: rain only, not snow, and not inside the weather shelters the designers marked or indoors. Other modes never hear it. |
| `audio.inhouse_prebake` | `false` | `HALO_AUDIO_INHOUSE_PREBAKE` | Whether `"inhouse"` (a test) bakes its rooms' echoes and listener probes before play: the level's load and each BSP switch wait for the bake, which runs at normal priority on all but two processors (`HALO_BAKE_WORKERS` sets the count), instead of at the lowest priority while playing, with inhouse's sounds estimated until their room is baked. The first visit to a BSP waits seconds on many cores and up to about two minutes on two (b30); later visits read the bake back from the save root's `z` folder in milliseconds. Other modes never bake, so they never wait. |
| `audio.listening_mode` | `"default"` | `HALO_AUDIO_LISTENING_MODE` | How wide the sound's range of loudness is (Settings > Audio > LISTENING MODE): `"default"` plays the mix as it is, to the bit; `"night"` evens it out for quiet play: one gentle compressor before the limiter brings quiet sounds and speech up and loud ones down, 3 to 1 around -24 dBFS (at most 12 dB up or down, nothing raised below -60 dBFS), taking 10 ms to come down and 300 ms to come back. |
| `audio.voice_chat` | `"push_to_talk"` | `HALO_VOICE_CHAT` | How you talk in voice chat: `"push_to_talk"` (while `controls.push_to_talk` is held; the microphone opens when you first press it), `"open_mic"` (when the microphone hears speech), or `"off"`. You hear the other players in every case. Refer to "Voice chat". |
| `audio.voice_volume` | `1.0` | `HALO_VOICE_VOLUME` | The volume of the voices of the other players, `0` to `2`. |
| `audio.hit_sounds` | `false` | `HALO_HIT_SOUNDS` | Multiplayer: a short beep each time you damage another player, as Halo PC played one (Settings > Audio > MULTIPLAYER's HIT SOUNDS). Only damage the host dealt sounds: a client's comes with the host's damage of the hit (the damage events the host sends the shooter's machine), not with the hit it shows at once, so a hit the host refuses is silent; there is none for hitting yourself, for a teammate whom the gametype's friendly fire spares (no damage is dealt), or for anything but a player (vehicles, the campaign's actors). Hits less than 50 ms apart (a shotgun's pellets) beep once. It plays through the game's sound buffers, dry, under `audio.effects_volume`. Each player's own: a player profile may keep its own value, so a split screen's players each choose theirs (their hits beep for whoever has it on). A host may forbid it (`network.allow_hit_sounds`). The beep is a placeholder (`port/assets/sounds`, made by `tools/hit_sound_asset.py`). |
| `audio.output_device`, `audio.input_device` | `"default"` | `HALO_AUDIO_OUTPUT_DEVICE`, `HALO_AUDIO_INPUT_DEVICE` | The speakers and the microphone, by the name that Settings > Audio shows, or `"default"` for the device of the system. If the device is not found, the game uses the device of the system. Not on Android. |
| `audio.loose_sounds` | `false` | `HALO_LOOSE_SOUNDS` | For those who make sounds. `true`: each sound of a map that has a sound tag file of its name in `tags/` in the data root (for example `tags/sound/sfx/weapons/assault rifle/fire.sound`) plays from that file. The files are Halo PC tag files, as the Halo Editing Kit and Invader write them. At the console, `loose_sounds_reload` reads the files again, and `loose_sounds false` plays the mod packs' or map's sounds again. Loose files take priority over mod packs, independently of `mods_enable`. When a file changes, all sounds stop. |
| `input.mouse_sensitivity` | `5.73` | `HALO_MOUSE_SENSITIVITY` | The mouse's aim on Counter-Strike 2's scale: each count the mouse reports turns the view 0.022 degrees (CS2's `m_yaw` and `m_pitch`) times this, so the number you play CS2 with turns the same here (1.7: 0.0374 degrees a count). It is linear, with no acceleration, whatever the field of view, the resolution or the frame rate: the counts are SDL's relative motion, the mouse's own on Windows (raw input), on Linux (XInput2's raw events, Wayland's unaccelerated motion), and on macOS the GameController framework's GCMouse counts in place of the system's accelerated pointer (`port/macos/host_raw_mouse.m`; a trackpad, which is no GCMouse, keeps the pointer's motion). The default, 5.73, turns as the older versions' default did. A file of an older version, whose scale was 0.0022 radians a count, has a value of its own converted once, times 5.7296, so that it turns as before (and the vertical one made a multiplier). Settings > Controls has a slider of it and a field to type a value in (Enter keeps it). Controllers, the touch controls and VR have their own sensitivity. |
| `input.mouse_vertical_sensitivity` | `1.0` | `HALO_MOUSE_VERTICAL_SENSITIVITY` | The vertical mouse aim, times `input.mouse_sensitivity` (as CS2's `m_pitch` is of `m_yaw`): `1` turns up and down as far as side to side, `0.5` half as far. `0` is `1`. |
| `input.zoom_sensitivity` | `"cs2"` | `HALO_ZOOM_SENSITIVITY` | How the mouse turns zoomed, at every zoom level of every weapon. `"cs2"`: as CS2 turns with `zoom_sensitivity_ratio` 1, the hip turn times the zoomed field of view over the unzoomed one, each the horizontal angle across 4:3 the view is drawn at (`display.fov` widens the unzoomed one, so its zoomed turn is slower in proportion). At the stock view the pistol's and rocket launcher's 2x turn 0.488 times the hip turn, the sniper rifle's 8x 0.121 times. `"halo"`: the game's, one over the magnification (0.5 at 2x, 0.125 at 8x). Controllers, the touch controls and VR keep the game's whatever this is. Settings > Controls: ZOOM AIM SPEED (CS2 or ORIGINAL). Only this machine's: nothing of it reaches the network. |
| `input.crouch` | `"hold"` | `HALO_CROUCH` | A controller's or the keys' Crouch: `"hold"` crouches while it is held, as Halo did; `"toggle"` crouches at a tap until Crouch is pressed again, Jump is pressed, a vehicle's seat is taken or the player dies, and still crouches while held. The touch controls' Crouch is `input.touch_crouch`. |
| `input.crouch_walk` | `false` | `HALO_CROUCH_WALK` | `true`: a crouched player stays crouched at a full push of a controller's stick, walking at a crouch's speed (Settings > Controls: CROUCH WALK). `false`: a full push stands them up, as Halo did (it stands a grounded player up once the move is 0.98 long, which a stick's diagonal reaches at about 70% of its travel). The touch controls' stick always stays crouched, and the keys keep their own crouch walk. |
| `input.walk` | `"hold"` | `HALO_WALK` | The keys' Walk (`controls.walk`, Left Shift): `"hold"` walks while it is held, `"toggle"` from one press to the next (Settings > Controls > Key Bindings: WALK). Walking, the movement keys push the player part of the way, as a stick pushed a little does, at `input.walk_speed`; crouched, the slower of the two (a crouch's 0.97). It is only the throttle a controller's stick gives (on the 127 steps a network game sends), so it plays in every game, OpenH1's and Legacy, with nothing new sent. On foot only; controllers and the touch controls keep their sticks. |
| `input.walk_speed` | `"50"` | `HALO_WALK_SPEED` | How fast the keys walk (Key Bindings: WALK SPEED): a percentage of the full push, `10` to `90`; by default `50`, half a run (Halo PC had no walk key, only the crouch, about 39% of a run on Blood Gulch: a walk faster than it, and well above the tracker's 14%); or `"tracker"`, as fast as a player can go and stay off the enemies' motion trackers (the throttle under the HUD globals' motion sensor velocity sensitivity, a velocity squared in world units a 30 Hz tick, over the fastest the player runs: forward, back or sideways, the game type's speed, a slope's; 95% of it, rounded down to a 127th: `port/linux/game/keyboard_walk.c`). |
| `input.button_prompts` | `"auto"` | `HALO_BUTTON_PROMPTS` | The HUD's button prompts ("Hold X to pick up", the campaign's help text; Mouse Setup > BUTTON PROMPTS). `"auto"`: while the keyboard and mouse were played with last (a key or mouse button bound to an action, the captured mouse moved), the prompt names the key or button bound to the action (its first binding, a key or button before the wheel: `E`, `Left Click`, `Mouse 4`, `WASD` for moving), in the prompt's font in a drawn key cap, as Halo PC named the bound key; while a controller (or the touch controls) was, the controller's button, as before. Before either is used: the keys, unless a controller is connected or the touch controls are there. It follows Controls Setup's bindings as they change. `"controller"`: always the controller's buttons, as on the Xbox. `"keyboard"`: always the keys. In VR (but with `"controller"`), a prompt names what presses its button on the controllers in the hands: the input bound to it as the OpenXR runtime names it (`A Button`, `Right Hand Trigger`; the hand where the other hand has one too), or a fixed name when the runtime names none (`A`, `Right Bumper` on the Steam Frame, `Right Grip` on Touch-style controllers), the triggers and sticks' clicks as `vr.dominant_hand` and `vr.swap_sticks` place them, and `Left Hand Throw` for the grenade with `vr.grenade_throw = "gesture"` on foot; moving and looking keep the sticks' pictures. Only the first player's prompts (the keyboard's player); what the keyboard has no action for (the D-pad, the menus' accept and back) keeps the button. |
| `input.keyboard_layout` | `"auto"` | `HALO_KEYBOARD_LAYOUT` | The on-screen keyboard's letters (Settings > Profiles > Player: ON-SCREEN KEYBOARD; the new menus' keyboard, `port/linux/game/keyboard_core.c`'s table): `"qwerty"` (US, UK, Italian, Dutch, Polish, Romanian, Canadian French), `"azerty"` (France, Belgium), `"qwertz"` (Germany, Austria, Switzerland, Slovak, Slovene, Croatian; ü ö ä), `"swedish"` (Swedish and Finnish; å ö ä), `"norwegian"` (å ø æ), `"danish"` (å æ ø), `"spanish"` (ñ) or `"portuguese"` (ç); no layout whose own letters the menus' font (`ui\large_ui`, Windows-1252's letters) does not draw, so Czech, Hungarian and Turkish players get QWERTY. `"auto"`: the system's languages' layout (SDL's preferred locales, the most wanted first: a place's own, `fr_CA` QWERTY, before its language's, `fr` AZERTY), else `game.language`'s, else QWERTY. Every layout has the same number row (digits plain) and page of signs, and holding a letter offers its accents. A layout's own letter with a mark types and shows its plain letter (ñ as n) where the text does not take it (a menu's field: Latin-1 alone; a chat line: ASCII) or the font does not draw it, as the accents are filtered. The computer's own keyboard types through the system's layout, whatever this is. |
| `input.controller_p1` | `""` | `HALO_CONTROLLER_P1` | P1 custom controller layout, including D-pad, communication, debug camera and unbound actions; empty uses the profile preset. Debug includes Cycle Camera (hold RB/Black for one second by default) to enter and leave the flying view where the game allows it. Edit in Settings > Controls > Controller > Button Remapping. See [format and behavior](../../docs/controller_remapping.md). |
| `input.controller_p2` | `""` | `HALO_CONTROLLER_P2` | P2 custom controller layout; empty uses the profile preset. Edit in Settings > Controls > Controller > Button Remapping. See [format and behavior](../../docs/controller_remapping.md). |
| `input.controller_p3` | `""` | `HALO_CONTROLLER_P3` | P3 custom controller layout; empty uses the profile preset. Edit in Settings > Controls > Controller > Button Remapping. See [format and behavior](../../docs/controller_remapping.md). |
| `input.controller_p4` | `""` | `HALO_CONTROLLER_P4` | P4 custom controller layout; empty uses the profile preset. Edit in Settings > Controls > Controller > Button Remapping. See [format and behavior](../../docs/controller_remapping.md). |
| `input.playstation_kernel_driver` | `false` | `HALO_PLAYSTATION_KERNEL_DRIVER` | Linux: `true` drives a PlayStation controller (DualSense, DualShock 4) through the kernel's driver of it (`hid-playstation` since Linux 5.12, `hid-sony`): its buttons, sticks, triggers and rumble, with no setup, but not its lightbar. `false`: SDL's own driver, which needs access to the controller's `/dev/hidraw` device, as Steam's udev rules give it (`steam-devices`, or Steam installed). Read at start-up. |
| `input.left_stick_dead_zone` | `-1` | `HALO_LEFT_STICK_DEAD_ZONE` | How far the controller's left stick moves before it moves the player, in percent of its travel (`0` to `50`). Lower for finer control, higher for a worn stick that drifts. `-1`: the game's own (9000 of 32767, about 27%). `-2`, STICK TEST: the stick's tested dead zone (`input.left_stick_tested_dead_zone`), or 24% before the Stick Test has measured it. On Android, the touch controls' stick too. Settings > Controls > Controller > Stick Settings sets it. |
| `input.right_stick_dead_zone` | `-1` | `HALO_RIGHT_STICK_DEAD_ZONE` | The same for the right stick, which turns the view (STICK TEST untested: 27%). |
| `input.left_stick_tested_dead_zone` | `-1` | | The left stick's own dead zone, in percent (`0` to `50`), which the Stick Test keeps: the next 5% step above the drift it measured at rest. `input.left_stick_dead_zone`'s `-2` takes it. `-1`: not tested yet. |
| `input.right_stick_tested_dead_zone` | `-1` | | The same for the right stick. |
| `input.left_stick_outer_dead_zone` | `0` | `HALO_LEFT_STICK_OUTER_DEAD_ZONE` | How much of the controller's left stick's travel at its rim reads as a full push, in percent (`0` to `30`): raise it for a worn or third-party stick that stops short of its rim and so never moves or turns at full speed. `0`: the game's own, full only at the rim. Settings > Controls > Controller > Stick Settings sets it. |
| `input.right_stick_outer_dead_zone` | `0` | `HALO_RIGHT_STICK_OUTER_DEAD_ZONE` | The same for the right stick, which turns the view: its full push also starts the turn's acceleration. |
| `input.look_dead_zone_shape` | `"auto"` | `HALO_LOOK_DEAD_ZONE_SHAPE` | The shape of the look stick's dead zone (Settings > Controls > Controller > Stick Settings: LOOK STICK SHAPE), each player's own: `"auto"`, the aim style's (Classic's each direction's own, a square in the middle; Modern's round); `"axial"`, each direction's own; `"round"`, none within the dead zone whichever way the stick points, so Classic keeps its curve and diagonal speed without the square middle. |
| `input.stick_zoom_sensitivity` | `1.0` | `HALO_STICK_ZOOM_SENSITIVITY` | How fast a controller's look stick turns the view zoomed in, times the original's turn (the zoom's magnification divides it): `1` the original's, `2` twice as fast. Each player's own (Settings > Controls > Controller > Stick Settings: ZOOM SENSITIVITY). The mouse's is `input.zoom_sensitivity`. |
| `input.look_vertical_sensitivity` | `1.0` | `HALO_LOOK_VERTICAL_SENSITIVITY` | How fast a controller's look stick turns the view up and down, times what the profile's LOOK SENSITIVITY gives (half its side to side): `1` the original's, `2` twice as fast. Each player's own (Settings > Controls > Controller: VERTICAL SENSITIVITY). |
| `input.controller_layout_bindings` | `false` | `HALO_CONTROLLER_LAYOUT_BINDINGS` | Controller Layouts' EXPORT (Settings > Controls > Controller > Button Remapping > Controller Layouts) adds the player's Button Remapping buttons to the layout's file as its `[bindings]`; whoever imports it keeps their own unless they choose its (#1144). |
| `input.invert_look_horizontal` | `false` | `HALO_INVERT_LOOK_HORIZONTAL` | `true`: a controller's look turns the other way side to side (pushing the look stick right turns the view left), whichever stick looks (the profile's STICK LAYOUT) and for every controller on this device (Settings > Controls > Controller: INVERT TURNING). The profile's INVERT LOOK is up and down. The keyboard and mouse and the touch controls are not changed. |
| `input.rumble_strength` | `100` | `HALO_RUMBLE_STRENGTH` | How strongly the controller rumbles, in percent (`0` to `100`), each player's own: the motors' speeds times it as they are written. `100`: the game's own. The profile's VIBRATION still turns the rumble off (Settings > Controls > Controller: RUMBLE STRENGTH). |
| `input.trigger_resistance` | `false` | `HALO_TRIGGER_RESISTANCE` | `true`: a DualSense's (or DualSense Edge's) trigger bound to Fire, by the player's Button Remapping or BUTTON LAYOUT, resists its pull (the controller's rigid effect, through SDL's gamepad effect) while that player plays alive; both triggers are let go in a menu, on pause, in the console or chat, dead, with the window out of focus, and at exit. Each player's own. Nothing else is sent to a controller (other controllers: nothing at all); no game state or network (Settings > Controls > Controller > Gyro & Flick Stick: TRIGGER RESISTANCE). Where SDL drives the DualSense itself (Linux, Windows, macOS; not iOS, whose system drives it, nor Android without USB access), and not through Steam Input. |
| `input.aim_style` | `"classic"` | `HALO_AIM_STYLE` | How a controller's look stick aims (Settings > Controls > Controller > Gyro & Flick Stick: AIM STYLE), each player profile's own, as are the two below. `"classic"`, the original's: the look curve (the globals' `look_function`) taken of the stick's side to side and up and down each on its own, a diagonal stretched out to the square, so a diagonal turns faster than straight across, and the turn accelerates (up to the globals' `look_acceleration_scale` over `look_acceleration_time`) whenever the side to side alone is past `look_pegging_threshold`, a full diagonal included. `"modern"`, as MCC's Modern aiming: the stick taken as a push and a direction, the push (0 to 1, the circle the stick moves in) curved by the same `look_function` and then split by the direction, so the turn is as fast whichever way the stick points and straight across turns exactly as Classic does at the same sensitivity; the turn accelerates (the same ramp) only while the push is at least the threshold below and the stick within the angle below of side to side, so a diagonal never accelerates; the look stick's dead zone is round rather than one per direction, so a diagonal starts turning as soon and reaches full speed at the rim. The mouse, the gyro, the flick stick and the touch controls are not changed. Local input only: the turn is the player's input, as any controller's, so games of either style play together. |
| `input.modern_aim_acceleration_angle` | `20` | `HALO_MODERN_AIM_ACCELERATION_ANGLE` | Modern aim's acceleration zone: how far from straight side to side, in degrees (`0` to `45`), the look stick may point and still accelerate the turn. 343 never published MCC's; 20 keeps a hand's drift on a straight turn inside it and a diagonal out. |
| `input.modern_aim_acceleration_threshold` | `-1` | `HALO_MODERN_AIM_ACCELERATION_THRESHOLD` | Modern aim's acceleration zone: how far the look stick is pushed, in percent of its travel (`0` to `100`), before the turn accelerates; `-1` for the game's own (`look_pegging_threshold`, as Classic). |
| `input.look_acceleration_strength` | `1.0` | `HALO_LOOK_ACCELERATION_STRENGTH` | How much a controller's look stick speeds up the turn held at its edge, for both aim styles: the globals' extra speed (`look_acceleration_scale` - 1; every stock map's 3X, so 2 extra) times it, `0` to `2`. `1` the map's own, to the bit; `0` no speeding up at all. Classic and Modern decide when the turn speeds up (Modern by the two rows above); this decides how much. Each player's own (Settings > Controls > Controller > Stick Settings: ACCELERATION). Side to side only, as the original; the mouse and the gyroscope are not changed. |
| `input.look_acceleration_time` | `1.0` | `HALO_LOOK_ACCELERATION_TIME` | How long the look stick's speeding up takes to reach its full turn, times the globals' `look_acceleration_time` (every stock map's 1 s), `0.25` to `2`: `1` the map's own, `0.5` twice as quick. Each player's own (Stick Settings: ACCELERATION TIME). |
| `input.touch_gyro_sensitivity` | `1.0` | `HALO_TOUCH_GYRO_SENSITIVITY` | Android and iOS: the touch controls' gyroscope aiming (the device's own, switched on in the touch controls' options), the view's degrees side to side for each degree the device turns. It goes through `gyro_aim.c` as a controller's gyroscope does (`input.gyro_sensitivity` is the controller's). |
| `input.touch_gyro_vertical_sensitivity` | `1.0` | `HALO_TOUCH_GYRO_VERTICAL_SENSITIVITY` | Android and iOS: the device's gyroscope's up and down, times `input.touch_gyro_sensitivity`. |
| `input.gyro_aim` | `"off"` | `HALO_GYRO_AIM` | Aiming by turning a controller that has a gyroscope (SDL's gamepad sensors: a DualSense, a DualShock 4, a Switch Pro Controller or Joy-Cons, a Steam Deck's own controls; Settings > Controls > Controller > Gyro & Flick Stick): `"off"`; `"on"`, always; `"hold"`, while `input.gyro_button` is held; `"pause"`, always but while it is held (to bring the controller back to the middle, a ratchet); `"touch"` (Thumb on Stick), while the thumb rests on the right stick, on a controller whose sticks sense touch (a Steam Deck's own controls and the Steam Controller: SDL's drivers give the touch as the gamepad's misc4 button; on another controller it turns nothing, and the log says so). The gyroscope turns the view as the mouse does, a direct turn added to the stick's after the aim assist's magnetism has acted on that, so the magnetism never slows or drags it (the bullets' autoaim stays, as for the mouse); zoomed in, it turns as the mouse does (`input.zoom_sensitivity`), and with `display.direct_camera` the drawn view takes what has come since the frame's input, as it does the mouse's. The sensors are on only while it is not `"off"` (or a calibration runs). It calibrates itself whenever the controller is held still for a second (its reading at rest, the bias, taken off), and Calibrate measures it put down. Under Steam Input the game is given Steam's virtual controller, which has no gyroscope: the log says so, and Gyro & Flick Stick's GYRO row shows STEAM INPUT HAS IT with how to turn it off (on a Steam Deck: Steam > OpenH1 > the controller icon > Disable Steam Input; `install.sh` turns it off for a new install, "Steam Deck"). Written from Jibb Smart's published descriptions of the methods (GyroWiki: player space, soft tiered smoothing, the flick stick); `port/linux/src/gyro_aim.c`. |
| `input.gyro_button` | `"touchpad"` | `HALO_GYRO_BUTTON` | The button of `input.gyro_aim`'s `"hold"` and `"pause"`: `"touchpad"` (its click), `"left_paddle"`, `"right_paddle"` (the back buttons: an Elite's, a DualSense Edge's, the Steam Deck's L4 and R4), `"misc"` (Capture, Share or the microphone button; on a Steam Deck none, its Quick Access button being Steam's), `"left_bumper"`, `"right_bumper"`, `"left_trigger"`, `"right_trigger"` (pulled half way), `"left_stick"`, `"right_stick"` (their clicks). It still does its own action too (Button Remapping can move that). |
| `input.gyro_sensitivity` | `2.0` | `HALO_GYRO_SENSITIVITY` | The view's degrees side to side for each degree the controller turns: `1` as far, `2` twice as far. |
| `input.gyro_vertical_sensitivity` | `1.0` | `HALO_GYRO_VERTICAL_SENSITIVITY` | The gyroscope's up and down, times `input.gyro_sensitivity`. |
| `input.gyro_space` | `"player"` | `HALO_GYRO_SPACE` | Which turn of the controller turns the view side to side: `"player"`, a turn about the up direction (the accelerometer's gravity, followed by the gyroscope), however the controller is held, flat, upright or between; `"local"`, a turn about the controller's own vertical axis, as if held flat. Up and down is the controller's pitch either way. |
| `input.gyro_smoothing` | `"medium"` | `HALO_GYRO_SMOOTHING` | Steadies the gyroscope's smallest motions, and never a faster turn's; none of a turn is lost: `"off"`; `"medium"`, under 5 degrees a second (the hand's tremor) all, to 2.5 in part, averaged over 60 ms; `"low"` half of each, `"high"` twice. An older version's `true` is `"medium"`, `false` `"off"`. |
| `input.touch_gyro_smoothing` | `"off"` | `HALO_TOUCH_GYRO_SMOOTHING` | Android and iOS: the same for the touch controls' gyroscope (the device's own). |
| `input.flick_stick` | `false` | `HALO_FLICK_STICK` | The right stick as a flick stick (with the default STICK LAYOUT, whose right stick looks): pushed to its rim, you turn to face where it points, relative to the view, over `input.flick_stick_time` (a tenth of a second) (right, a quarter turn right; down, about face); turned round the rim, you turn as it does. The stick no longer looks up and down: the gyroscope does. Its turn is not zoomed, and no aim assist acts on it. |
| `input.flick_stick_time` | `0.1` | `HALO_FLICK_STICK_TIME` | How long a flick of `input.flick_stick` takes, in seconds: `0` turns at once, up to `0.25`; it turns as far either way (fast, then easing in). |
| `input.invert_mouse` | `false` | `HALO_MOUSE_INVERT=1` sets `true` | `true`: the vertical mouse aim is inverted. |
| `input.mouse_aim_assist` | `false` | `HALO_MOUSE_AIM_ASSIST` | `true`: the magnetism of the controller also operates for the mouse. `false`: when the mouse moved after the right stick, the view is not slowed or dragged by a target. The autoaim of the bullets operates in both cases. |
| `controls.<action>` | (the table in "Controls") | `HALO_KEY_<ACTION>` | The keys and mouse buttons of an action, up to two, separated by a comma: `move_forward`, `move_backward`, `strafe_left`, `strafe_right`, `jump`, `crouch`, `walk`, `fire`, `throw_grenade`, `melee`, `reload`, `zoom`, `zoom_in`, `zoom_out`, `vehicle_secondary` (a seat's: it shares its keys with the others), `switch_weapon`, `switch_grenade`, `action`, `flashlight`, `scoreboard`, `pause`, `screenshot`, `report`, `clip`, `hide_hud`, `push_to_talk`, `chat`, `team_chat`, `party_accept`, `vote_yes`, `vote_no`, `ping`. Keys by their names on a US keyboard (`"W"`, `"Space"`, `"Left Ctrl"`, `"F1"`): a key is the one in that place on any keyboard, which Controls Setup shows by its own label (the US name on Android). Buttons: `"Mouse Left"`, `"Mouse Right"`, `"Mouse Middle"`, `"Mouse 4"`, `"Mouse 5"`, `"Wheel"` (either way), `"Wheel Up"`, `"Wheel Down"`. |
| `game.downloaded_maps` | `""` | `HALO_DOWNLOADED_MAPS` | Maps to play as downloaded maps, besides the maps that map sharing downloaded (it names them in `downloaded_maps.txt` in `custom_maps`): their names (`bloodgulch`, `hugeass`), separated by commas, or `"*"` for all the maps. The scripts of a downloaded map cannot change the settings of the player or the games of other players. `debug.txt` names what the game refused. |
| `game.console_log` | `"important"` | `HALO_CONSOLE_LOG` | What the console shows on the screen. `"important"`: bans, players that the host drops for cheating, the reasons that the game refuses a command, and the asserts that stop the game. `"all"`: all the lines. `"none"`: only the asserts that stop the game. The output of a command always shows. `debug.txt` gets all the lines. |
| `game.language` | `""` | `HALO_LANGUAGE` | The language of the menus: `ja`, `de`, `fr`, `es` or `it`. Empty: English. |
| `display.menu_fade` | `false` (Enhanced), `true` (Classic) | `HALO_MENU_FADE` | `true`: choosing a level in the menus fades them to black over a second before the level loads, as on the Xbox. `false`: the level loads at once. `display.graphics` chooses it where it is commented out (refer to "Classic and Enhanced"). |
| `game.enhanced_animations` | `true` (Enhanced), `false` (Classic) | `HALO_ENHANCED_ANIMATIONS` | `true`: the player bipeds' grenade throws keep their legs moving, blended by speed and direction (crouched throws stay crouched, throws in the air use the jump's legs), Warthog and Scorpion riders stay seated to throw and let go of the grips to throw and reload, and a player turns with the aim while throwing, as while meleeing, and in the air, as while running (the original froze the body in a jump and kept the aim within its aiming screen about it, so a shot after turning in the air went between the jump's facing and the crosshair). `false`: the original animations, which freeze the legs during a throw and stand a rider up and the body in the air. The campaign's AI reacts to the player's body, so only `false` plays the campaign exactly as the Xbox did. `display.graphics` chooses it where it is commented out (refer to "Classic and Enhanced"). The enhancements move the players' bodies, and with them where shots go and what they hit, so they are a rule of the game, read as its map begins (a change in the middle of a game of this computer's takes effect with the next): in an OpenH1 network game every machine poses and turns players as the host's setting says (OpenH1 protocol version 21; the turning alone before it); in a Legacy game, and for an OpenCE machine's players, they always turn, as OpenCE turns them, and each machine poses its throws and riders as its own setting says; a demo plays back with its recording's game's (`docs/demos.md`). Settings > Online > Gameplay > Animations. |
| `display.ragdolls` | `true` | `HALO_RAGDOLLS` | `true`: a character killed plays its own death animation and falls limp partway through it, as in Halo 2 and 3 (a body an explosion or a melee blow throws into the air flies in its airborne death animation and goes limp where it lands; a body a vehicle hits goes limp at once and is struck by the vehicle's hull, moving as the vehicle moves, so it rolls up the hood and over or off the side), and comes to rest where it lands: a rigid body ragdoll on Jolt Physics, made from the body's own model, collision model and animation graph (`port/linux/game/ragdolls.c`, from Chupathingy; the idea from jojoxdk's Halo 1 MCC Box3D Physics Mod). The ragdoll stays where the game has the body, so a body is hit where it is drawn: a blow that throws the body throws the ragdoll alike, one that does not move the body only bends it, and any distance between them is drawn back smoothly. `false`: the death animation alone, as on the Xbox. Drawing only: the body's place, hit boxes, saved games, demos and what goes over the network are as before, none of the game's random numbers is drawn, and each machine of a network game has its own (no network version change). Jolt runs in the host (`port/linux/src/jolt_host.h`): the Linux, Windows and macOS builds have it, not Android's, and never a dedicated server. Settings > Online > Gameplay > Ragdolls. Changes at once. |
| `game.workshop_maps` | `true` | `HALO_WORKSHOP_MAPS` | Discover installed Halo CE Steam Workshop maps on desktop. Local MCC packages take precedence. Android uses local packages. |
| `game.mcc_campaigns` | `true` | `HALO_MCC_CAMPAIGNS` | Use explicit MCC campaign metadata for discovery, mission titles, authored ordering and progression. In co-op only the host chooses the next mission. Reopen the map list after changing this. |
| `game.mcc_collections` | `true` | `HALO_MCC_COLLECTIONS` | Group MCC packages by the bundled Workshop collection list, including imported packages identified by a sidecar. Reopen the map list after changing this. |
| `game.mcc_breadcrumbs` | `false` | `HALO_MCC_BREADCRUMBS` | MCC maps: MCC's improved ("breadcrumbs") nav points. Campaign mods built on MCC's own levels (Brutality Evolved's and Ultimate Playable Marine Experience's a30) wake a trail of markers to each objective only when `breadcrumbs_nav_points_active` answers true, and their `breadcrumbs_activate_*` show a marker only then, as MCC's do. `false`: off, as the players who reported them had them in MCC (issue 1658), unless a map sets its own `breadcrumbs_navpoints_enabled_override` (the H1A tools': off by default); `true`: on. The stock `activate_team_nav_point_*` markers are unchanged. Only the host runs a level's scripts, so in co-op the host's setting decides and its markers reach the clients; a demo plays by its recording's (`_demo_rule_mcc_breadcrumbs_bit`). No Settings row. |
| `paths.steam` | `""` | `HALO_STEAM_ROOT` | A Steam folder or library to check first for subscribed Halo CE Workshop items. Automatic discovery also checks Windows registry installations; Linux's `STEAM_COMPAT_CLIENT_INSTALL_PATH`, `$XDG_DATA_HOME/Steam` and home-folder locations; and their library lists. Empty: automatic discovery only. |
| `paths.mcc` | `""` | `HALO_MCC_ROOT` | The Halo MCC install's folder (the one holding `MCC` and `halo1`) that Settings' IMPORT FROM MCC reads (`src/mcc_import.c`, `docs/mcc-import.md`). Empty finds it in Steam's libraries; where none has it, the row's picker asks for MCC's `MCC-WindowsNoEditor.pak` and keeps its install here. |
| `game.campaign_difficulty` | `1` | `HALO_CAMPAIGN_DIFFICULTY` | The difficulty the campaign's Choose Difficulty opens on, the one chosen there last: `0` Easy, `1` Normal, `2` Heroic, `3` Legendary. The menus write it. |
| `game.map_cache_megabytes` | `0` | `HALO_MAP_CACHE_MEGABYTES` | The most the cache of decompressed maps (`z:\cacheNNN.map`, up to 32) may take of the disk, in MB. Settings' Profiles tab sets it as MAP STORAGE: Instant Loading (`0`) or Disk Space Saver (`730`: the Xbox's room; a map is unpacked as it is played and none ahead, `port/linux/game/map_cache_prefill.c` copying only at `0`). A change gives maps up at once, the least useful first, never the map open, and back at `0` copies the stock maps again in the background. `0`: what the disk has room for, short of a twentieth of the disk, at least 2 GB and at most 5 GB, which the cache always leaves free (the system's need is a fixed amount: a twentieth alone kept 23.5 GB of a 471 GB disk free); at least 730 MB (the Xbox's six cache files'). Every stock map takes 3.0 GB (the campaign's 2.4 GB, the multiplayer maps' 0.57 GB, the main menu's 34 MB): the menus' pictures' pass at the first start decompresses them all, and the cache keeps them, so that no later load waits for a map to be decompressed (`port/linux/game/map_cache_prefill.c` copies, in the background, what the pass did not). Short of room, the map played least recently is given up first, and before any played map those never played, the least useful first (the campaign's levels in order, then the multiplayer maps most played); never the map open. The Profiles tab's CLEAR CACHES, under it, shows what the caches take and clears them at the next start, before anything opens them (`port/linux/src/game_caches.c`): this cache, the maps' prepared draws (`z:\prepared`), the menus' pictures (`menu_pictures`), the ambient occlusion's volumes (`world_sdf`), and the renderer's pipeline cache and ASTC textures (the host's). Each is made again as the game plays; that start takes as long as a first start's. Not while another copy of the game runs: the request waits for a start that has the caches to itself. |
| `game.auto_pickup` | `false` | `HALO_AUTO_PICKUP` | Multiplayer's second weapon. `false` (the Xbox's way): a player with an empty weapon slot holds the action button over a weapon to pick it up, as the prompt says. `true` (Custom Edition's way): walking over it picks it up and readies it. The campaign always picks it up on walking over, as on the Xbox, and a player with no weapon at all picks up the first one they walk over either way. Games of this computer alone (split screen, bots) take this computer's, as their map begins; an OpenH1 network game takes its host's, as read in the lobby, which the game record carries to its OpenH1 clients so that their prompts show the host's way (`network_standard_walk_over_pickup`, OpenH1 protocol version 18). A Legacy game, and an OpenCE player in an OpenH1 game, always walk over, as OpenCE plays. WEAPON PICKUP in Settings > Online > Gameplay: HOLD (XBOX) or WALK OVER (CE). |
| `campaign.bigger_battles` | `"off"` | `HALO_BIGGER_BATTLES` | The campaign's battles' size, solo, split screen and a co-op game this computer hosts: `"2x"` or `"3x"` makes each squad of the players' enemies that a level places two or three times as large, placed as co-op's extra enemies are (`port/linux/game/coop_enemies.c`); `"off"`: the original's. With co-op's EXTRA ENEMIES (`network.coop_enemies_mode`) the two multiply: a squad is first grown for the players as EXTRA ENEMIES grows it, then that whole squad is made two or three times as large (two players at PER PLAYER 50% and `"2x"`: a squad of 4 is 6, then 12; STATIC MULTIPLIER 2 and `"3x"`: 6 times). A campaign of this computer alone has no EXTRA ENEMIES, only this. On Legendary, whose squads are already their largest, this setting's share of the extras is half, rounded up (1.5 or 2 times). Read by the host as each level begins (a change counts from the next level or restart); the clients need none of it, the host placing the enemies. A solo saved game keeps its own: `bigbattles.bin` beside `savegame.bin` holds the choice and the extras still waiting for their part of the level or for a dropship's seat, and a loaded save plays at the size it was saved at (one with no such file, saved before it, at the original's); a checkpoint's revert keeps the waiting extras too, in co-op as well. A script that waits for a squad's command list (`ai_command_list_status`) waits for the level's own members, not the extras. BIGGER BATTLES in Settings > Interface > Campaign, and the co-op host's lobby's BATTLE. |
| `campaign.scoring` | `true` | `HALO_CAMPAIGN_SCORING` | Campaign scoring, solo, split screen and a co-op game this computer hosts (`port/linux/game/campaign_score.c`): points for each kill by the enemy (a table in one place: more for tougher enemies, bonuses for headshots, melee, sticks, multi-kills and streaks), times the difficulty, small deductions for deaths and betrayals, and a bonus as a level ends; personal bests per level, difficulty and player count in `campaign_scores.txt` in the config folder. The score only watches the game's own records of deaths and damage: it never changes the game. Read by the host as each level begins; a co-op host sends the score to its OpenH1 clients, and split-screen players share it. `false`: no score is kept, and the clients show none. |
| `game.scenario_help` | `false` | `HALO_SCENARIO_HELP` | The campaign's help screens, which pause the game the first time a player drives a Scorpion or a Banshee on Normal (Assault on the Control Room's and the other levels' `display_scenario_help`, `source/interface/ui_widget.c`). `false`: not shown, the scripts going on as if they had been shown and closed; `true`: shown, as the Xbox and Halo PC did. No Settings row. |
| `game.spartan_link` | `true` | `HALO_GAME_SPARTAN_LINK` | Hosting a team game: whether its players may show their Spartan link (`display.spartan_link`); false, nobody's shows in it. Co-op always has it. An OpenH1 network game takes its host's, as read in the lobby (the game record's `_network_game_no_spartan_link_bit`), and the lobby's LINK or Host Controls' SPARTAN LINK changes it (during a game, from the next game). SPARTAN LINK in Settings > Online > Gameplay. |
| `game.vehicle_hijack` | `true` | `HALO_VEHICLE_HIJACK` | Halo 2's boarding, in the campaign and multiplayer alike (`port/linux/game/vehicle_hijack.c`). A player on foot within about an arm and a lunge (1.5 world units) of an enemy's seat they could get into were it empty (a Ghost's or a Warthog's driver, a Warthog's gunner, a Banshee's pilot low or hovering, the Scorpion's driver; never a turret or a passenger's seat; the vehicle upright, from either side of a side seat, and moving past them no faster than 6 world units a second, nor coming at them faster than a walk) sees "Hold [action] to hijack" in place of entering's prompt; holding the button as for a weapon swap leaps at where the seat will be, holds on, strikes, throws the rider out (alive and unhurt, clear of the vehicle: an AI fights on foot, a player gets their controls back on landing) and takes the seat, in about a second, from the game's own animations. The Scorpion is boarded instead: the jacker rides its top, each melee a blow on the hatch (about three kill its driver at full health, who drives and fights on meanwhile), takes the seat once the driver dies, and jumps off with jump. An enemy is another team's (free for all: anyone else's, but never a squad-mate's in Glassed; the campaign: the Covenant's, never a marine or another player). Games of this computer alone take this computer's, as their map begins; an OpenH1 network game takes its host's, as read in the lobby, and the lobby's HIJACK (the host's) or Host Controls' VEHICLE HIJACKING changes it, and this setting, for everyone (`network_standard_vehicle_hijack`). A Legacy game never hijacks, as OpenCE plays. VEHICLE HIJACKING in Settings > Online > Gameplay. |
| `game.ally_weapon_swap` | `true` | `HALO_ALLY_WEAPON_SWAP` | Halo 2's weapon swap with an ally, in the campaign (`port/linux/game/ally_weapon_swap.c`). A player on foot facing an armed ally (an AI on the player's side: a marine, the crew, Sergeant Johnson, whoever the level's scripts make one), close enough to touch, sees "Hold [action] to swap weapons"; holding the button as for a weapon swap trades the weapons in their hands: the player takes the ally's, rounds and all, and the ally the player's. As in Halo 2, an ally takes any weapon, one its animations have none for too (a marine has none for the plasma pistol, nor crouching for the plasma rifle), and holds and fires it with the animations of the first weapon of the like class it has there (the pistol's for a pistol, the assault rifle's for a rifle); only a weapon from the swap: the ally's other weapons are as the original has them. Never an unarmed ally, one riding or driving, a player in a vehicle, two weapons alike, an empty weapon, or a flag, ball or bomb; any other action on offer (a weapon on the ground, a vehicle) comes first. Games of this computer alone take this computer's, as their map begins; in an OpenH1 co-op game the host decides (`network_standard_ally_weapon_swap`), as for a weapon on the ground. A Legacy game never swaps. SWAP WEAPONS in Settings > Campaign. |
| `game.max_bodies` | `12` | `HALO_MAX_BODIES` | The most dead bodies a multiplayer game keeps on the ground (`port/linux/game/garbage_bodies.c`). The game collects its garbage only once 50 objects per 16 players are on the ground (118 in a game of 38 players, bots included), down to 30 per 16, and never one any player sees, every bot's view included, so a big game's ground filled with bodies, each drawn. Past this many, the oldest body that no person sees goes, each tick: a person sees a body as the game judges a player's view (in their view's clusters, within 45 degrees of their aim, or around them), and while they are dead, their own body, which their death camera watches; a bot's view does not count. A body someone sees stays until nobody does, so none vanishes in front of anyone. `12` is the ragdolls' budget (`display.ragdolls` keeps twelve: past them a body is drawn in the game's death pose again), so every body on the ground is drawn as it fell and their cost stays bounded with them. `0`: the game's own collection only, as the Xbox's. The campaign keeps the game's own either way. It is game state: only the host collects (a client deletes the host's objects on its word), so its setting decides, read as the map begins (`network_standard_max_bodies`), and a demo plays by its recording's. No Settings row. |
| `game.glassed` | `false` | `HALO_GLASSED` | For testing: `true` adds Glassed to the end of the gametype lists, a battle royale on The Silent Cartographer built from Royale's parts (`port/linux/game/royale.c`; refer to "Glassed"). The host's counts: a player who joins takes the host's game. |
| `game.duel` | `false` | `HALO_DUEL` | For testing: `true` adds Duel to the end of the gametype lists, a free-for-all game type of rounds on the normal multiplayer maps (`port/linux/game/duel.c`; refer to "Duel"): two players fight with one life a round, the winner stays on and the rest wait in line and watch. The host's counts: a player who joins takes the host's game. |
| `game.spectate_on_death` | `"off"` | `HALO_SPECTATE_ON_DEATH` | While a player is dead and waiting to respawn in co-op (network or split screen) or a team game: `"teammates"` shows a living teammate's view through their eyes, full screen in that player's window (their eye, their aim eased over a few frames as the host sends a far player's less often, their weapon's zoom, their first-person weapon and arms, their body hidden), with WATCHING and the teammate's name and the button for the next (A, or the jump key) at the bottom; a teammate in a seat whose camera follows the vehicle is watched from behind. It is drawn from this computer's copy of the game: nothing is sent. A free-for-all game shows nobody's view (the game's death camera), nor does one with no teammate alive; when the one watched dies the view goes to the next. Respawning, a cutscene and the game's end hand the view back (`port/linux/game/dead_spectate.c`). `"off"`: the game's death camera, and network co-op's view of a teammate from behind, as before. WHILE DEAD in Settings > Online > Gameplay. |
| `game.sim_rate` | `60` | `HALO_SIM_RATE` | How many steps a second the game takes for what moves: a player's own movement and aim, the vehicle they drive, the AI's bipeds, projectiles, thrown items, and the VR mode's throws and grabs. `30` (as the game was made), `60` or `120`: 1, 2 or 4 steps inside each of the game's 30 ticks a second. A player tracking a moving target can hit it more often at `60` and `120`, since the aim and the shot are taken at each step, but a hit does the same damage at every rate. Everything else keeps the 30 ticks: the AI's decisions, scripts, cinematics, animations, timers, other vehicles (the AI's, empty ones), saved games and the network. Any other value is `30` (refer to "Simulation rate" in "How the port operates"). It applies to games of this computer alone: the campaign, split screen and games with bots (a split screen game runs as a network game of one computer that takes no other). Network games with other computers use the rate the game agreed on, hosting or joining: `30` in a Legacy game (OpenCE's netcode steps at 30), and the host's `network.sim_rate` in an OpenH1 game. The playback of a saved film is always `30`. TICK RATE in Settings > Online > Gameplay: ORIGINAL (30), 60 or 120. A change applies from the next tick. Where the game sets the setting aside (a network game with other computers, a film's playback), the row is locked: dimmed, at the game's rate (ORIGINAL (30) in a Legacy game), passed over, and OK leaves the setting as it was. |
| `game.priority` | `"normal"` | `HALO_PRIORITY` | Linux: the game's CPU priority as it starts. `"normal"` runs it at the normal priority (nice 0) whatever its launcher ran at: a new program takes its launcher's niceness, and a launcher may run low (CachyOS's `ananicy-cpp` runs Steam at nice 16, so the games Steam starts did too, behind every other program's work). Raising it back needs `RLIMIT_NICE` or RealtimeKit, which a desktop has; the host logs `priority: started at nice <n> (the launcher's), now 0`, or says it could not. `"inherit"` keeps the launcher's. The audio threads raise their own as before. Read by the host as it starts (`port/android/host/host_common.c`). |
| `game.unlock_all_levels` | `false` | `HALO_UNLOCK_ALL_LEVELS` | `true`: a profile created afterward starts with all the campaign levels finished on all the difficulties. `false`: a new profile starts at The Pillar of Autumn, and each level opens when you finish the level before it, as on the Xbox. Existing profiles keep their progress. To start a profile over, type `profile_reset_campaign` in the console. |
| `bots.count` | `0` | `HALO_BOTS` | Computer players (bots) in a game this computer hosts (any gametype but Race): `0` to `64` join its lobby with the players, as far as the game has room: a local (split screen) game, or a system link or internet one, where the host plays them and the other machines see them as players (`bots.make_room`). `0`: none, as in the stock game. The lobby's BOTS writes it (ADD n: n; FILL TO: 64). Refer to "Bots". |
| `bots.skill` | `"normal"` | `HALO_BOT_SKILL` | How well the bots play: `"easy"`, `"normal"`, `"heroic"` or `"legendary"`: how soon they react, how far and how wide they see, how large their aim error is and how fast it settles, how fast they turn. The lobby's BOT SKILL writes it. |
| `bots.teams` | `"even"` | `HALO_BOT_TEAMS` | In a team game: `"even"` puts the bots on both teams, evening them with the players; `"against"` puts them all on the team the players are not on. The lobby's BOT TEAMS (EVEN or AGAINST YOU) writes it. |
| `bots.make_room` | `true` | `HALO_BOTS_MAKE_ROOM` | With bots: a bot leaves as a player joins, so that the game has no more than `bots.fill_to` players and bots, and comes back as a player leaves (the lobby's FILL TO). `false`: the bots stay, and a network game's most players are its players' alone (the lobby's ADD). Refer to "Bots". |
| `bots.fill_to` | `16` | `HALO_BOTS_FILL_TO` | With `bots.make_room`, the players and bots a game is filled to (2 to 128; no more than its most players). The lobby's FILL TO writes it. |
| `bots.tactics` | `false` | `HALO_BOTS_TACTICS` | In team games, a team's bots play together: they keep apart (about five metres) and within reach of each other, fire at the enemy a teammate is hurting and take angles apart on one enemy, go after a teammate's killer while that player's shields are down, close in together after a kill and fall back together when the fight goes against them, and share out the power weapons and the escort of a human teammate (the best placed bot takes each). `false`: each bot plays on its own; measured, the team play slows the fights and wins no more (refer to "Bots"). |
| `bots.share_sightings` | `true` | `HALO_BOTS_SHARE_SIGHTINGS` | A team's bots share the enemies they see, each sighting reaching the team's other bots `bots.share_delay` after it, as a callout would; it counts for where they go and look, never for their aim (a bot fires only at what it sees). `false`: a bot knows only what it saw itself. |
| `bots.share_delay` | `1.0` | `HALO_BOTS_SHARE_DELAY` | With `bots.share_sightings`: the seconds from a bot's sighting of an enemy to its teammates' knowing of it (0 to 5). |
| `bots.vehicles` | `true` | `HALO_BOTS_VEHICLES` | On maps with open ground, the bots use the vehicles as people do: they ride a teammate's Warthog (the gun first), drive a Warthog, a Ghost or a Scorpion and fly a Banshee they find near, run players down, circle a fight for their gunner, make strafing runs in a Banshee, put an overturned vehicle back on its wheels, and get out of one stuck or overturned (refer to "Bots"). `false`: the bots stay on foot. |
| `bots.control` | `false` | `HALO_BOT_CONTROL` | `true`: scripts and agents on this computer direct the bots of the games it hosts (`goath1 bots <command>`): orders, traits, adding and removing bots. The game listens on 127.0.0.1 alone, with a token it writes to `bot_control.txt` next to `config.toml`, new each time. Also `halo --bot-control`. A dedicated server takes the same commands from its admins (RCON, HTTP: `bots <command>`) whatever this says. Refer to `docs/bot_control.md`. |
| `bots.control_port` | `25190` | `HALO_BOT_CONTROL_PORT` | With `bots.control`: the TCP port of 127.0.0.1 it listens on (the next nine if that one is taken). |
| `demo.record` | `false` | `HALO_DEMO_RECORD` | `true`: every game this computer plays or hosts (the campaign, split screen, games with bots, a network game it hosts, a dedicated server's) is recorded as a demo in the data root's `demos/` folder: each tick's input and whatever reached the game from elsewhere, which plays back exactly (`docs/demos.md`). A game joined on another machine is not recorded yet. Off by default. |
| `demo.keep_count`, `demo.keep_megabytes` | `20`, `2048` | `HALO_DEMO_KEEP_COUNT`, `HALO_DEMO_KEEP_MEGABYTES` | The most demos kept, and the most they may take of the disk in MB, whichever is less: the oldest are deleted as a new one begins. A pinned demo (moved to `demos/kept/`) is never deleted nor counted. |
| `demo.snapshot_seconds` | `10.0` | `HALO_DEMO_SNAPSHOT_SECONDS` | How often a demo keeps the whole game state, in seconds, for its playback to seek to. |
| `demo.clip_seconds` | `30.0` | `HALO_DEMO_CLIP_SECONDS` | How much of the demo before it the clip key marks, in seconds. |
| `demo.play` | `""` | `HALO_DEMO_PLAY` | A demo to play as the game starts (its file; also `halo --demo <file>`). Its map loads at its difficulty, and its game plays as recorded; nothing of the player's saved games is read or written. A demo of another build is refused, with the reason. |
| `paths.data` | `""` | `HALO_DATA_ROOT` | The data root. Refer to "Start the game". |
| `paths.saves` | `""` | `HALO_SAVE_ROOT` | The save root. Refer to "Files and folders". |
| `paths.logs` | `""` | `HALO_LOG_ROOT` | The folder of `debug.txt`, `bans.txt` and `cheaters.txt`. Empty: the data root. With it, the data root can be read-only (a dedicated server's maps mounted so). |
| `paths.custom_maps` | `""` | `HALO_CUSTOM_MAPS_ROOT` | The `custom_maps` folder (Custom Edition maps, with their `bitmaps.map`, `sounds.map` and `loc.map`). Empty: the one in the data root. |
| `paths.mcc_maps` | `""` | `HALO_MCC_MAPS_ROOT` | The `mcc_maps` folder (Halo 1 MCC maps and packages, campaign mods in their own folders, `docs/mcc_maps.md`), under any name. Empty: the one in the data root. Shared packages downloaded in a game are staged in an `mcc_staging` folder beside it. |
| `network.address` | `""` | `HALO_NET_ADDRESS` | The IPv4 address of this machine for system link. Refer to "Play on one computer". |
| `network.broadcast` | `""` | `HALO_NET_BROADCAST` | IPv4 addresses, with commas between them, that get the broadcasts of the game. Empty: 255.255.255.255. |
| `network.port` | `5150` | `HALO_NET_PORT` | The UDP port of system link games (the Xbox's); the clients' is the next. Another port lets copies of the game host side by side on one computer (tests, dedicated setups). A LAN game on another port is found only by machines set to the same port. Refer to "Play on one computer". |
| `network.online` | `true` | `HALO_NET_ONLINE` | `true`: internet play. `false`: system link on the local network only. |
| `network.join_from_clipboard` | `true` | `HALO_NET_JOIN_FROM_CLIPBOARD` | `true`: when the game comes to the front, it joins the game of an invite link on the clipboard. |
| `network.tunnel_port` | `0` | `HALO_NET_TUNNEL_PORT` | The UDP port for internet play. `0`: the game selects a port. Refer to "Internet play". |
| `network.allow_upnp` | `true` | `HALO_NET_ALLOW_UPNP` | `true`: internet play can ask the router to forward its port (UPnP). `false`: the game does not ask. Refer to "Internet play". |
| `network.public_lobby` | `true` | `HALO_NET_PUBLIC_LOBBY` | `true`: the server browser. Public games are listed, and Join Game > Server Browser shows them. `false`: no games are listed or shown. Refer to "Server browser". |
| `network.browser_show_full` | `true` | `HALO_NET_BROWSER_SHOW_FULL` | `false`: the server browser and the local network's list hide full games. Their Filters page. Refer to "Server browser". |
| `network.browser_show_empty` | `true` | `HALO_NET_BROWSER_SHOW_EMPTY` | `false`: the server browser and the local network's list hide games with no player. Their Filters page. |
| `network.browser_show_password` | `true` | `HALO_NET_BROWSER_SHOW_PASSWORD` | `false`: the server browser hides games that need a password. Their Filters page. |
| `network.browser_ping` | `0` | `HALO_NET_BROWSER_PING` | The server browsers list only games whose ping is under this many milliseconds (300, 250, 150, 100 or 50); `0` lists every game. A game whose ping is not known (a local network game's, a dedicated server's, one still being timed) is listed. Their Filters page. |
| `network.browser_tick` | `"any"` | `HALO_NET_BROWSER_TICK` | The server browsers list only games of this tick rate: `"30"`, `"60"` or `"120"` (OpenH1 games at that rate), or `"legacy"` (OpenCE's netcode). Their Filters page. |
| `network.browser_game_type` | `"any"` | `HALO_NET_BROWSER_GAME_TYPE` | The server browsers list only games of this type: `"slayer"` (free for all), `"team_slayer"`, `"ctf"`, `"oddball"`, `"king"`, `"race"`, `"swat"`, `"infection"`, `"gun_game"`, `"coop"` or `"pro_2v2"`. Their Filters page. |
| `network.browser_tab` | `"all"` | `HALO_NET_BROWSER_TAB` | The server browsers' tab, the one shown last: `"all"`, `"dedicated"`, `"openh1"`, `"legacy"`, `"coop"` or `"favorites"`. The browsers write it. |
| `network.browser_sort`, `network.browser_sort_descending` | `"players"`, `true` | `HALO_NET_BROWSER_SORT`, `HALO_NET_BROWSER_SORT_DESCENDING` | The column the server browsers sort by, the one chosen last (`"players"`, `"ping"`, `"server"`, `"map"` or `"mode"`), and its way (`true`: the most first, or Z to A). The browsers write them. |
| `friends.share_status` | `true` | `HALO_FRIENDS_SHARE_STATUS` | Show your friends that you are online, and where, and let them join you (Multiplayer > FRIENDS). Only your friends can read it. `false` appears offline: nothing is published, and you still see your friends. Refer to "Friends". |
| `network.host_public` | `true` | `HALO_NET_HOST_PUBLIC` | `true`: a new game of Create Game > Internet starts as PUBLIC. `false`: it starts as PRIVATE. LISTING in Server Setup changes it for each game. Refer to "Server browser". |
| `network.game_mode` | `"openh1"` | `HALO_NET_GAME_MODE` | When you host: `"openh1"`, an OpenH1 game ("OpenH1 60 Tick" and the like) at the tick rate `network.sim_rate` sets, which OpenCE players can join too, at 30, with `network.allow_opence`; `"legacy"`, OpenCE's netcode at 30 ticks a second for everyone. `"standard"` is the same as `"openh1"`. Server Setup's GAME row (OPENH1 30 TICK, OPENH1 60 TICK, OPENH1 120 TICK or LEGACY) writes it and `network.sim_rate`. Read when hosting starts, and again when the game is started from Server Setup if no one has joined yet. Refer to "OpenH1 and Legacy games" in NETCODE.md. |
| `network.sim_rate` | `120` | `HALO_NET_SIM_RATE` | When you host an OpenH1 game: its tick rate, `30`, `60` or `120`. Every machine in the game uses it from the start of the game to its end, and each player's sub-step inputs go to every machine (NETCODE.md, "Sub-step inputs"). The server browser shows it before each game's gametype ("60 SLAYER"; a Legacy game's 30). |
| `network.client_budget` | `256` | `HALO_NET_CLIENT_BUDGET` | When you host: the most KB a second the game's datagrams send each client before what that client can't react to (players and moving objects far from its players and out of their sight) goes to it less often, up to four times less (still under a second apart). Anything near its players or in their sight is never held back. The default is about ten times what a crowded 16-player game at 120 sends a client, so it changes nothing on a LAN or a good connection; set it lower when hosting over a slow upload. `0`: no budget. Refer to "Presses to far clients" in NETCODE.md. |
| `network.allow_opence` | `false` | `HALO_NET_ALLOW_OPENCE` | When you host an OpenH1 game: `true` lets OpenCE players join it too (`false`, the default: OpenH1 players only; a Legacy game, `network.game_mode`, is the one to play with OpenCE players). They play at 30 ticks a second, as they do in a Legacy game, while OpenH1 players play at `network.sim_rate`. OpenCE players see the game as any game of OpenCE's; the host sends them exactly what a Legacy host sends. Read with `network.game_mode`. Refer to "OpenCE players in an OpenH1 game" in NETCODE.md. |
| `network.opence_welcome` | `true` | `HALO_NET_OPENCE_WELCOME` | When you host: tell each OpenCE player, a few seconds after they load into a game, "This server runs GOAT H1." and "Get it free at goath1.com for smoother 60 and 120 tick games.", in the text chat as lines from no player. Once a player while you host, in any kind of game. OpenH1 players don't see it, and OpenCE shows no chat in a public game joined from its server browser. `false`: no welcome. Refer to "OpenH1 and Legacy games" in NETCODE.md. |
| `network.coop_friendly_fire` | `"on"` | `HALO_NET_COOP_FRIENDLY_FIRE` | Whether the players of an online co-op game hurt each other: `"off"`, `"on"`, `"shields_only"` or `"explosives_only"`. FRIENDLY FIRE in co-op's Server Setup > Co-op Options writes its choice here. Their AI allies they hurt as `network.coop_ally_friendly_fire` says. |
| `network.coop_public` | `false` | `HALO_NET_COOP_PUBLIC` | `true`: an online co-op game (Create Game > Internet, a SINGLEPLAYER map) starts as PUBLIC. `false`: it starts as PRIVATE. LISTING in co-op's Server Setup writes its choice here. Refer to "Server browser". |
| `network.coop_team_wipe` | `"auto"` | `HALO_NET_COOP_TEAM_WIPE` | TEAM WIPE in Server Setup > Co-op Options: `"auto"` reverts the checkpoint in a PRIVATE game and only respawns the team in a PUBLIC game (a dedicated server's: `server.public` with internet play). `"revert"` or `"respawn"` overrides visibility; a password does not make a PUBLIC game private. Changed players/machine assignments fall back to position-only respawn with a host diagnostic. A missing checkpoint also uses position-only respawn. Scripted mission failures keep their existing revert behavior. |
| `network.coop_ally_friendly_fire` | `true` | `HALO_NET_COOP_ALLY_FRIENDLY_FIRE` | Whether the players of an online co-op game hurt their AI allies (the Marines, Captain Keyes, the Sentinels while they are allies), as in the campaign. `false`: the players' weapons, grenades, melee and vehicles do them no harm, so that no player can kill the allies a level needs. The allies' and enemies' own damage is unchanged. ALLY FRIENDLY FIRE in co-op's Server Setup > Co-op Options writes its choice here; the host sends it with the game's settings. |
| `network.coop_own_friendly_fire` | `true` | `HALO_NET_COOP_OWN_FRIENDLY_FIRE` | Whether this machine's players hurt, and are hurt by, the other players of an online co-op game. Two players hurt each other only if both have it `true`, and then as the host's `network.coop_friendly_fire` says. FRIENDLY FIRE in that game's pause menu writes its choice here. A player away from the controls for over 70 seconds is hurt by every player, whatever either chose. |
| `network.coop_player_collisions` | `true` | `HALO_NET_COOP_PLAYER_COLLISIONS` | Whether the players of an online co-op game bump into each other. `false`: they walk through each other, so that one cannot block a doorway or stand on another; they still bump into the AI's characters. PLAYER COLLISIONS in co-op's Server Setup > Co-op Options writes its choice here. |
| `network.coop_enemies_mode` | `"per_player"` | `HALO_NET_COOP_ENEMIES_MODE` | Online co-op's extra enemies: `"none"`; `"per_player"`, each squad of enemies that a level places grows by `network.coop_enemies` for each player past the first; or `"multiplier"`, each squad is `network.coop_enemies_multiplier` times as large, for any number of players. The extra enemies stand around the squad's places, each on free ground of its own (spaced by its size; a firing position of the encounter's when the squad's ground is full, or none), are placed once the part of the level they start in is loaded, and idle out of step with each other; those that a dropship has no seats for drop out of it after its passengers. EXTRA ENEMIES in co-op's Server Setup > Co-op Options writes its choice here. |
| `network.coop_enemies` | `50` | `HALO_NET_COOP_ENEMIES` | The extra enemies per player, a percentage from `25` to `200`: for each player past the first, each squad of enemies gets this much of itself more (`100`: as many again, so four players meet four times the squad), up to 8 times the squad however many players there are. PER PLAYER in co-op's Server Setup > Co-op Options writes its choice here. |
| `network.coop_pickups` | `"none"` | `HALO_NET_COOP_PICKUPS` | EXTRA PICKUPS in co-op Server Setup > Co-op Options. Modes: `"per_player"`, `"multiplier"`, `"none"`. Static mode uses the shared MULTIPLIER, capped at 8x. In per-player mode, the host scales scenario-placed campaign weapons, grenades, health kits, overshields and active camouflage by the shared PER PLAYER percentage, capped at 8 times their original count. Fractions are distributed over placements of the same item. Copies retain weapon ammunition and use clear nearby floor in the active BSP. No safe space or capacity means no extra pickup. Enemy drops, inventory and vehicles are excluded. Script-created supplies count surviving copies against their placement budget. Checkpoints retain pending counts and copies together, without multiplying again on restore. |
| `network.coop_vehicles` | `"none"` | `HALO_NET_COOP_VEHICLES` | EXTRA VEHICLES after EXTRA PICKUPS in Co-op Options. Modes: `"per_player"`, `"multiplier"`, `"none"`. Each authored driveable vehicle supplies floor((players - 1) * Per Player * 2 / 300) extra copies in per-player mode, or floor((Multiplier - 1) * 2 / 3) extras in static mode, one at a time after a player drives the previous one clear of the home by the sum of both bounding-sphere radii plus 15%. Vehicle growth has an exact 2/3 modifier before rounding down; the default 50% requires four players for the first copy. Pelican cargo uses its unloaded resting position. Only the host spawns; obstructed pads and exhausted object capacity wait. Copies have no script name or AI passengers. In-memory checkpoint reverts restore the home table and budgets together; loading a disk/core checkpoint without that table forgets its old homes. None by default. |
| `network.coop_enemies_multiplier` | `2` | `HALO_NET_COOP_ENEMIES_MULTIPLIER` | The shared static multiplier, `2` to `32`, for options set to STATIC MULTIPLIER. Enemy squads are this many times as large; pickups are capped at 8x; vehicles supply floor((Multiplier - 1) * 2 / 3) extra copies. MULTIPLIER in co-op's Server Setup > Co-op Options writes its choice here. |
| `network.voice_lobby` | `true` | `HALO_NET_VOICE_LOBBY` | When you host: `true`, all players hear all players in the lobby, before and after a game. |
| `network.voice_mode` | `"team_global_enemy_proximity"` | `HALO_NET_VOICE_MODE` | When you host: who hears whom during a game. `"off"`; `"team_proximity"` (teammates who are near); `"team_enemy_proximity"` (all players who are near); `"team_global"` (all teammates); `"team_global_enemy_proximity"` (all teammates, and enemies who are near). Refer to "Voice chat". |
| `network.voice_kbps` | `24` | `HALO_NET_VOICE_KBPS` | When you host: the voice quality in the lobby and in a game, in kilobits per second, `8` to `64`. |
| `network.voice_proximity` | `15.0` | `HALO_NET_VOICE_PROXIMITY` | When you host: the distance in world units (1 unit is approximately 3 metres) at which players are near, for voice chat. `5` to `100`. |
| `network.chat_channels` | `"all"` | `HALO_NET_CHAT_CHANNELS` | The text chat's channel each local player chose last (by Y, a team or vehicle chat button, Tab, or D-pad Up and Down on the on-screen keyboard), which T (`controls.chat`) and a controller's D-pad Up open the chat on: a word for each player in turn, separated by commas, `"all"`, `"team"` or `"vehicle"` (as `"team,all"`). A team's opens to all the players in a game without teams, a vehicle's to the team (or all) on foot. The chat writes it. Refer to "Text chat". |
| `network.pings` | `true` | `HALO_NET_PINGS` | When you host (or play on one computer): let the players ping (`controls.ping`; a controller's D-pad Right), in co-op, in games with teams and in Glassed (for its squads). PINGS in Server Setup > Teamplay Options (in co-op, Voice and Voting) writes its choice here. Refer to "Pings". |
| `network.text_chat` | `"on"` | `HALO_NET_TEXT_CHAT` | When you host: the text chat. `"on"`, lines with links refused; `"links"`, links allowed; `"off"`, no chat (in either case). Listed in the server browser or not. TEXT CHAT in Server Setup > Teamplay Options (in co-op, Voice and Voting) writes its choice here. Refer to "Text chat". |
| `network.lobby_text_chat` | `true` | `HALO_NET_LOBBY_TEXT_CHAT` | When you host: `true`, the lobby has its text chat, before and after a game, where every player reads every other (OpenH1's players: OpenCE's lobby has none), its links as `network.text_chat` says. Host Controls' LOBBY TEXT CHAT writes it. Refer to "Text chat". |
| `network.host_playlist` | `""` | `HALO_NET_HOST_PLAYLIST` | When you host: the games played one after another, each after the last one's scores: `map[:gametype[+rule=value...]]`, separated by commas, as a dedicated server's `server.rotation` (`docs/dedicated_server.md`). Host Controls' PLAYLIST and MAPS write it, and the console's `host_playlist`. Empty: you pick each game. Refer to "Host Controls". |
| `network.votekick` | `true` | `HALO_NET_VOTEKICK` | When you host: `true`, the players can vote to kick a player. Refer to "Security". `false`: no votes. VOTE KICK in Server Setup > Teamplay Options (in co-op, Voice and Voting) writes its choice here. |
| `network.votekick_threshold` | `"dynamic"` | `HALO_NET_VOTEKICK_THRESHOLD` | When you host: the yes votes that a vote (to kick, to end the game) needs, of the players who can vote. `"dynamic"`: scaled with the players, more than half up to 8 players, 40% (at least 5) up to 32, 30% (at least 13) above. `"static"`: `network.votekick_percent` of them, rounded up. At least 2 in both cases, and more yes than no. Only in config.toml (and a dedicated server's `sv_set`), not in the menus. |
| `network.votekick_percent` | `50` | `HALO_NET_VOTEKICK_PERCENT` | When you host, with `network.votekick_threshold = "static"`: the percentage of the players who can vote that must vote yes (`1` to `100`). For a vote to kick, never more than the players who can vote yes (the player of the vote cannot). |
| `network.vote_end_game` | `true` | `HALO_NET_VOTE_END_GAME` | When you host: `true`, the players can vote to end the game (`!endgame` in the chat; F1 votes yes, F2 no), counted as a vote to kick. The game ends with its scores, as `sv_end_game` ends it. `false`: no such votes. |
| `network.votekick_minutes` | `5` | `HALO_NET_VOTEKICK_MINUTES` | When you host: the minutes that a player must play on the server before the player can start a vote to kick (`0` to `60`). To vote, a player must play for 2 minutes, or for this time if it is less. |
| `network.votekick_ban_minutes` | `30` | `HALO_NET_VOTEKICK_BAN_MINUTES` | When you host: the minutes that a player who is kicked by a vote cannot join again (`1` to `1440`). |
| `network.shield_effects` | `overshield` | `HALO_NET_SHIELD_EFFECTS` | Host: the shield effects every player of a network game sees, whatever their own settings, so that none sees what another does not: `stock`, `glow` (`display.shield_glow`), `light_show` (its Light Show intensity), `overshield` (`display.overshield_effect`), `glow_overshield` or `light_show_overshield`; or `players`, not synced: each player sees their own settings' (PLAYERS' OWN). The default, `overshield`, shows every player the overshield effect and no shield glow, the same for all. Sent to each client when it is ready and when it changes (`network_shield_effects.c`); a client draws stock until it has it. An online co-op game is always each player's own, whatever the host chose: the players play together. SHIELD EFFECTS in Server Setup > Player Options writes its choice here. |
| `network.allow_headshot_indicator` | `false` | `HALO_NET_ALLOW_HEADSHOT_INDICATOR` | Host: whether the players of your games may see their headshot indicator (`display.headshot_indicator`, each player's own; Settings > Video > First Person's ALLOW HEADSHOT DOT). Off unless the host turns it on, as vehicle hijacking is. `true` allows it for your own players and, in an OpenH1 game, its OpenH1 clients: the game record carries it, read in the lobby as hit sounds' rule is (`_network_game_no_headshot_indicator_bit`, `network_standard_headshot_indicator_allowed`, OpenH1 protocol version 37). A Legacy host cannot say, so its clients show none. |
| `network.allow_hit_sounds` | `true` | `HALO_NET_ALLOW_HIT_SOUNDS` | Host: whether the players of your games may hear their hit sounds (`audio.hit_sounds`, each player's own; Settings > Audio > MULTIPLAYER's ALLOW HIT SOUNDS). `false` forbids them for your own players and, in an OpenH1 game, its OpenH1 clients: the game record carries it, read in the lobby as `game.auto_pickup` is (`_network_game_no_hit_sounds_bit`, `network_standard_hit_sounds_allowed`, OpenH1 protocol version 30). A Legacy game's clients cannot be told, and may hear them. |
| `network.fire_origins` | `true` | `HALO_NET_FIRE_ORIGINS` | Host: whether a client's reported hit that the shooter's camera had no line of sight to may still count from where the client says its player's shots leave, when that is not the camera (distributed message 93: a VR build's weapon hand, which may be past a corner the camera is behind). The hand must be within 0.4 world units of the camera, no more than 0.05 behind the eye along the line to the target, 0.2 to its side and 0.1 above it, with the line from the eye to it clear; the host logs how many hits counted only that way. `false`: from the camera and vehicles' guns only (`network_damage.c`). |
| `network.predict_hits` | `true` | `HALO_NET_PREDICT_HITS` | Client of an OpenH1 game (not co-op): its own players' hits on other players on foot are shown at once, dealt to its copy of the target with the least damage the weapon's roll gives (the shield's flare and break, blood, the flinch and pain sound, the death and the body's fall), and the host's states of the target are taken less what those hits took until the host's word on them comes. The host still decides: a kill is announced, with the host's killer and score, when its killing blow comes, and a hit whose word has not come a round trip and half a second on is undone (a player shown dead stands again where they fell, with their weapons). `false`: what a hit does is shown when the host's word comes (`network_damage.c`, `port/linux/NETCODE.md`). |
| `network.block_mouse_aim_assist` | `false` | `HALO_NET_BLOCK_MOUSE_AIM_ASSIST` | Host: Player Options > Aim Assist, Allowed or Block M+KB. Block overrides optional mouse magnetism while mouse/keyboard aims, including on the host, without changing the saved preference. Controllers and touch retain their existing behavior; bullet autoaim is unchanged. |
| `network.map_share` | `true` | `HALO_NET_MAP_SHARE` | When you host: send a player who joins without the game's Custom Edition map the map, and the resource maps that it needs and that the player does not have. SHARE MAPS in Server Setup > Map Sharing writes its choice here. Refer to "Map sharing". |
| `network.vehicle_riding` | `false` | `HALO_NET_VEHICLE_RIDING` | Host: with `true`, a player standing on a moving vehicle is carried by it, turns with it, lands back on it after a jump and keeps its motion when stepping or jumping off; the vehicle it stands on does not hurt it. The base setting (co-op's options in Server Setup write it). In multiplayer (online, system link, split screen) the gametype's VEHICLE RIDING rule under Vehicle Options, saved with the gametype, overrides it; a gametype without the rule is off, whatever this setting says (stock gametypes and older saved ones have none). A co-op rotation entry's `riding` rule overrides it for that entry. Changes count from the next map; clients use the host's decision, including when joining mid-map, and its `debug.riding_` values. Film playback and the editor never ride. Saved games of builds before this setting are not offered or loaded. No row in the Settings menu. A map can choose for itself, winning over the base setting, the gametype and the dedicated override until the next map: with `(global boolean vehicle_riding true)` (or `false`; its value at the map's start counts, a later `set` does not), or with `(vehicle_riding true)` or `(vehicle_riding false)` in a startup script, which counts only on the map's first tick and wins over the global. The old `game.vehicle_riding` name is not read. |
| `network.map_share_upload` | `1024` | `HALO_NET_MAP_SHARE_UPLOAD` | When you host: the most kilobytes per second that the game sends of maps (`16` to `256000`, 250 MB/s). UPLOAD LIMIT in Server Setup > Map Sharing writes its choice here. |
| `network.map_seed` | `true` | `HALO_NET_MAP_SEED` | When you play in the game of another machine: help send its map to players who join without it. HELP SEND MAPS in Settings > Network Setup > Map Sharing. |
| `network.map_seed_upload` | `256` | `HALO_NET_MAP_SEED_UPLOAD` | When you play in the game of another machine: the most kilobytes per second that the game sends of maps to other players (`16` to `10240`, 10 MB/s). UPLOAD LIMIT in Settings > Network Setup > Map Sharing. |
| `network.map_download` | `true` | `HALO_NET_MAP_DOWNLOAD` | When you join a game on a Custom Edition map that you do not have: download it from the players of the game. `false`: leave the game and show which map is missing. DOWNLOAD MAPS in Settings > Network Setup > Map Sharing. |
| `network.coop_join` | `"friends"` | `HALO_NET_COOP_JOIN` | Who can join an online co-op game you host: `"friends"`, your friends see it in their co-op list and join it (it is not listed for strangers); `"anyone"`, it is also listed in everyone's co-op list and the server browser (PUBLIC); `"invite"`, only people with its invite link (your friends are offered no JOIN). Co-op > HOST's WHO CAN JOIN writes its choice here, and LISTING in co-op's Server Setup writes `"anyone"` (PUBLIC) or `"friends"` (PRIVATE). Replaces `network.coop_public`, which most hosts never saw leave PRIVATE. Refer to "Server browser". |
| `network.brokers_file` | `"brokers.txt"` | `HALO_NET_BROKERS_FILE` | The file of the public MQTT brokers that let the machines of an invite find each other, and that carry the listings of the server browser: next to `config.toml` (else the release's, `share/openh1/brokers.txt`), unless a full path. One `host:port` on each line, up to 4; `#` starts a comment. |
| `network.stun_servers` | Google and Cloudflare | `HALO_NET_STUN` | The public STUN servers (`host:port`, with commas between them) that give the internet address of a machine. |
| `network.client_timeout_seconds` | `15` | `HALO_NET_CLIENT_TIMEOUT_SECONDS` | Hosting: the seconds the host waits for a machine it hears nothing from before it drops it (5 to 300; the stock game waits 15). The same seconds are how long each machine's reliable stream waits for its peer to read before it gives up, and how long a host in a game waits for its own network to come back (an address renewed, a wifi drop) before it ends the game; each machine reads its own setting. A longer wait keeps players whose connection stalls (a browser tab in the background), but a machine that is really gone leaves its players frozen for longer. |
| `network.public_address` | `""` | `HALO_NET_PUBLIC_ADDRESS` | Hosting: the internet address the joiners reach this machine at, `host[:port]` (the port forwarded to `network.tunnel_port`), for a server behind a NAT with one forwarded port. It is offered first, and its name is looked up again every 5 minutes. Empty: what STUN and UPnP find. |
| `network.front` | `""` | `HALO_NET_FRONT` | Hosting behind a NAT that no one can connect through: a front, `host[:port]` (2302 if none), a relay of `halo --relay` with `server.front_ports` that gives this machine a public port. Joiners (OpenCE's too) are offered that port after `network.public_address`. The machine registers with its publisher key (`halo --keygen`), which the front must allow. Empty: none. Refer to "Fronts". |
| `network.listings` | `"both"` | `HALO_NET_LISTINGS` | What the server browser lists. `"both"`: the dedicated servers of the master servers first, then the games players host (from the brokers). `"masters"`: the master servers' only. `"brokers"`: the brokers' only. Refer to "Server browser". |
| `network.link_share` | `"when_needed"` | `HALO_NET_LINK_SHARE` | When the game shows a server the Discord account linked to it (Settings > Online > Discord Account > SHOW TO SERVERS): `"when_needed"` (a server that asks, to let you in from a VPN), `"always"` or `"never"`. Refer to "Discord account". |
| `network.use_relays` | `true` | `HALO_NET_USE_RELAYS` | `true`: when another machine is not reached directly in a few seconds, reach it through a relay (a dedicated server, or `halo --relay`). `false`: direct connections only. Refer to "Relays". |
| `network.relays_file` | `"relays.txt"` | `HALO_NET_RELAYS_FILE` | The relays this machine offers when a direct connection fails, next to `config.toml` unless a full path, else next to the game: on each line `host[:port]` (2302 if none), 8 at most. The release's names the project's relay, `net.goath1.com:2302`, which the game also uses when it finds no file (an empty file names none). Refer to "Relays". |
| `network.masters_file` | `"masters.txt"` | `HALO_NET_MASTERS_FILE` | The file of the master servers the server browser asks for dedicated servers, next to `config.toml` unless a full path: on each line an `https://` URL and the master's key (`ed25519:<hex>`), 4 at most. The release's names the project's master (`https://master.goath1.com`) and OpenCE's (`https://master.opencommunityedition.com`); a file that names none (missing, or comments alone) leaves the same two, built in. A file that names any is asked instead of them. Refer to "Dedicated server". |
| `server.enabled` | `false` | `HALO_SERVER` | `true`: run as a dedicated server, as `halo --server` does. Refer to "Dedicated server". The `server.*` settings are written to `config.toml` only by a dedicated server. |
| `server.name` | `"GOAT H1 Server"` | `HALO_SERVER_NAME` | The game's name in the lobby and the server browser: 15 characters of printable ASCII. |
| `server.max_players` | `16` | `HALO_SERVER_MAX_PLAYERS` | The most players (2 to 127). |
| `server.min_players` | `1` | `HALO_SERVER_MIN_PLAYERS` | The players in the lobby before it counts down to a game (1 to 16). |
| `server.password` | `""` | `HALO_SERVER_PASSWORD` | The password the server browser asks for (an invite link joins without it). Empty: none. It is never logged. `HALO_SERVER_PASSWORD_FILE` names a file whose first line is it instead (a container's secret; pinned, as the variable would be). |
| `server.public` | `true` | `HALO_SERVER_PUBLIC` | `true`: the server is in everyone's server browser (on the master servers, with `network.online`). `false`: players join with its invite link, or on the LAN. |
| `server.rotation` | `"bloodgulch:ctf, sidewinder:team_slayer, prisoner:slayer"` | `HALO_SERVER_ROTATION` | The games, played one after another: `map[:gametype[+rule=value...]]`, separated by commas, semicolons or new lines, 64 at most (an entry 255 characters, the whole 4096); a line that begins with `#` is a comment. A map is a multiplayer map's name (`bloodgulch`), `custom_maps\<name>` or a level's path; a gametype is a built-in gametype's name (`slayer`, `team_slayer`, `ctf`...), an OpenCE gametype's (`swat`...), a gametype file's (`gametypes/<name>.toml`) or `file=<saved gametype>`. An entry that cannot be played is left out with a warning. A change of the rotation (a command, the web page, `sv_reload`) keeps its place: the next game is the entry after the one played last. Refer to `docs/dedicated_server.md`, "The rotation". |
| `server.rotation_fallback` | `false` | `HALO_SERVER_ROTATION_FALLBACK` | `true`: with no entry of `server.rotation` that can be played, play `bloodgulch:slayer`. `false`: stop (exit code 3). |
| `server.lobby_seconds` | `15` | `HALO_SERVER_LOBBY_SECONDS` | The seconds the lobby counts down once `server.min_players` are in (0 to 300; `0`: the game starts at once). |
| `server.postgame_seconds` | `12` | `HALO_SERVER_POSTGAME_SECONDS` | The seconds the scores show after a game (0 to 300). |
| `server.empty_seconds` | `30` | `HALO_SERVER_EMPTY_SECONDS` | The seconds a game with nobody in it goes on before it ends. `0`: it does not end. A game whose last player leaves ends at once, as the game ends it. |
| `server.idle_minutes` | `0` | `HALO_SERVER_IDLE_MINUTES` | The minutes a game goes on with no score before it ends. `0`: it does not end. |
| `server.team_start` | `"one"` | `HALO_SERVER_TEAM_START` | A team game. `"one"`: it starts with the players of one team (the next players to join balance the teams). `"both"`: it waits, saying nothing, for a player on each team. `"skip"`: while one player waits, a team game (not one `sv_map` asked for) gives way to the rotation's next entry without teams, if it has one; checked when the lobby opens and again when its countdown would begin. |
| `server.admins` | `""` | `HALO_SERVER_ADMINS` | The players who get Host Controls in the game, beside `admins.txt`'s: their keys for this server (64 hex digits) or key ids (16), separated by commas (`sv_admin` lists the players' key ids). Empty: none. docs/dedicated_server.md, "Admins in the game". |
| `server.motd` | `""` | `HALO_SERVER_MOTD` | A notice each machine sees when it joins (127 characters). Empty: none. |
| `server.game_mode` | `"openh1_120"` | `HALO_SERVER_GAME_MODE` | The games the server hosts: `"openh1_120"` or `"openh1_60"` (or `"openh1_30"`), an OpenH1 game at that tick rate, which OpenCE players join too at 30 while `network.allow_opence` is `true`; `"legacy"`, OpenCE's netcode at 30 ticks a second for everyone. A change waits for the server to be empty, in its lobby. Refer to "OpenH1 games" in `docs/dedicated_server.md`. |
| `server.frame_rate` | `60` | `HALO_SERVER_FRAME_RATE` | The frames a second (30 to 120): how often the server reads what its clients send, sends its own and runs what is due of the game's ticks (and an OpenH1 game's sub-steps). An OpenH1 game's frames come at least as often as its tick rate. A server with no other machine runs 10 frames a second. |
| `server.console`, `server.console_exit_on_eof` | `true`, `false` | `HALO_SERVER_CONSOLE`, `HALO_SERVER_CONSOLE_EXIT_ON_EOF` | `true`: the server takes commands from the standard input; it stops when the standard input ends if `server.console_exit_on_eof` is `true` (a panel can close it), after running the last line, whether or not a line's end ended it. |
| `server.init_file` | `"init.txt"` | `HALO_SERVER_INIT_FILE` | The commands run once at the start, one on each line: in the data root unless a full path. Empty: none. |
| `server.web_port`, `server.web_bind` | `8080`, `"127.0.0.1"` | `HALO_SERVER_WEB_PORT`, `HALO_SERVER_WEB_BIND` | The TCP port and IPv4 address of the web page, its API and the remote console (RCON). `0`: none. With an address beyond loopback, each web password that is set must have 8 characters or more, else the server stops (exit code 3, as for a port it may not bind or an address the machine does not have; a port in use: exit code 4); put a reverse proxy with TLS in front of it. Each server on a machine needs its own port. Read at the start only. |
| `server.web_password` | `""` | `HALO_SERVER_WEB_PASSWORD` | The admin password of the web page (8 characters or more). Empty: the server makes one at the first start, shows it once and writes it here. |
| `server.web_owner_password` | `""` | `HALO_SERVER_WEB_OWNER_PASSWORD` | A password with the owner role, for a supervisor on the server's own machine (a fleet's agent, a panel): over the API and the RCON it does what the standard input does (`quit`, `sv_stop`, `sv_restart`, the owner's settings, the game's console commands, the players' addresses). It signs in from `127.0.0.0/8` alone, never through `server.web_trusted_proxy`; from another address it is refused (`403 forbidden`) and counted as a wrong password. 8 characters or more (else the server exits with code 3). Empty: none. `sv_set` does not change it (`config.toml` and `sv_reload`). |
| `server.web_moderator_password`, `server.web_viewer_password` | `""` | `HALO_SERVER_WEB_MODERATOR_PASSWORD`, `HALO_SERVER_WEB_VIEWER_PASSWORD` | Other passwords: the moderator role (kick, mute, say, the next map, bans of one day at most) and the viewer role (the status, the players and the log; no changes). 8 characters or more when the web port is bound beyond loopback (else the server exits with code 3; on loopback, a warning). Empty: none. `sv_set` changes the moderator password, not the viewer password (`config.toml` and `sv_reload`). Each web password's variable has a `_FILE` form (`HALO_SERVER_WEB_PASSWORD_FILE`, `HALO_SERVER_WEB_OWNER_PASSWORD_FILE`...): when the variable is not set, the file's first line is the password, pinned as the variable would be; read at the start. |
| `server.web_ui` | `true` | `HALO_SERVER_WEB_UI` | `false`: the web port serves the API and RCON, but not the admin page. |
| `server.web_trusted_proxy` | `""` | `HALO_SERVER_WEB_TRUSTED_PROXY` | The address of a reverse proxy in front of the web port: its `X-Forwarded-For` (the last entry, the one the proxy added, an IPv4 or IPv6 address with or without a port), `-Host` and `-Proto` headers are believed, and a sign-in through it with `X-Forwarded-Proto: https` gets a `Secure` cookie. Empty: none. |
| `server.metrics` | `true` | `HALO_SERVER_METRICS` | `true`: the web port serves `/metrics` (Prometheus) without a password. |
| `server.log_format` | `"text"` | `HALO_SERVER_LOG_FORMAT` | The standard output's lines: `"text"` or `"json"`. |
| `server.log_addresses` | `false` | `HALO_SERVER_LOG_ADDRESSES` | `true`: the players' internet addresses and hardware IDs are in the log, the events and the API for every role (the owner's console always has them). |
| `server.log_debug_echo` | `false` | `HALO_SERVER_LOG_DEBUG_ECHO` | `true`: the lines of `debug.txt` are also written to the standard error. |
| `server.status_file` | `""` | `HALO_SERVER_STATUS_FILE` | A file the status (as `/api/status` gives it) is written to every 2 seconds, for a panel without HTTP. Empty: none. |
| `server.auto_update` | `"install"` | `HALO_SERVER_AUTO_UPDATE` | `"check"`: every `server.update_check_minutes`, the server looks for a newer release and logs it. `"install"`: it also installs it at once (on a thread of its own, the server playing on meanwhile) and stops with exit code 5, to be started again: a release of the same network version once the server has been empty for 10 minutes; one of a new network version when the game ends (players are told "This server updates after this game"; in the lobby, after 30 seconds' notice), a game going on past `server.update_game_minutes` being ended with its scores. An install that fails is tried again at the next check. `"off"`: neither. Only a build CI numbered that runs from the Linux release's tree or the Windows build's folder updates itself; any other says so once. Refer to `docs/dedicated_server.md`, "Updates". |
| `server.vehicle_riding_override_gametype` | `false` | `HALO_SERVER_VEHICLE_RIDING_OVERRIDE_GAMETYPE` | `true`: turns the gametype's override off on a dedicated server, so multiplayer uses the base setting, `network.vehicle_riding`; a map's own choice still wins. Counts from the next map. Ignored by a listen host. |
| `server.team_switch` | `true` | `HALO_SERVER_TEAM_SWITCH` | `true`: a player in a team game changes teams by saying `!switch` (or `!team`) in the chat; the line goes to no one, and everyone is told of the switch. Not in the postgame, co-op or Infection, and with the gametype's auto team balance only to a team with fewer players than theirs (one player bigger than the old at most after). A living player dies as they switch, no one's kill and no suicide scored. Refer to `docs/dedicated_server.md`, "Changing teams". |
| `server.team_switch_cooldown_seconds` | `30` | `HALO_SERVER_TEAM_SWITCH_COOLDOWN_SECONDS` | The seconds a player waits after a `!switch` before another (`0` to `3600`; `0`: no wait). |
| `server.update_check_minutes` | `30` | `HALO_SERVER_UPDATE_CHECK_MINUTES` | The minutes between checks for a newer release (`5` to `1440`; the first two minutes after the start). |
| `server.update_game_minutes` | `30` | `HALO_SERVER_UPDATE_GAME_MINUTES` | After a new network version's install, the minutes a game may go on before it is ended for the update (`0`: until it ends; up to `240`). |
| `server.upnp` | `false` | `HALO_SERVER_UPNP` | `true`: ask the router (UPnP) to forward the tunnel's port (as `network.allow_upnp`, for a server at home). |
| `server.coop_difficulty` | `"normal"` | `HALO_SERVER_COOP_DIFFICULTY` | The difficulty of co-op entries of the rotation (`<level>:coop`): `"easy"`, `"normal"`, `"hard"` or `"impossible"`. |
| `server.list_on_brokers` | `false` | `HALO_SERVER_LIST_ON_BROKERS` | `true`: the server is also listed with the games players host (through the brokers), for server browsers without master servers. |
| `server.master_publish` | `true` | `HALO_SERVER_MASTER_PUBLISH` | `true`: a public server is published to the master servers, signed with the publisher key. |
| `server.relay` | `"game"` | `HALO_SERVER_RELAY` | Relay for players who cannot reach each other directly: `"game"`, the players of the server's own game (it tells them so); `"any"`, any two machines (a relay that players name in `relays.txt`); `"off"`. Refer to "Relays" in `docs/dedicated_server.md`. |
| `server.relay_pairs` | `64` | `HALO_SERVER_RELAY_PAIRS` | Relaying: the most pairs of machines at once (1 to 256), 8 for each address. `halo --relay` too. |
| `server.relay_upload` | `8192` | `HALO_SERVER_RELAY_UPLOAD` | Relaying: the most kilobytes a second sent on in all (16 to 1000000); 256 for each pair, 1024 for each address. `halo --relay` too. |
| `server.relays_file` | `"relays.txt"` | `HALO_SERVER_RELAYS_FILE` | The relays the server offers players who cannot reach it directly (a server at home), and tells its game's players of: `host[:port]` on each line. The release's names the project's relay, `net.goath1.com:2302` (also used when there is no file). |
| `server.front_ports` | `""` | `HALO_SERVER_FRONT_PORTS` | `halo --relay` as a front: the UDP ports, `first-last` (64 at most), it gives the servers that register with it (`network.front`), one each. Open them in the firewall. Empty: no front. Refer to "Fronts" in `docs/dedicated_server.md`. |
| `server.front_operators_file` | `"front_operators.txt"` | `HALO_SERVER_FRONT_OPERATORS_FILE` | `halo --relay` as a front: the publisher keys it gives ports to, `ed25519:<hex>` (as `halo --keygen` prints) on each line, next to `config.toml` unless a full path. Read again every minute; a key taken off ends its registration. |
| `server.masters_file` | `"masters.txt"` | `HALO_SERVER_MASTERS_FILE` | The master servers the server is published to, next to `config.toml` unless a full path: on each line an `https://` URL and the master's key (`ed25519:<hex>`). None named: the project's master and OpenCE's, built in. |
| `server.publisher_key_file` | `"publisher.key"` | `HALO_SERVER_PUBLISHER_KEY_FILE` | The operator's Ed25519 key for the master servers (`halo --server --keygen` makes it), next to `config.toml` unless a full path. In a container, `HALO_SERVER_PUBLISHER_KEY` can hold the key itself. |
| `server.instance` | `""` | `HALO_SERVER_INSTANCE` | A short name that tells this server from the operator's other servers on the master servers (letters, digits, `-` and `_`). Empty: made from `server.name`. |
| `server.region` | `""` | `HALO_SERVER_REGION` | A region the server browser shows (`eu`, `na-east`...): 16 characters. Empty: none. |
| `server.chat_filter` | `"off"` | `HALO_SERVER_CHAT_FILTER` | The words the server keeps out of its chat and its players' names (streamer mode's list): `"off"`; `"censor"`, a line's words shown as stars; `"block"`, a line with them refused (its sender told why) and a player whose name has them refused at the door. Links are `network.text_chat`'s. |
| `server.chat_filter_slurs`, `server.chat_filter_swearing`, `server.chat_filter_insults` | `"mild"`, `"off"`, `"off"` | `HALO_SERVER_CHAT_FILTER_SLURS`, `_SWEARING`, `_INSULTS` | With `server.chat_filter`, each group's words kept out: `"off"`, `"severe"` (the worst), `"strong"` or `"mild"` (all). |
| `server.vpn_policy` | `"link"` | `HALO_SERVER_VPN_POLICY` | Machines joining from the address of a VPN, a Tor exit or a datacenter (the master servers' netlist): `"link"`, refused unless the player shows a Discord account linked at a master server this server publishes to; `"block"`, refused; `"off"`, let in. Refer to `docs/dedicated_server.md`, "VPNs and linked Discord accounts". |
| `server.vpn_fail` | `"open"` | `HALO_SERVER_VPN_FAIL` | Until a netlist is held: `"open"` lets every machine in, `"closed"` refuses those from the internet as `server.vpn_policy` `"block"` would. |
| `server.vpn_list` | `""` | `HALO_SERVER_VPN_LIST` | A netlist file checked besides the master servers' (next to `config.toml` unless a full path): for a server that publishes nowhere, or a test. Read at the start and by `sv_reload`. |
| `server.vpn_check_lan` | `false` | `HALO_SERVER_VPN_CHECK_LAN` | Check the LAN's machines' addresses against the netlist too (tests). |
| `server.link_min_age_days` | `365` | `HALO_SERVER_LINK_MIN_AGE_DAYS` | A machine joining over a VPN with a linked Discord account is refused when the account is younger than this many days (0: any age). |
| `server.link_one_seat` | `true` | `HALO_SERVER_LINK_ONE_SEAT` | Refuse a second machine of a linked Discord account already in the game. |
| `server.max_machines_per_address` | `0` | `HALO_SERVER_MAX_MACHINES_PER_ADDRESS` | The machines of one address (an internet play peer's real one) that may play at once; one more is refused ("too many players from your address"). `0`: no limit. |
| `server.afk_kick_minutes` | `5` | `HALO_SERVER_AFK_KICK_MINUTES` | The minutes a player may be away from the controls in a game (no button, stick, trigger or turn of the view) before being kicked, told a minute before (`0`: never; up to `60`). The lobby, the postgame, cinematics and time dead do not count. |
| `server.afk_kick_when_full` | `false` | `HALO_SERVER_AFK_KICK_WHEN_FULL` | `true`: players away are kicked only while the game is full, after `server.afk_kick_full_minutes`. |
| `server.afk_kick_full_minutes` | `3` | `HALO_SERVER_AFK_KICK_FULL_MINUTES` | With `server.afk_kick_when_full`, the minutes away before a kick (`2` to `60`). |
| `server.coop_bsp_switch` | `"majority"` | `HALO_SERVER_COOP_BSP_SWITCH` | A co-op loading zone: `"majority"`, it switches the level's part once more than half of the living players who are not away stand in zones to it (the others are told how many more must cross); `"anyone"`, the first player in one. A mission script's switch is not held. |
| `server.coop_bsp_switch_cooldown_seconds` | `15` | `HALO_SERVER_COOP_BSP_SWITCH_COOLDOWN_SECONDS` | The seconds after a loading zone switched the level's part before another may (`0` to `300`). Each switch is told, logged and a `coop_bsp_switch` event. |
| `server.map_vote` | `false` | `HALO_SERVER_MAP_VOTE` | `true`: as the lobby opens after a game, the players vote for the next game among `server.map_vote_choices` entries of the rotation at random, on a screen of their lobby; the rotation goes on after the winner. |
| `server.map_vote_choices` | `4` | `HALO_SERVER_MAP_VOTE_CHOICES` | The entries a map vote offers (`2` to `8`). |
| `server.map_vote_seconds` | `20` | `HALO_SERVER_MAP_VOTE_SECONDS` | How long a map vote runs (`5` to `120`); it ends sooner once every player has voted. |
| `server.master_publish_address` | `false` | `HALO_SERVER_MASTER_PUBLISH_ADDRESS` | `true`: the master servers can give this server's address to players. `false`: only their probe uses it. |
| `discord.application_id` | OpenH1's application (`1561963518344036434`; refer to "OpenH1's Discord application") | `HALO_DISCORD_APPLICATION` | The Discord application for your status, invites and asks to join. Its name is what Discord shows you playing. Empty: no Discord. |
| `discord.rich_presence` | `true` | `HALO_DISCORD_RICH_PRESENCE` | `true`: Discord shows what you do: in the menus, in a party, the game you host or play. Refer to "Discord". `false`: Discord shows nothing, and no one joins you through Discord. |
| `discord.allow_join_requests` | `true` | `HALO_DISCORD_ALLOW_JOIN_REQUESTS` | `true`: Discord friends can ask to join your party or game (the game asks you), and you can invite them with Discord's Invite to Join. `false`: Discord shows no Join buttons, and declines asks; send your invite instead. |
| `update.auto` | `true` | `HALO_UPDATE_AUTO` | `true`: at start-up, the game looks for a new version. Refer to "Updates". `false`: the game does not look. |
| `streamer.enabled` | `false` | `HALO_STREAMER_MODE` | `true`: streamer mode hides offensive words, as stars, in the names and text of other players, maps and mods, at the levels below. Refer to "Streamer mode". STREAMER MODE in Settings > Network Setup > Streamer Mode. |
| `streamer.slurs` | `"mild"` | `HALO_STREAMER_SLURS` | With `streamer.enabled`, the slurs (race, ethnicity, sexuality, gender, disability) hidden: `"off"`, `"severe"`, `"strong"` (strong and severe) or `"mild"` (all). CENSOR SLURS in Settings > Network Setup > Streamer Mode. |
| `streamer.swearing` | `"strong"` | `HALO_STREAMER_SWEARING` | With `streamer.enabled`, the swearing and sexual words hidden: `"off"`, `"severe"`, `"strong"` or `"mild"`. CENSOR SWEARING in Settings > Network Setup > Streamer Mode. |
| `streamer.insults` | `"off"` | `HALO_STREAMER_INSULTS` | With `streamer.enabled`, the insults that are not slurs hidden: `"off"`, `"severe"`, `"strong"` or `"mild"`. CENSOR INSULTS in Settings > Network Setup > Streamer Mode. |
| `ui.search_typo_tolerance` | `false` | `HALO_SEARCH_TYPO_TOLERANCE` | `true`: Settings' search also finds a row by a word typed with a slip (`sensitivty`, `vsnyc`: a letter wrong, missing, added or two swapped; one in a word of 4 to 7 letters, two in a longer one), listed after the rows found without one. `false`: only the words as typed. |
| `crash_reports.upload` | `"ask"` | `HALO_CRASH_REPORTS` | Windows only. `"yes"`: the game sends a report of each crash to the developers. `"no"`: the game sends no reports. `"ask"`: the game asks at the next crash and writes the answer here. Refer to "Crash reports" in [port/windows/README.md](../windows/README.md#crash-reports). |
| `debug.first_start_input` | `""` | `HALO_FIRST_START_INPUT` | The buttons an automated test presses on the first start's screen (no game data), one each half second: `up`, `down`, `a` and `b`, separated by commas. Empty: the player's. |
| `debug.crash_answer` | `""` | `HALO_CRASH_ANSWER` | The answer to the crash question (the last run closed unexpectedly; refer to "Reports"), for automatic tests: `yes` saves its report and opens (in a run nobody watches, logs) its issue, `no` lets it go, `ask` asks even in a run nobody watches (for `debug.test_input`'s buttons to answer). Empty: the game asks; a run nobody watches only logs what the report would say. |
| `debug.update_answer` | `""` | `HALO_UPDATE_ANSWER` | The answer to the update question, for automatic tests: `yes`, `no` or `never`. Empty: the game asks. |
| `debug.update_from` | `""` | `HALO_UPDATE_FROM` | A release's zip file to update to, for tests of updates: the game offers it as a new version without asking GitHub, also when the build has no build number, but not in the version that the update starts. Empty: the game asks GitHub. |
| `debug.update_url` | `""` | `HALO_UPDATE_URL` | A test's release server (`http://127.0.0.1:<port>`), asked in GitHub's place for the latest release and its files, at the paths GitHub has them under, by a dedicated server's `server.auto_update`, also when the build has no build number (`tools/test_dedicated_server.py`). Empty: GitHub. |
| `debug.update_key` | `""` | `HALO_UPDATE_KEY` | A test's release key (its Ed25519 public key, 64 hex digits), trusted beside OpenH1's to sign the `SHA256SUMS` of `debug.update_url`'s releases, and only while `debug.update_url` is set: never for GitHub's (`tools/test_dedicated_server.py`). Empty: OpenH1's key alone. |
| `debug.update_time_scale` | `1.0` | `HALO_UPDATE_TIME_SCALE` | How much faster than real time a dedicated server's `server.auto_update` counts its minutes (between checks, empty, of a game), for tests. |
| `debug.riding_damage_speed`, `debug.riding_teleport_step`, `debug.riding_moved_alone`, `debug.riding_transition_leash`, `debug.riding_look_carry`, `debug.riding_air_grip` | `0`, `4`, `0.25`, `0.25`, `true`, `0.045` | `HALO_RIDING_DAMAGE_SPEED`, `HALO_RIDING_TELEPORT_STEP`, `HALO_RIDING_MOVED_ALONE`, `HALO_RIDING_TRANSITION_LEASH`, `HALO_RIDING_LOOK_CARRY`, `HALO_RIDING_AIR_GRIP` | Calibration of `network.vehicle_riding`: the closing speed in world units a tick above which a vehicle still hurts a player who just left it (`0`: twice the player's run and jump speed); the move in one vehicle update taken for a teleport, whose riders are put in the air from the vehicle with their motion kept; how far a rider may have been moved by something else before it is put in the air the same way; the host-only position allowance in world units during takeoff and landing disagreement, never a velocity allowance or an extension of accumulated movement (non-finite or negative: `0`); whether the vehicle turns the rider's view; how much, each tick, the motion of a player in the air over the vehicle they left may change to follow its turns and its speed back up to the speed they jumped with (inside a vehicle that encloses them, any speeding up), in world units a tick (`0`: none); a slowing vehicle is followed at once, so it never carries them ahead of it, and on an open deck one that speeds up leaves them behind. The riding tunables stay settings because they may still be tuned. A negative or non-finite damage speed, teleport step or moved-alone distance falls back to `0`, `4` or `0.25`, respectively. Taken when a map or a saved game loads; in a network game a client uses the host's values, all but the transition leash, once the host has sent them. |
| `debug.riding_enclosure_grace_ticks` | `4` | `HALO_RIDING_ENCLOSURE_GRACE_TICKS` | Calibration of `network.vehicle_riding`: how many player ticks in a row a player standing inside an enclosed vehicle (a ceiling within a jump and the vehicle's own floor under them) may miss that test while sliding about before the vehicle counts as open again, `0` to `30`; a fraction is cut off, a value that is not a number is `4`. Taken when a map or a saved game loads; in a network game a client uses the host's value. |
| `debug.load_trace` | `false` | `HALO_LOAD_TRACE` | Log map loading checkpoints, and start-up's from the host's `main` (`host.main`, `host.guest_main`), with absolute monotonic wall, thread and process CPU seconds. Subtract timestamps to measure phases; process CPU includes worker threads. Each frame of the game's main loop longer than 25 ms is logged too (`frame.long`, its milliseconds; `frame.longest` for a frame longer than any before), to find and measure hitches on every platform. Set `HALO_LOAD_TRACE_DETAIL=1` to add sampled preparation CPU timings and detailed renderer traces; measure final loading times without these extra diagnostics. |
| `debug.fixed_step` | `false` | `HALO_FIXED_STEP` | `true`: a game of this computer alone runs one step a frame (a tick at `game.sim_rate` 30, a sub-step at 60 and 120), whatever time has passed, so that it plays the same every time (tests); the sound is timed by the frames too, mixed with no device. |
| `debug.fatal_asserts` | `false` | `HALO_FATAL_ASSERTS` | `true` (tests): a failed assertion ends the run, with its reason, its place and the call stack's return addresses (`addr2line -f -e build/<build>/halo_guest.elf`) on stderr and in `debug.txt`, exit status 70. Without it a release build carries on past a failed assertion, as the retail game did (noted in `debug.txt`), and a debug build halts. A warning is only counted. Either way, a run in which any failed sums them up on stderr when it exits (`asserts: ...`: each place, assert or warn, how many times), and the determinism log has their totals (`asserts <failed> <warnings>`). StageKit's runs, the scorecard's and the 30 Hz gate's set it (`tools/stagekit/tests/runner.py`). |
| `debug.crash_after` | `0.0` | `HALO_CRASH_AFTER` | The game crashes this number of seconds after its window opens (with `debug.null_renderer`, or no display, after its first frame), by a write to address 0, to test the crash reports and the next start's question ("Reports"). `0`: never. |
| `debug.exit_after` | `0.0` | `HALO_EXIT_AFTER` | The game stops after this number of seconds (from when its window opens; with `debug.null_renderer`, or no display, from its first frame; a dedicated server stops as `quit` stops it). `0`: never. |
| `debug.screenshot_directory`, `debug.screenshot_every` | `""`, `0` | `HALO_SCREENSHOT_DIR`, `HALO_SCREENSHOT_EVERY` | The game writes each Nth frame to this folder as a BMP file. |
| `debug.screenshot_stream` | `""` | `HALO_SCREENSHOT_STREAM` | With `debug.screenshot_every`, a file each frame's pixels are appended to instead of the folder's BMP files: BGRA, the top row first, no header (a named pipe an encoder reads, `ffmpeg -f rawvideo -pix_fmt bgra -s <width>x<height>`), so that a long run's frames never reach the disk. |
| `debug.screenshot_from`, `debug.screenshot_until` | `0`, `0` | `HALO_SCREENSHOT_FROM`, `HALO_SCREENSHOT_UNTIL` | With `debug.screenshot_every`, only the frames between these seconds of the scenario's simulation (the clock of `debug.trace` and `debug.test_input`'s scripts; `0`: no bound) are written: a part of a long run, run again the same way. |
| `debug.screenshot_at` | `""` | `HALO_SCREENSHOT_AT` | Seconds of the scenario's simulation (the clock of `debug.screenshot_from`), separated by commas: the first frame at or after each is saved to `debug.screenshot_directory` as `at<n>.bmp` (`n` from 0, in the list's order), with or without `debug.screenshot_every`; a last `quit` (`"12,14.5,quit"`) ends the game the frame after the last is saved. With `debug.frame_time` the same moments of a run played again the same way, for pictures compared pixel by pixel (`tools/lighting_referee.py`). |
| `debug.screenshot_halves` | `false` | `HALO_SCREENSHOT_HALVES` | A measuring tool for `display.hdr`: each frame saved to `debug.screenshot_directory` (not `debug.screenshot_stream`'s) is also written as its half floats, `<name>.rgba16f` beside its BMP (the bytes `H1HALF16`, the width and the height, 32 bits each, little endian, then each pixel's RGBA, the top row first), and the 3D view is left as drawn, not tone mapped for the display, so that the light past paper white (1.0) is kept; the BMP clamps it. Only while the frame is drawn in half floats (`display.hdr` `"on"`, Vulkan or Metal). The pictures differ from a player's where the tone map would roll the highlights off. |
| `debug.world_proxies_view` | `false` | `HALO_WORLD_PROXIES_VIEW` | With `display.ambient_occlusion = "world"`, the objects' occluding shapes (spheres, capsules, boxes: `docs/world-ao.md`) drawn as wireframes over them, to check their fit. |
| `debug.world_ao_inline` | `false` | `HALO_WORLD_AO_INLINE` | With `display.ambient_occlusion = "world"`, each surface finds its own occlusion as it draws, in place of the pre-pass and the pass that find it once a pixel (`docs/world-ao.md`, "Found once a pixel"), to compare the two. |
| `debug.world_ao_full_resolution` | `false` | `HALO_WORLD_AO_FULL_RESOLUTION` | With `display.ambient_occlusion = "world"`, its occlusion found once at every pixel, not at a quarter of them (one for each 2x2 block, at its nearest pixel, then upsampled by distance and normal), to compare the two. |
| `debug.motion_vectors` | `false` | `HALO_MOTION_VECTORS` | With `display.temporal_aa` on, each pixel's motion since the frame before (`docs/temporal-aa.md`) drawn over the 3D view as colour, before the HUD: grey where still, more red the more it moved right, green downward (cyan and magenta the other ways), full at 8 pixels a frame. |
| `debug.world_ao_view` | `false` | `HALO_WORLD_AO_VIEW` | With `display.ambient_occlusion = "world"`, the surfaces it shades (models, the level's lightmap pass) drawn as its occlusion alone, in grey. |
| `debug.world_ao_test` | `""` | `HALO_WORLD_AO_TEST` | With `display.ambient_occlusion = "world"`, a made-up field and shapes in place of the level's and the objects', for checking the shading alone: `"plane nx ny nz d; sphere x y z r; capsule ax ay az bx by bz r; box x y z ex ey ez"` (the plane's field about the camera, the box along the world's axes). |
| `debug.benchmark` | `""` | `HALO_BENCHMARK` | Runs the built-in benchmark once the main menu is up, as `halo --benchmark` does (`port/linux/game/benchmark.c`): `"uncapped"` or `"settings"` its pacing, `"on"` `display.benchmark_pacing`'s; empty for none. |
| `debug.stress_test` | `""` | `HALO_STRESS_TEST` | Runs the stress test once the main menu is up, as `halo --stress-test` and STRESS TEST (Settings > Video > Frame Rate & Sync > Performance Tools) do (`port/linux/game/benchmark.c`): the second half of Halo (`levels\a30\a30`, BSP 1) hosted for network co-op alone, its startup script put to sleep and that part's own scripts woken on a fixed timeline (the river's waves, the middle's dropships and Banshees, the rubble site's dropship waves), `debug.stress_test_multiplier` times the enemies (co-op's static multiplier), the campaign bot (`docs/campaign_bot.md`) deathless at the river site; 90 seconds measured as the benchmark measures, written to `benchmarks/<date>_<time>-a30-stress.txt` and shown on its results screen, the enemies alive logged every 5 seconds (`stress test:` lines). `"uncapped"` or `"settings"` its pacing, `"1"` or `"on"` `display.benchmark_pacing`'s; empty or `"0"` for none. |
| `debug.stress_test_multiplier` | `4` | `HALO_STRESS_TEST_MULTIPLIER` | The stress test's enemies: `network.coop_enemies_multiplier` for its run, 2 to 8. |
| `debug.stress_test_partner` | `false` | `HALO_STRESS_TEST_PARTNER` | The stress test with a co-op partner from another machine (`debug.network_test` `"join"`: `tools/rig/README.md`'s stress test recipe), so the host pays for keeping a teammate updated over the network and draws their Spartan link feed. The game starts 20 seconds into the lobby, the timeline once both players have units, and the partner is brought beside the host 2 seconds in (Host Controls' BRING TO ME). The run fails if the partner never joins or leaves before the end. The `stress test:` lines count the feeds drawn. |
| `debug.frame_log`, `debug.frame_log_seconds` | `""`, `0.0` | `HALO_FRAME_LOG`, `HALO_FRAME_LOG_SECONDS` | A file to write a line to for each frame presented once the scenario's simulation has started: its time, the GPU's, the render thread's, the game's waits for the renderer and the display, the game thread's CPU, the pacing's part of the waits, and (format 4, a last column more than format 3's) the frames `display.frame_generation` generated and presented since the frame before (`tools/bench.py`, the fixed benchmark). `debug.frame_log_seconds`: quit once the scenario has run this many seconds of simulation; `0`: never. |
| `debug.hidden_window`, `debug.null_renderer` | `false` | `HALO_HIDDEN_WINDOW`, `HALO_NULL_RENDERER` | `true`: no visible window, or no graphics. With no graphics (or no display) the game draws no game frames (its menus still are), and runs one a step of its clock (`game.sim_rate`), not as many as it can (`port/linux/game/unseen_frames.c`); runs of fixed frame times (`debug.frame_time`, `debug.fixed_step`) still run as fast as they can. |
| `debug.drop_key_releases` | `false` | `HALO_DROP_KEY_RELEASES` | `true`: every key's release event is dropped before the game sees it, and SDL's state is taken to hold the key, as a release that never reached SDL leaves it; the keys held still follow the system's own state where there is one, and the input trace gets its cause ring (a test of both). |
| `debug.input_trace` | `false` | `HALO_INPUT_TRACE` | `true`: the input trace (`port/linux/src/input_trace.c`: the keyboard's, mouse's and gamepads' events, the window's focus and visibility, each reading the game took of them and what the player did with it, over the last 30 s) is written to the log each time the window loses the focus. A problem report (F8) always has it, as `input.txt`. The keys and buttons held are the system's own state as the game takes its input, one state chosen as the game starts (Windows's `GetAsyncKeyState`; the X server's under X11 and Xwayland; macOS's HID system's with Input Monitoring granted, else the session's; SDL's under native Wayland, on Android and iOS), so a release that never reached SDL holds nothing. Where that state and SDL's disagree about a key or button for 100 ms, the key is logged and SDL's last 64 key, button, focus and text input events (each with its time, modifiers and repeat) are written into the trace once, whatever this is. |
| `debug.join_legacy` | `false` | `HALO_DEBUG_JOIN_LEGACY` | `true`: join every game as an OpenCE build joins it, an OpenH1 game that OpenCE players can join (`network.allow_opence`) too: at 30 ticks a second, with the Legacy game's join token. The tests' stand-in for an OpenCE machine (`tools/stagekit/tests/test_mixed.py`). |
| `debug.render_marks` | `false` | `HALO_RENDER_MARKS` | `true`: the renderer's command stream says what each draw belongs to (each window's camera, and each run of draws' owner: an object and its tags, the structure's shader, an effect, the HUD, a menu widget and its generator source, text; `port/linux/game/render_marks.c`), for the inspector's replay of a recording (`HALO_RENDER_RECORD`, `halo_replay --serve`: `port/macos/README.md`). The backends draw nothing for them; off, nothing is sent. |
| `debug.no_clipboard` | `false` | `HALO_NO_CLIPBOARD` | `true`: the game leaves the clipboard alone, for tests and tools: it puts no invite link on it and joins none found there. A run with `debug.null_renderer`, `debug.test_input`, `debug.fixed_step`, `debug.network_test` or `debug.exit_after` leaves it alone too. |
| `debug.render_manifest` | `""` | `HALO_RENDER_MANIFEST` | A file the draws' shaders and pipelines are recorded into, each new one added (the renderer's manifest: `port/assets/render/README.md`), and a map's enumeration (as `display.prepare_shaders`): each later draw the map's enumeration does not have is marked missed, with the functions it was drawn in (`tools/render_manifest.py check`). Empty: none. |
| `debug.gpu_stats`, `debug.gpu_trace_frame`, `debug.gpu_trace_constants`, `debug.gpu_dump_shaders`, `debug.texture_dump_directory`, `debug.gpu_validation` | off | `HALO_GPU_STATS`, `HALO_GPU_TRACE`, `HALO_GPU_TRACE_CONSTANTS`, `HALO_GPU_DUMP_SHADERS`, `HALO_TEXTURE_DUMP`, `HALO_GPU_VALIDATION` | Tools to find problems in the graphics: counts for each frame (with Vulkan, also its submissions, passes, clears and pipelines every 600 frames, as `HALO_VULKAN_STATS`), every draw of one frame, the shaders' code (Vulkan's SPIR-V, as `.spv` files, as `HALO_VULKAN_SHADERS`), the textures as they are read (TGA files, `tex<number>_fmt<format>_<width>x<height>.tga`), and the graphics API's errors in the log (Vulkan's validation layers, which must be installed, as `HALO_VULKAN_VALIDATION`). |
| `debug.retained_draws` | `true` | `HALO_RETAINED_DRAWS` | Each draw's preparation (its textures' description, its pixel key and pipeline) is kept and used again by a later draw made from the same render and texture states (a hash kept by their setters), program, textures, targets and settings: a model's parts drawn for each player, a run of decals; only its uniforms and dynamic state are made again, and the backend is not told again what the draw before already told it. The pictures are the same. Logs what it found every 600 frames (`port/linux/src/d3d8_device.c`'s `retained_draw_find`). `HALO_RETAINED_DRAWS=0` prepares every draw as before. |
| `debug.retained_draws_verify` | `false` | `HALO_RETAINED_DRAWS_VERIFY` | Each draw `debug.retained_draws` would find kept is prepared anyway, and the log says where the kept preparation differs (and when a state was written past its setters). For checking `debug.retained_draws`. |
| `debug.gl_debug` | `false` | `HALO_GL_DEBUG` | Deprecated: `debug.gpu_validation`'s old name, which still turns it on (with Vulkan, the validation layers). |
| `debug.vulkan_present_mode` | `""` | `HALO_VULKAN_PRESENT_MODE` | The Vulkan swapchain's present mode, to measure each one (with PresentMon on Windows): `immediate`, `mailbox`, `fifo` or `fifo_relaxed`. Empty, the game's own choice: FIFO with `display.vsync`, else mailbox, else immediate. A mode the surface does not have falls back to the game's choice, and the log says so; the log names, as the window opens, its mode (windowed, borderless or exclusive fullscreen), the surface's present modes and the one chosen. |
| `debug.vulkan_push_textures` | `false` | `HALO_VULKAN_PUSH_TEXTURES` | With Vulkan, each draw's textures are pushed into the command buffer (`VK_KHR_push_descriptor`, where the device has it) rather than kept as descriptor sets (`texture_set`). The pictures are the same; it is for measuring the CPU's time per frame against the kept sets. Off, the kept sets as before. |
| `debug.vulkan_bar_uploads` | `true` | `HALO_VULKAN_BAR_UPLOADS` | With Vulkan, the stream's upload ring and the mirror's segments, which the CPU writes and the GPU reads every frame, go in the GPU's own memory that the CPU can write (a device-local, host-visible heap over 2 GB: resizable BAR) rather than the host's memory. On by default; not on an integrated GPU (its memory is the host's: no faster on a Radeon 8060S, and a Steam Deck's carve-out is small), nor where there is no such heap (no resizable BAR); if it can't be allocated, the host's memory as before. The log says which memory was used. `false`, the host's memory always. |
| `debug.skip_cinematics` | `false` | `HALO_SKIP_CINEMATICS` | Skip each cinematic of a local game: as the skip button does where the level lets it be skipped, else run at sixteen times its speed (`main_skip`), so that a test reaches play in seconds (b30's opening, which cannot be skipped, in about 100 frames rather than 2,400). |
| `debug.menu_pictures` | `false` | `HALO_DEBUG_MENU_PICTURES` | Prepare the menus' pictures (`display.menu_pictures`) even in a run that nobody watches (`debug.hidden_window`, `exit_after`, `fixed_step`, `test_input`, `network_test`, `menu_open`, `telnet_console`, `screenshot_every`, `load_trace`), for tests ("Menu pictures"). |
| `debug.controller_layout_guid` | `""` | `HALO_CONTROLLER_LAYOUT_GUID` | Controller Layout (Settings > Controls > Controller > Button Remapping > Controller Layouts) describes the controller of this SDL GUID (32 hex digits) while the player has none connected, for tests and pictures. Empty for none. |
| `debug.menu_open` | `""` | `HALO_MENU_OPEN` | Start on this screen of the menus (`main_menu/settings_select/...`, as `port/assets/menus` names it), a player profile being edited, to look at it. |
| `debug.menu_layout` | `""` | `HALO_MENU_LAYOUT` | Write the open menu screen's geometry to this file (a path in the data root) as JSON every 30th frame of the menus (each widget's box, each text's box, clip and drawn extent, the button glyphs drawn, the pointer's targets: `port/linux/game/menu_layout.c`), for `tools/menu_gallery.py`'s layout checks; empty for none. |
| `debug.menu_tour` | `""` | `HALO_MENU_TOUR` | Walk the menu screens this file (in the data root) lists, one a line, once the menus are up: each opened alone, shown for `debug.menu_tour_frames` frames, its layout written to `tour/<n>.json` in the data root and its picture to `debug.screenshot_directory`'s `tour-<n>.bmp`; then quit (`port/linux/game/menu_tour.c`, `tools/menu_gallery.py`). Empty for none. |
| `debug.menu_tour_frames` | `12` | `HALO_MENU_TOUR_FRAMES` | The frames `debug.menu_tour` shows each screen for before it is taken. |
| `debug.menu_studio` | `""` | `HALO_MENU_STUDIO` | The menu studio, for working on the menus: start on this screen (as `debug.menu_open` names it), reload it within a second of its files changing (`debug.menu_files`' folder, or the menus folder), keeping the screen and focus, and take F3 (input: keyboard, controller, touch), F4 (the window's shape: 16:9, 16:10, a phone's 20:9, 4:3, 21:9), F5 (every label longer), F6 (each widget's box and the layout checks' problems) and F7 (reload) (`port/linux/game/menu_studio.c`). Empty for none. |
| `debug.menu_files` | `""` | `HALO_MENU_FILES` | A folder of menu files read in place of the menus folder beside `config.toml` (a source tree's `port/assets/menus`, for the menu studio); empty for that folder. |
| `debug.menu_screens` | `""` | `HALO_MENU_SCREENS` | A folder of the menus' hand-written screens (a source tree's `port/assets/menus/screens`) watched while the game runs: a screen file changed there is read again and its screen, if open, made again; a file with a problem is logged and the screen kept as it was (`docs/menu_screens.md`). Empty: `debug.menu_files`' `screens` folder, if that is set, else none. |
| `debug.menu_notes` | `""` | `HALO_MENU_NOTES` | The menu studio's notes file (F9: a note on a widget or a screen), a JSON line a note, its pictures in a `menu_notes` folder beside it. Empty: `<tree>/build/menu_notes.jsonl` where `debug.menu_files` is a tree's `port/assets/menus`, else `menu_notes.jsonl` beside `config.toml` (`tools/menu_notes.py` lists them). |
| `debug.matchmaking`, `debug.matchmaking_host` | `""` | `HALO_MATCHMAKING`, `HALO_MATCHMAKING_HOST` | Search a matchmaking playlist (its name, `"Team Slayer"`, or its number, 1 up) once the main menu is up, and how well this machine tells its party it can host (`"strict"` or `"open"`; empty: as its network is), for a test; with either, a player without a profile plays. |
| `debug.party` | `""` | `HALO_PARTY` | Join this party link at the start, or lead its party (`lead:` before the link): several copies of the game in one party, for a test. |
| `debug.friends_folder` | `""` | `HALO_FRIENDS_FOLDER` | Keep `friends.txt` in this folder, not the player profile's: a test's copies, which have no profile. |
| `debug.friends` | `""` | `HALO_FRIENDS` | The Friends screen's actions a test takes at a second after the start: `"<second> <action> [<code>]\|..."`, the actions `add`, `accept` and `ignore` (every request), `remove`, `block`, `unblock`, `invite`, `join`, `accept_invite`, `share`, `hide`, `list` (logged) and `show` (a row chosen); a code is its text, or `@` and another copy's `friends.txt`. |
| `debug.discord_socket` | `""` | `HALO_DISCORD_SOCKET` | The Discord client's socket (on Windows, its pipe) to connect to, and no other: a stand-in for Discord in a test, so that a test never reaches the Discord app of the person at the computer. Empty: Discord's own. |
| `debug.gpu_skip_vertex_shaders`, `debug.gpu_debug_expression`, `debug.gpu_debug_flat`, `debug.gpu_debug_texture0` | off | `HALO_GPU_SKIP_VS`, `HALO_GPU_DEBUG_EXPR`, `HALO_GPU_DEBUG_FLAT`, `HALO_GPU_DEBUG_T0` | Tools to find problems in the graphics: skip the draws of a vertex shader, or replace the output of all pixel shaders with an expression (for example `t0.rgb`). `debug.gpu_debug_expression` is Metal's alone (`HALO_GPU_DEBUG_EXPR`, as MSL): it does nothing with Vulkan, whose shaders are SPIR-V written directly, with no source to put it in. |
| `debug.dynamic_lights_look`, `debug.dynamic_lights_log` | `""`, `false` | `HALO_DYNAMIC_LIGHTS_LOOK`, `HALO_DYNAMIC_LIGHTS_LOG` | Tools for the enhanced dynamic lights: up to eight numbers in place of their look's (the lights' brightness, `1.7`; their core's inverse square in radii, `12`; the spill past white, `0.18`; the wrap on models, `0.25`; the glow's size in the light's radius, `0.22`, its brightness, `1.2`, its softness against what it meets in world units, `0.12`, and its least size, `0.035`), and a log of where the first projectile's light is drawn each frame beside where the game placed it at the tick, and once a second how many lights there are. |
| `debug.doors_pass_light` | `false` | `HALO_DOORS_PASS_LIGHT` | The closed doors' portals left open to the dynamic lights, as the game had them (a light behind a closed door lights the near side), for comparing. |
| `debug.training` | `""` | `HALO_TRAINING` | `"<chapter>[:<step>]"`: from the main menu, the VR Tutorial starts at that chapter (0 to 7, but 5 and 6) and step of it (0 its first), for tests and captures (`game/basic_training.c`; "Basic training" under "VR"). It runs in any build, but only the VR build offers it in its menus. |
| `debug.network_test`, `debug.network_test_start`, `debug.network_test_kill`, `debug.network_test_score`, `debug.network_test_shoot`, `debug.network_test_vehicle`, `debug.network_test_hitch`, `debug.network_test_pickup`, `debug.network_test_pickup_weapon`, `debug.network_test_camouflage`, `debug.network_test_place`, `debug.network_test_elevator`, `debug.network_test_elevator_index`, `debug.network_test_chat`, `debug.network_test_ping`, `debug.network_test_teammate_ping`, `debug.network_test_name`, `debug.network_test_players`, `debug.network_test_most_players`, `debug.network_test_public`, `debug.test_input` | off | `HALO_NETWORK_TEST`, `HALO_NETWORK_TEST_START`, `HALO_NETWORK_TEST_KILL`, `HALO_NETWORK_TEST_SCORE`, `HALO_NETWORK_TEST_SHOOT`, `HALO_NETWORK_TEST_VEHICLE`, `HALO_NETWORK_TEST_HITCH`, `HALO_NETWORK_TEST_PICKUP`, `HALO_NETWORK_TEST_PICKUP_WEAPON`, `HALO_NETWORK_TEST_CAMOUFLAGE`, `HALO_NETWORK_TEST_PLACE`, `HALO_NETWORK_TEST_ELEVATOR`, `HALO_NETWORK_TEST_ELEVATOR_INDEX`, `HALO_NETWORK_TEST_CHAT`, `HALO_NETWORK_TEST_PING`, `HALO_NETWORK_TEST_TEAMMATE_PING`, `HALO_NETWORK_TEST_NAME`, `HALO_NETWORK_TEST_PLAYERS`, `HALO_NETWORK_TEST_MOST_PLAYERS`, `HALO_NETWORK_TEST_PUBLIC`, `HALO_TEST_INPUT` | Automatic tests of system link, or (`log`) a log of the game one machine plays (`game/network_test.c`); a `local:` game has `debug.network_test_players` players (split screen), as does a `campaign:<level>` one (the campaign's level on this machine, at Normal, as SPLIT-SCREEN CO-OP and New Game start it: `game_is_cooperative`, where a `local:<level>:coop` game is network co-op with split screen's players, which runs the single-player scripts), and a hosted one takes `debug.network_test_most_players` at most (`0`: the game's own); a test game starts `debug.network_test_start` seconds (`15.0`) after the host opens it; `debug.network_test_elevator` stands every player on a campaign level's elevator (the one of `debug.network_test_elevator_index` in the list it logs) and rides it up and down, logging each frame where it and they are drawn (`tools/elevator_jitter.py`); `debug.network_test_camouflage` gives every player active camouflage that many seconds in, for 20 seconds; `debug.network_test_place = "<x> <y> <z> <yaw> <pitch>[@<seconds>]"` puts the first local player there, facing that way (degrees), that many seconds in (1 if not given), once, for pictures of one place (`"object:<name>[:<distance>[:<degrees>]]@<seconds>"`: that far from the nearest object whose tag's name has it, one with a rider first, from a side with a clear line, the player's side turned that many degrees about it first, aiming at it for 10 seconds; after a `;`, `"<x> <y> <z> <yaw> <pitch>"` puts a split screen's second player too: a light of its own beside the first one's view); `debug.network_test_teammate_ping` has the first player's first ally of another machine, or a bot, ping what they aim at that many seconds in, once (the Spartan link's pop-up). Refer to `NETCODE.md`. `debug.test_input = "menu:a down down a"` presses menu buttons one a second (`a`, `b`, `x`, `y`, `up`, `down`, `left`, `right`, `start`, `back` or `wait`, `screenshot`, the Screenshot key's capture, `report`, Save Report's (`controls.report`), `click:<x>:<y>`, a click of the pointer there, `x` and `y` 0 to 1 of the window, `point:<x>:<y>`, the pointer moved there without a click (a hover), `mouse:<button>`, a click of that mouse button (SDL's numbering: `4` is the side Back button), `wheel:<notches>[*<events>]`, the wheel turned that far (away from you positive), in that many events (`1` by default; fractions, as a trackpad's), `type:<letters and digits>`, typed on the keyboard, or `enter`, the Return key; `back+x` holds Back through its second and presses X half way through it, `hold:<button>` holds it the whole second), for testing the menus; `"menu:ready ..."` counts its seconds from when the screen opened is up (on the frames' clock with `debug.frame_time`), logs where the focus is after each, and quits after the last (`tools/menu_parity.py --behaviour`); `"script:0.5 jump; 1-2 move=0,1; 2 aim=90,10"` (and `back` and `start`, the scoreboard's and the pause menu's, `grenades`, the Black button's switch of grenades, and the D-pad's `up`, `down`, `left` and `right`) presses, holds and aims on the simulation's clock, in seconds from the scenario's start, the same at any simulation rate (`tools/scorecard`); its `gyro=<x>,<y>,<z>` (degrees a second about a controller's axes, SDL's: x right, y up, z toward the player), `tilt=<x>,<y>,<z>` (the accelerometer's up in those axes), `gyro_button` and `gyro_calibrate` play a controller's gyroscope on controller 1, a thousand samples a second through the code a real one's go through (`input.gyro_aim`); its `mouse=<x>,<y>` moves the mouse that many counts a second (x right, y down) on the real clock, its motion coming with the window's events as a real mouse's does (the view drawn's late reading of it too, `display.direct_camera`); its `key=<action>` holds a keyboard action (its `controls.<action>` name: `key=move_forward`, `key=walk`) as its key would be. An action after `p<n> ` is played on controller n (2 to 4, a split screen player's, connected for the script) rather than the first: `"script:4 p2 start; 5 p2 down; 6 p2 jump"`. A script's controller is read as a connected one is, the first's too: in a game its D-pad Right pings and its D-pad Down shows and hides the Spartan link, as the stock layouts' do. |
| `debug.network_test_vehicle_seat` | `""` | `HALO_NETWORK_TEST_VEHICLE_SEAT` | `"<vehicle>:<seat>"`: `debug.network_test_vehicle` seats the player in the nearest vehicle whose tag name has `<vehicle>` in it, in its first free seat whose label has `<seat>` in it (`"warthog:passenger"`, `"warthog:gunner"`); empty, the nearest vehicle's driver's seat (`tools/capture.py`'s Warthog scenes). |
| `debug.network_test_hijack` | `""` | `HALO_NETWORK_TEST_HIJACK` | `"<seconds>[:watch\|:client][:empty][:moving][:vehicle=<name>]"`, rounds separated by `;` (each one's seconds counted from the game's start, at least eight after the last's): that many seconds into an automated test game the host seats an enemy of the first player (a bot, else a split screen's second player, else the campaign's nearest enemy that can drive it) in the Ghost nearest them (or the vehicle and seat `debug.network_test_vehicle_seat` names, `"warthog:gunner"`; on a campaign level, made first as `cheat_all_vehicles` makes them) (`:vehicle=scorpion`: that round's vehicle) and holds it still a while (`:moving`: a second on, drives it on at 4.5 world units a second past the jacker, stood two units ahead of the entrance; `:empty`: nobody in it, the stock entry's comparison); a second on it stands its own player (a split screen's first) at the driver's entrance to hijack it (`game.vehicle_hijack`) and the other players off to its side facing it (`:client`: another machine's player jacks; a client's own `:watch` says it watches). The jacker holds the action button as a `debug.test_input` script says (`"script:22-24 action"`). Each machine saves a frame a tick (`hijack<tick>.bmp` in `debug.screenshot_directory`, a later round's `hijack<round>_<tick>.bmp`) from 1 second on to 7, and six seconds on logs who drives the vehicle and where its riders went. |
| `debug.network_test_cues`, `debug.network_test_cue_players` | none, `1` | `HALO_NETWORK_TEST_CUES`, `HALO_NETWORK_TEST_CUE_PLAYERS` | Console lines a test runs at their seconds, from the first tick that many players are in (`"<second> <line>\|..."`). |
| `debug.network_test_stop` | `0.0` | `HALO_NETWORK_TEST_STOP` | The game quits that many seconds after the cues' clock starts (`debug.network_test_cues`), at that tick, once its second is logged and between two ticks: every run of a test plays the same ticks, however fast the machine goes (`tools/stagekit`, `tools/scorecard/identity.py`). `0`: never. |
| `debug.network_test_coop_continue` | off | `HALO_NETWORK_TEST_COOP_CONTINUE` | A test host's co-op game goes on from the host's own co-op saved game (`coopsave.bin` in player 1's profile, which `debug.network_test_profiles` gives it), as co-op HOST's CONTINUE does (`game/network_coop.c`). |
| `debug.network_test_coop_continue_from` | none | `HALO_NETWORK_TEST_COOP_CONTINUE_FROM` | A test host's co-op game goes on from a kept checkpoint of its level ("Kept checkpoints"), as Choose Mission's CONTINUE FROM... does: `newest`, or a kept checkpoint's name (`a30_20261129_135409_1611`). |
| `debug.network_test_step_cost` | `0.0` | `HALO_NETWORK_TEST_STEP_COST` | A network game's client spends this many milliseconds more on each step it runs (each sub-step at 60 and 120), busy, as a slower computer's heavier ticks would: a test of how a client bears ticks that cost more than their time (`game/network_test.c`). `0`: none. |
| `debug.network_test_lobby_cues` | none | `HALO_NETWORK_TEST_LOBBY_CUES` | Console lines a test's host runs in its first lobby, at their seconds of its setup, before `debug.network_test_start` starts the game (`"<second> <line>\|..."`). |
| `debug.bot_trace` | `0` | `HALO_BOT_TRACE` | Every this many seconds, each bot's state is written to the log: where it is and where it goes, its path, its target and its weapon. `0`: never. |
| `debug.play_log` | `""` | `HALO_PLAY_LOG` | A file to write every player's state to, about 60 times a second (`port/linux/game/play_log.c`): where each is, how it moves and aims, its controls, weapon and health; for studying how people play beside the bots. A relative name is in the data folder (the macOS app's, which can write nowhere else). `tools/play_log/` reports on one: `aim.py` (reactions, turning, firing), `fights.py` (the aim and blows metric by metric, people against the bots of each skill), `movement.py` (strafing, jumps, crouching, retreats, spacing), `travel.py` (teleporters, vehicles). |
| `debug.match_log` | `""` | `HALO_MATCH_LOG` | A file that a Glassed game's `glassed event:` and `glassed pool:` lines are also added to the end of; it is never cleared. Give a relative name, not a full path: it is in the data folder. Empty: none. `tools/glassed_log.py` reads it (refer to "Glassed"). |
| `debug.bot_player` | `false` | `HALO_BOT_PLAYER` (set) | In a local game with bots (`bots.count`), a bot of its own plays the first player too, and its view is drawn as the player's: footage of a fighter without a person at the controls. |
| `debug.bot_player_skill` | `false` | `HALO_BOT_PLAYER_SKILL` (set) | With `debug.bot_player`, the player's bot aims and fights as the other bots do at `bots.skill` (their reactions, flicks, tracking lag, misses and blows), not with the steady hand of the trailer's footage: footage of the bots' aim from behind a bot's eyes. |
| `debug.bot_player_weapon` | `""` | `HALO_BOT_PLAYER_WEAPON` | With `debug.bot_player`, a weapon (part of its tag's name: `sniper`, `rocket`) the player's bot goes for wherever on the map it lies, and keeps; with a sniper rifle it looks through the scope at a distance. |
| `debug.bots_weapon` | `""` | `HALO_BOTS_WEAPON` | A weapon (part of its tag's name: `assault rifle`, `\pistol`, `sniper`) every bot spawns with and keeps while it has rounds, to measure the bots' aim with one weapon: halo.log's `bots: ... aim` line, each minute, gives each weapon family's rounds that struck someone of those fired. |
| `debug.bot_player_grenades` | `""` | `HALO_BOT_PLAYER_GRENADES` | With `debug.bot_player`, `plasma`: the player's bot spawns with four plasma grenades and no frags, and throws them at 4 to 18 world units, six times as often as a bot, for sticks. |
| `debug.bot_player_vehicle` | `""` | `HALO_BOT_PLAYER_VEHICLE` | With `debug.bot_player`, a vehicle (part of its tag's name: `warthog`, `ghost`) the player's bot walks to and boards whenever it is on foot, a free one nearest first, and drives: along its paths, and full ahead at the enemies it fights. |
| `debug.campaign_bot` | `false` | `HALO_CAMPAIGN_BOT` | Benchmarks: a campaign level's first player played by code, the same every run (`bots.c`, [docs/campaign_bot.md](../../docs/campaign_bot.md)): it fights the enemies in sight with the scripted `hunt` aim and walks `debug.campaign_bot_route`'s places by the bots' path search, logging the places and checkpoints with their ticks. |
| `debug.campaign_bot_route` | `""` | `HALO_CAMPAIGN_BOT_ROUTE` | With `debug.campaign_bot`, the route file it walks, in the data folder (beside `maps`: `campaign_bot/b30.txt`, copied from `tools/campaign_bot/`); empty: none, it fights and walks on ahead. |
| `debug.campaign_bot_seconds` | `0.0` | `HALO_CAMPAIGN_BOT_SECONDS` | With `debug.campaign_bot`, quit once it has played this many seconds of the level (game time); 0 never. |
| `debug.touch_menus` | `false` | `HALO_TOUCH_MENUS` | Lays the menus out as the touchscreen's builds (Android, iOS) do: their `touch` screens (Multiplayer's tiles, the server browser, the lobby, Host Controls and the Party screen with every tap target a finger's size, the tabs as chips and the footer's key prompts as buttons), for looking at them on a computer. Read as the menus load. |
| `debug.touch_targets` | `false` | `HALO_TOUCH_TARGETS` | Outlines the tap targets of the menus (item green, value blue, list slot yellow, legend button red, the band beside the slots of a list orange, keys of the on-screen keyboard white), marks where the last finger went down and the last tap landed for 3 seconds, and logs each tap with the target that it hit (for a value, also where it splits into previous and next): to judge the accuracy of touch. |
| `debug.log_addresses` | `false` | `HALO_LOG_ADDRESSES=1` sets `true` | `true`: other machines' internet addresses are written whole in `debug.txt` and the console, for debugging your own network. `false`: a public address is written as a tag (`addr#3f2a9c`) that matches up only within one run; local network addresses are always whole. Do not post a `debug.txt` written with this on. |
| `debug.network_forms_before` | `false` | `HALO_NETWORK_FORMS_BEFORE` | An OpenH1 game's messages go in the forms and at the rates they had before they were cut down: the players' states at every sub-step, the tick states, objects, controls, relayed input and predictions unpacked, and the statistics and inventories every second. For comparing the two, and as a fallback. |
| `debug.network_timing_before` | `false` | `HALO_NETWORK_TIMING_BEFORE` | A network game's machine whose frames nobody sees (a headless host or client) reads its datagrams before it waits for its next step, a host sends on what it read just before its step in a datagram of its own, a host that draws reads its datagrams only at its frames (not on a thread of its own while each frame waits for the display), and a client's clock takes no account of its frames, as before (steps run when due either way). For comparing the two, and as a fallback. |
| `debug.network_latency_trace` | `""` | `HALO_NETWORK_LATENCY_TRACE` | A file to write, in a network game, when each player's control change was sampled, sent, received, read, applied and shown on this machine, on the computer's monotonic clock; `tools/net_latency.py` joins the machines' files into each hop's figures (`NETCODE.md`, "Latency by hop"). Empty: none. |
| `debug.network_relay_only` | `false` | `HALO_NETWORK_RELAY_ONLY` | Internet play's tunnel sends to other players only through a relay and drops what comes straight from them, as when two NATs keep the machines apart: to test the relays (`network.relays_file`) between two machines that could meet directly. |
| `debug.network_latency`, `debug.network_loss`, `debug.network_corrupt`, `debug.network_corrupt_stream`, `debug.network_corrupt_after` | `0` | `HALO_NETWORK_LATENCY`, `HALO_NETWORK_LOSS`, `HALO_NETWORK_CORRUPT`, `HALO_NETWORK_CORRUPT_STREAM`, `HALO_NETWORK_CORRUPT_AFTER` | The game holds all the data that it receives for this number of milliseconds, ignores this percentage of the datagrams, and damages this percentage of the datagrams it receives, and this percentage of its reads of streams, at random (bytes changed, cut short, stretched or replaced), from this many seconds after the start. Use the first two to test the netcode as on the internet, and the others to test that nothing another machine sends can crash the game (a damaged stream is closed, so a little goes a long way; a host's messages to its own client are damaged too, so start damaging once the game has started). |
| `debug.voice_test` | `false` | `HALO_VOICE_TEST` | Automatic tests of voice chat: a tone replaces the microphone, and each voice that the game hears is written to the log once each second. |
| `debug.bsp_switch_test` | `0.0` | `HALO_BSP_SWITCH_TEST` | Every this many seconds of a campaign level, the game switches to the scenario's next structure BSP (as a load zone does), puts the first player on the first cutscene flag inside it, and logs the frame the switch was in, the longest frame of the three seconds after it, and the longest and median frames before it (`bsp switch test:` lines, `game/bsp_switch_test.c`); `0` never. |
| `debug.setting_test` | `""` | `HALO_SETTING_TEST` | `<setting>=<value>@<seconds>`: that many seconds into a level (of its game time), the setting is written as Settings' OK writes it, so that a change in play can be timed (`game/bsp_switch_test.c`); `""` never. |
| `debug.audio_device_name` | `""` | `HALO_AUDIO_DEVICE_NAME` | A device of this name listed first in Settings > Audio's OUTPUT DEVICE and INPUT DEVICE, as if the system had it (choosing it plays on the device of the system), so that a long name's row and panel can be tested; `""` none. Not on Android. |
| `debug.audio_propagation_key` | `false` | `HALO_AUDIO_PROPAGATION_KEY` | Scroll Lock switches `audio.propagation` between `"xbox"`, `"enhanced"` and `"inhouse"` for the run (not saved), to compare them while playing; the console and the log say which. |
| `debug.latency_log` | `""` | `HALO_LATENCY_LOG` | A file to write a line to for each press of the fire control and each move from standing of the first player, on the controller (`fire`, `move`) and on the mouse (`click`), and each turn of the mouse from still (`turn`), in milliseconds: the press to the reading of the controller or the mouse, the reading to the simulation step that acts on it (the weapon fires, the unit moves; for a turn, the view takes it), that step to the first frame drawn after it, that frame to the first frame that shows it (the frames draw a tick behind: "Frame rate"), and that frame's drawing and handing on, and whether the player sat in a vehicle (a move of the vehicle, a shot of its gun: `game/latency_log.c`). A press in a menu (the D-pad, A or the left stick, `menu`) is acted on when the menu takes it (the selection moved, an item chosen). A rumble from rest gets a `rumble` line: the step that made it to the first write of the motors (the SDL call), its time on, and the time the game gave it. `tools/latency_summary.py` gives each stage's median and 95th percentile, those in a vehicle apart. A shot's sound gets a line of its own, from the step to the sound heard ("Sound delay"). `debug.test_input = "latency:<seed>"` pulls the fire control, pushes the stick, clicks the mouse and moves it in turn on the real clock, so the presses fall anywhere in a tick (`"latency:<seed>:fire,click,turn"` plays those kinds only, and `"latency:<seed>:menu"` the D-pad down and up in a menu; the mouse's come as its events do); with `debug.network_test = "local:bloodgulch:swat"` the player holds SWAT's pistol, which fires as the control is pulled (the plasma pistol a multiplayer game starts with otherwise fires as it is let go). The way to the screen after that is the renderer's (`HALO_METAL_STATS` on the Mac; with Vulkan, `HALO_VULKAN_FRAME_LOG`, which `tools/latency_summary.py --frames` joins to the presses by the two times each line ends with, the press and the showing frame's input read in nanoseconds of `CLOCK_MONOTONIC`, for the press to that frame's present and to its time on screen). |
| `debug.determinism_log` | `""` | `HALO_DETERMINISM_LOG` | A file to write a line a tick to: a hash of the game state as the tick left it, the random seeds, and every taker of a seed since the line before by its call site (in the tick, in the frames, on other threads). Two runs of the same input compared with `tools/determinism_compare.py` first differ where something besides the input reached the game. |
| `debug.ragdolls` | `0` | `HALO_RAGDOLLS_DEBUG` | `1`: a line in `debug.txt` each time a ragdoll starts, sleeps, wakes or is let go, and their cost every ten seconds; `2`: each one's rig too, and how far each one's root is from its body's (each tick it is awake, each second it sleeps). Also lets the console's `ragdolls` tests run in a local game (`ragdolls boom`, `shoot`, `headshot`, `backshot`, `punch`, `ram`, `kill`, `spawn`, `cam`, `nomemory`; `ragdolls punch 1 5 body` strikes the last body to die; `ragdolls stats` always). `0` none. |
| `debug.demo_quit` | `false` | `HALO_DEMO_QUIT` | Quit when the demo played (`demo.play`, `--demo`) ends, or cannot be played, for tests. |
| `debug.demo_stop` | `0.0` | `HALO_DEMO_STOP` | Quit once the demo played reaches this many seconds (after a seek too), as `debug.demo_quit` does at its end, for tests and recordings (`tools/demo_to_recording.py`). 0: never. |
| `debug.demo_seek` | `""` | `HALO_DEMO_SEEK` | `"<at>,<by>"`: the demo played seeks by that many seconds (negative: back) once it reaches `at` seconds, to the snapshot nearest before, for tests. Empty: none. |
| `debug.demo_verify` | `false` | `HALO_DEMO_VERIFY` | The demo played is compared with each of its snapshots as it reaches them (record with a small `demo.snapshot_seconds`), and the first bytes apart are logged, by allocation (an object's by its tag and offset), to find where a playback parts. |
| `debug.demo_log` | `false` | `HALO_DEMO_LOG` | Log each whole game state the demo being recorded takes, and why (`docs/demos.md`). |
| `debug.determinism_dump` | `0` | `HALO_DETERMINISM_DUMP` | With `debug.determinism_log`, the tick after which to write the game state too, counted as logged from 1 (its allocations in order, to `<log>.<count>.bin`), to find where two runs' game states differ (`tools/determinism_compare.py --dump`), and that tick's first frame as `<log>.<count>.bmp`; `0` none. |
| `debug.trace`, `debug.trace_seconds`, `debug.trace_mutation` | `""`, `0.0`, `""` | `HALO_TRACE`, `HALO_TRACE_SECONDS`, `HALO_TRACE_MUTATION` | A file to write a line a simulation step to (`game/sim_trace.c`): the players' place, velocity and aim, each projectile's, and the step's shots, projectiles made, strikes and detonations, timed in seconds from the scenario's start; quit once the scenario has run `debug.trace_seconds`; `debug.trace_mutation` puts a known bug in on purpose (`head_start`, `jump`, `speed`), which the scorecard must catch (`tools/scorecard`), or `unseeded`, a draw of the game's seed by the host's clock, which `tools/scorecard/identity.py --repeat` must catch. Off, it costs a test a call. `HALO_GUEST_IMAGE` (the environment only) runs another guest image in the game's place: StageKit's map writer (`tools/stagekit`). |
| `debug.fresh_memory_fill` | `""` | `HALO_FRESH_MEMORY_FILL` | `"zero"` or `"pattern"` (0xAA): what the allocators give out without clearing it (the game state's and the caches' memory, the game's `malloc` and `realloc`, `GlobalAlloc`) is filled with that, to find reads of memory never written ("Determinism"); empty as the game always has. |
| `debug.frame_time` | `0.0` | `HALO_FRAME_TIME` | Seconds of game time each frame runs, whatever time it took, so that two runs of the same input run the same frames (the determinism check, with `debug.determinism_log`); the sound is timed by the frames too, mixed with no device; `0` the time each frame took. |
| `debug.bots_tactics_team` | `-1` | `HALO_BOTS_TACTICS_TEAM` | With `bots.tactics`, only this team's bots (`0` red, `1` blue) play together, the other team's each on its own, to measure what the team play is worth (the bots' minute line gives each team's kills); `-1` both teams'. |
| `debug.random_seed` | `0` | `HALO_RANDOM_SEED` | The random seed of the network games this machine hosts, so that a test plays the same game again (where players spawn, the weapons' spread, the AI's choices); `0` a new one for each game, from the clock. |
| `debug.audio_log` | `false` | `HALO_AUDIO_LOG` | Write to the log, five times a second, each sound placed in the world that plays: where it is from the listener (metres ahead, right and up), its gain in each ear (through the HRTF, its delays and filters too), the time the mixing takes, how long the sound device waited for its frames of the time it had queued, and its dropouts ("Sound delay"). |
| `debug.audio_record` | `""` | `HALO_AUDIO_RECORD` | Record the game's sound as it plays (with a device or without) to this WAV file, 48 kHz, for automatic tests, written by a thread of its own (the mixer never waits on the disk). Empty: none. |
| `debug.audio_record_format` | `"float"` | `HALO_AUDIO_RECORD_FORMAT` | What `debug.audio_record` writes: `"float"` 32-bit float (`WAVE_FORMAT_EXTENSIBLE`) with every output channel (on 5.1 front left, front right, center, LFE, back left, back right), the mix before the limiter and the master stage, so nothing over full scale is cut; `"stereo16"` 16-bit stereo (the front pair, on 5.1) as heard, after them, as it was (the website's capture scripts). |
| `debug.dsound_log` | `""` | `HALO_DSOUND_LOG` | Log every DirectSound call the game makes (each stream's format, the packets it submits, every volume, pitch, 3D, I3DL2, mix bin, listener and environment set, and stops), each with its time, to this text file, and the packets' sound data to the same name with `.data` added, for replaying the calls on an Xbox. Buffered, and nothing is done while it is empty. The data is the maps' sounds: keep the files private. Empty: none. |
| `debug.sample_seconds` | `0.0` | `HALO_SAMPLE` | The builds with a host only (Linux, Android, macOS). The host writes to the log, this often in seconds, where each game thread is: its program counter and frame chain, to find where the game spends its time or stops. `0`: never. |
| `debug.stall_ms` | `100.0` | `HALO_STALL_MS` | The builds with a host (Linux, Android, macOS, Windows). When the game goes this many milliseconds without a frame (never less than twice the recent frames' time, so `1` catches each frame twice as long as the others), the host samples the game's thread and the render thread from that moment, every eighth of the threshold (1 to 10 ms) until the frame comes, then logs (`stall:` lines) how long it was, how many frames have been that late, where the two threads were (the samples grouped by frame chain, commonest first: guest addresses for `halo_guest.elf`, host ones by library and symbol or offset) and the work in progress (pipelines made or waited for, the loading screen); a frame over it that ended before a sample could be taken gets a line of its own. The report (F8) has the log. `0`: never. |
| `debug.memory_watch` | `true` | `HALO_MEMORY_WATCH` | The builds with a host only (Linux, Android, macOS). `true`: the host notices the game's writes to cached textures and vertices by page protection. `false`: it compares page contents once a frame instead, which is slower. |
| `debug.demo_perf_log` | `false` | `HALO_DEMO_PERF_LOG` | A performance log beside each demo recorded (DEMO FRAME TIMES in Settings > Video > Frame Rate & Sync > Performance Tools): `demos/<name>.perf` for `demos/<name>.demo`, a text line for each frame with the game's tick then (the demo's tick numbers), the frame's number, and microseconds of the frame, the game thread's CPU, the GPU (-1 not measured), the render thread and the waits; stalls of 50 ms or more (loads, where a load zone's switch was coming) and pipelines built as events; and a summary every 10 seconds (the average, the 1% and 0.1% lows). Begun and ended by the demos' listener (`demo_set_recording_listener`): the demo, its format and its determinism are unchanged, and a shared demo carries none of it. The logs of demos that are gone are deleted as the next recording starts; a pinned demo's stays in `demos/`. `tools/demo_perf.py <demo>` joins them: the summaries, the events and the slowest frames at their ticks (`port/linux/src/report.c`). |
| `debug.agent_link` | `false` | `HALO_AGENT_LINK` | Developers only, never in the menus: a script on this machine (`tools/rig/agent-link`, README there) messages the player by appending lines to `agent/inbox.jsonl` in the data root (`{"id":..., "text":..., "choices":[...]}`, read once a second), shown as chat lines of "Claude" in any game. F5, F6 and F7 pick the first three choices, T types a reply (in a network game, a chat line starting `@claude`), and the answers and each F8 report (its zip, the demo being recorded, the map) go to `agent/outbox.jsonl`. It also tunes the ray-traced lighting live: a `{"cmd":"set","env":"HALO_LT2_VIEW=vis -HALO_LT2_SCALE"}` line sets or unsets `HALO_LT_*` and `HALO_LT2_*` settings, read again from the next frame; a message with `"sets"` (one for each choice) is an A/B whose F5, F6 and F7 apply a set and keep it up for flipping; `{"cmd":"reload","dir":<folder>}` makes the light passes' kernels again from the folder's SPIR-V (`tools/rig/README.md`). Files only: no socket, nothing leaves the machine (`port/linux/src/agent_link.c`). |
| `debug.timings` | `false` | `HALO_TIMINGS` | Developer timings (DEVELOPER TIMINGS in Settings > Video > Frame Rate & Sync > Performance Tools). `true`: from the next frame on, the game's CPU sections are timed, the original's `profile_enter` sections and the port's `PROFILE_SECTION`s (input, AI, objects, effects, scripts, present...: `port/linux/include/profile_sections.h`), and the performance overlay's detailed view adds the busiest four over the last 120 frames (by short labels: GAME TICK, SIMULATION, OBJECTS...; the console keeps their names), the objects, effects and particles alive and the pipelines defined. With Vulkan it also times the passes every 10 frames from the next frame until it is turned off, where `debug.pass_times` is 0, and the overlay shows them by the setting that owns them (SMAA, FXAA, PANINI, MSAA RESOLVE, AO, FINAL PASS; the rest as OTHER: shadow maps and soft particles are not told apart yet), with the draws a frame. Metal's passes are not shown. `false`: nothing is timed (each section tests a flag, as the original's did). |
| `debug.pass_times` | `0` | `HALO_PASS_TIMES` | Every this many frames, the Vulkan backend times each of the frame's passes on the GPU (a timestamp after each, in the frame's submissions) and logs every 30 timed frames each kind of pass (the graphics setting that owns it: SMAA, FXAA, PANINI, MSAA RESOLVE, AO, FINAL PASS; else its size, colour, depth, MSAA, put aside or not) with its milliseconds a frame and its share of the GPU's time, then a line of them by owner (the rest as OTHER) with the draws a frame, which the performance overlay reads with `debug.timings`. The shares hold whatever clock the GPU runs at, which a phone's governor changes. The menu's particle galaxy (`display.menu_galaxy`) times its own draws as well, logged every 120 of a kind (`vulkan: menu galaxy, the whole image` or `a stored slice`). 0: never. |
| `debug.kernel_times` | `0` | `HALO_KERNEL_TIMES` | Every this many frames, the Vulkan backend times each unit of the frame's GPU work on its own: each kernel launched (lt2's by its source, the old light pass's raygen kernels by theirs), a pass's draws of each kind (the light pass's, `LIGHT TRANSPORT draw fa M`; the compose) or the game's draws by category (`game MODELS`), the pre-pass and the material pass (`AO pre-pass`, `AO material pass`), the ray-traced scene's builds (`AS scene`, `AS meshes`...), each setting's work (`DLSS`, `DLSS RR`, `FSR`, `<setting> outside passes`), the early commands. A timestamp is written where the work recorded into a command buffer changes, labelled by the work before it, so each piece is counted under what recorded it; read back, they are sorted by their times, which splits the frame's time from its first timestamp to its last with nothing counted twice. Every 30 timed frames it logs `vulkan: kernel times: frames F to L (N timed), timed T ms a frame, span S ms, between submissions G ms, measured M ms (P% timed), K timestamps a frame`, the total against the frame's GPU time as `debug.gpu_stats` measures it, then a line `vulkan: kernel time: X ms, C a frame, LABEL` for each, the largest first; `tools/kernel_times.py` makes a table of a run's (p50 and mean), or of 2 to 4 runs side by side. A timed frame is slower than an untimed one by the overlap the timestamps take away (each waits for the work before it); untimed frames cost a test of a flag. 0: never. |
| `debug.telnet_console`, `debug.telnet_console_port` | `false`, `2323` | `HALO_TELNET_CONSOLE`, `HALO_TELNET_CONSOLE_PORT` | The game listens on 127.0.0.1, on this port, for a script console (connect with telnet). The console has no password, so only this computer can reach it. |
| `debug.profile_record`, `debug.profile_record_when`, `debug.profile_memory` | `false`, `"start"`, `256` | `HALO_PROFILE_RECORD`, `HALO_PROFILE_RECORD_WHEN`, `HALO_PROFILE_MEMORY` | Profiling builds only (`configure.py --profile`). Record without a command; `"start"` records from the first frame until the first map change, `"game"` records each game outside the main menu. Memory is 4–1024 MB. Numbered `profile_<stamp>_<role>.part<n>.json` files remain in `profiles/` after recording. Refer to "Profiling builds" in [docs/building.md](../../docs/building.md#profiling-builds). |


### Classic and Enhanced

`display.graphics` (Video Setup > Graphics > Preset) chooses the settings
of the 3D view's look together. Each of them that is commented out in
`config.toml` takes the preset's value; one that is set (in the file, by its
environment variable, or in the Settings menu) keeps its own value. In the
Settings menu, Preset shows the rows it chooses at its values as it
changes, and a row written at the preset's value is commented out again,
so that choosing Classic or Enhanced there chooses them all.

| Setting | Classic | Enhanced |
| --- | --- | --- |
| `display.anti_aliasing` | `"off"` | `"smaa"` (iOS and Android: `"msaa2x"`) |
| `display.anisotropic_filtering` | `0` | `16` |
| `display.shadow_resolution` | `128` | `512` (`256` on Android and iOS) |
| `display.per_pixel_lighting` | `false` | `true` |
| `display.model_detail` | `"auto"` | `"native"` |
| `display.dynamic_lights` | `"classic"` | `"enhanced"` (`"classic"` on Android and iOS) |
| `display.ambient_occlusion` | `"off"` | `"off"` (opt-in for now) |
| `display.soft_particles` | `false` | `true` |
| `display.alpha_coverage` | `false` | `true` |
| `display.smooth_lightmaps` | `false` | `true` |
| `game.enhanced_animations` | `false` | `true` |
| `display.menu_fade` | `true` | `false` |

Enhanced is the default, the same on every build: every improvement. SMAA
is one pass of fixed cost whatever the scene, where multisampling multiplies
the work of each of the game's passes; anisotropic filtering costs about
0.08 ms a frame at 4x at 1080p. A phone or a headset that runs hot or short
of its refresh rate with it can be set lower setting by setting, or with
Classic. `"auto"` model detail is `"native"` in the headset's eyes. Classic
keeps `"auto"` for that reason: the headset's eyes have many more lines than
the Xbox's 480. Ambient occlusion (`"world"`) is opt-in while its cost on
slower GPUs is measured and brought down (#671).

A renderer without a feature draws without it, as it does when the setting
is chosen by hand. Vulkan (the Linux builds, Windows, Android) and Metal
(macOS, iOS) draw them all, SMAA on a phone too. Enhanced gains them as the
renderers do.
The preset changes the drawing, and how the player's body moves
(`game.enhanced_animations`): Classic plays the campaign exactly as the Xbox
did, since the AI reacts to the player's body, and Enhanced turns the body
with the aim in a jump and a throw. In an OpenH1 network game the host's
animations setting decides the turn for every machine.
The HUD, the text, the field of view, smooth motion and the shield glow
keep their own settings.

## MCC maps

Halo 1 maps from the Master Chief Collection (MCC) play from a folder of
their own, `mcc_maps`, beside `maps` and `custom_maps`, with readers,
conversion and script adapters of their own: the Xbox and Custom Edition
maps load as before. The Windows and Linux builds find the Steam Workshop
packages a player has subscribed to (Settings > Network Setup > Map Sharing >
MCC Packages: WORKSHOP MAPS, `game.workshop_maps`); a package copied into
`mcc_maps` works on every build, and the Android app imports one (refer to
[port/android/README.md](../android/README.md#importing-mcc-packages)).
CAMPAIGN MISSIONS (`game.mcc_campaigns`) takes a package's campaign
manifest for its missions' names, order and progression.
[docs/mcc_maps.md](../../docs/mcc_maps.md) has the formats, the resources
(`mcc_maps/_shared`) and the limits, and
[docs/reading/mcc_level_previews.md](../../docs/reading/mcc_level_previews.md)
how the menus find a package's previews.

In Classic online play every map family uses OpenCE's network version 44:
older builds cannot join. MCC content's identity, the sharing consent and
the load progress are checked apart from the Xbox and Custom Edition maps'
(refer to [NETCODE.md](NETCODE.md)).

## Updates

The builds from GitHub Actions (refer to the main [README](../../README.md#download))
can update themselves. At start-up, the game asks GitHub for the latest
release. The game does not wait for the answer. If the latest release is not
newer, the game does nothing.

If the latest release is newer, the game asks: "Do you want to update?"

- Select "Yes" to update. The game downloads the release for this platform
  (`OpenH1-Linux.zip`, `OpenH1-Linux-ARM64.zip`, or the
  VR build's `OpenH1-Linux-VR.zip`: "VR"), replaces its files
  and starts the new
  version. The old files get the extension `.old`. The new version deletes
  them.
- Select "No" to continue. The game asks again at the next start.
- Select "Do not ask again", then "Yes", to stop the questions. The game
  writes `auto = false` in the `[update]` section of `config.toml`. To get
  the questions again, set `auto = true`.

Under gamescope (the Game Mode of the Steam Deck), a system dialog stops
the game, so the game asks in its own menus, and you answer with the
controller:

- When the latest release is newer, the game downloads its zip in the
  background while you play, into `update.partial/` beside the game.
- Then, at the main menu, it asks: "A new version is ready. Update now?"
- UPDATE: the game replaces its files as above (the old ones as `.old`),
  and starts the new version in the same process. Steam started that
  process and waits for it, so Steam does not see the game quit or crash,
  and the game stays open in Game Mode. If the new version cannot start
  there, the game quits; start it again from the library.
- NOT NOW (or B): the game goes on. It asks again at the next start, which
  deletes the download first.

To stop the questions, turn off Settings > Network Setup > Check for
Updates (`update.auto`). `update_answer = "yes"` (or `"no"`, `"never"`) in
the `[debug]` section answers without the question. The Windows build under
Proton does not ask under gamescope: update it from the desktop.

The game downloads through HTTPS. It examines the certificate of the server
against the certificate authorities of the system: on Linux, the bundle of
the distribution (`src/posix_update.c`, with Mbed TLS); on Windows, the
certificate store of Windows (WinHTTP). The game's folder must let the
game write to it.

When GitHub has trouble (no answer, or a 5xx, 408, 425 or 429), the game
tries each download two more times, after 1 s and then 3 s. If a file of
the release does not come from its link
(`github.com/OpenH1/goath1/releases/download/...`), the game asks GitHub's
API for the same file (`api.github.com/.../releases/assets/<id>`, the id
from the API's answer about the release). This happens when the servers of
GitHub's release links fail and its API does not. The checks below are the
same wherever the bytes came from. The game gets `SHA256SUMS` and its
signature before it asks you about the release, and it does not ask if it
cannot get them. If GitHub cannot be reached, the game shows no message,
even after you select "Yes": it writes the failure to the log, you play
on, and it looks again at the next start. A refused download, or an install
that fails, still shows a message.

Before it unpacks a download, the game checks it against the release's
`SHA256SUMS` and that file's signature, `SHA256SUMS.sig`: an Ed25519
signature by OpenH1's release key, whose public key the game carries
(`port/assets/release-key.pub`; `src/release_signature.c`). A signature
that is not the release key's, or a download whose SHA-256 is not the one
`SHA256SUMS` lists, is refused, and the game stays as it is. A release
with no signature is refused too (`RELEASE_SIGNATURE_REQUIRED`,
`src/release_signature.h`): every release is signed. `tools/release_sign.py
verify SHA256SUMS` (OpenSSL 3) checks a signature by hand.

Only a game in a release's tree (`bin/openh1`, refer to "Packaging"), or
the Steam Frame's (below), updates itself. Builds that you make yourself
have no build number, and a build's folder (`build/linux_x86_64`) is not a
tree: they do not look for updates. An installed game (refer to
"Packaging") does not look for updates: its package manager updates it.

### On the Steam Frame

The Steam Frame's VR build (`~/apps/halo-vr`, "Steam Frame") updates itself
from the headset. It looks for a new version when its launcher,
`halo-vr.sh`, starts it (as Steam does), and `update.auto` is true
(Settings > Network Setup > Check for Updates):

- When the latest release is newer, the game downloads that release's
  `OpenH1-Steam-Frame.zip` in the background while you play, and unpacks
  it in `update.partial/` beside the game.
- Then, at the main menu, it asks in its own menus (a system dialog would
  not show in the headset, and stops the game under gamescope, where the
  Frame runs it): "A new version is ready. Update now?"
- UPDATE: the game writes `update-ready` and quits. `halo-vr.sh` then
  installs the package with the package's own `install.sh` (the same as
  installing it by hand: its `SHA256SUMS` checked, each file put in place
  with a rename, `halo` kept as `halo.prev`, the player's files
  untouched), deletes the download, and starts the new version. Its
  output is in `halo-vr.log.prev`. If the install fails, the game starts
  as it was.
- NOT NOW (or B): the game goes on. It asks again at the next start (the
  launcher deletes the download first).

`update_answer = "yes"` (or `"no"`, `"never"`) in the `[debug]` section
answers without the question, and `update_from` names a package's zip to
update to, for tests. A game not started by `halo-vr.sh`, or not in a
folder with the package's `halo-vr.sh` and `SHA256SUMS`, does not look for
updates.

## Packaging

The release (`OpenH1-Linux.zip`, `OpenH1-Linux-ARM64.zip`,
`OpenH1-Linux-VR.zip`, and their `-debug.zip`) is laid out as a
Unix prefix is, so a package can copy its folders to `/usr` (or
`/opt/openh1`) as they are (but not the Steam Frame's
`OpenH1-Steam-Frame.zip`, its own package: "Steam Frame" in "VR"):

| Path | Contents |
| --- | --- |
| `install.sh` | The installer (`tools/linux_install.sh`: "Steam Deck"). Only in the release's zips: `tools/linux_package.py tree`, for a package, leaves it out. |
| `bin/openh1` | The game: a 64-bit executable (x86-64 or AArch64), with the game's guest image inside it. |
| `lib/openh1/libSDL3.so.0` | SDL 3, which the game loads from there (a `DT_RPATH` of `$ORIGIN:$ORIGIN/../lib/openh1`; refer to "Requirements"). Leave it out to use the system's SDL 3. |
| `share/openh1/brokers.txt` | Internet play's MQTT brokers (`network.brokers_file`). |
| `share/openh1/vr` | Only in the VR build's release: by it, `install.sh` installs that build beside the other ("Steam Deck"). |
| `share/openh1/steam/*.png` | Steam's library artwork for the game's shortcut, which `install.sh` puts in Steam's grid folder ("Steam Deck"); OpenH1 VR's in the VR build's release. Only in the release's zips, as `install.sh`. |
| `share/applications/openh1.desktop` | The desktop entry. |
| `share/icons/hicolor/<size>/apps/openh1.png` | Its icon, 16x16 to 512x512. |
| `share/doc/openh1/` | The main README and this one. |
| `share/licenses/openh1/` | The project's license (`LICENSE.md`, CC0) and the licenses of what the build carries, which ask to be carried with it. |

The game finds its files from the place of its executable
(`src/install_layout.c`): when the executable's folder is `bin/` and
`share/openh1/` is next to that folder, the folder above `bin/` is the
game's folder. Otherwise the folder of the executable is the game's folder
(a build: `build/linux_x86_64/halo`).

An installed game keeps the player's files in the player's folders, not in
the game's folder, and does not update itself:

- `config.toml`: `$XDG_CONFIG_HOME/halo-linux/` (`~/.config/halo-linux/`).
- The game data (`maps/`, which the first start copies from a disc image)
  and `debug.txt`: `$XDG_DATA_HOME/halo-linux/`
  (`~/.local/share/halo-linux/`), as are the saves (refer to "Files and
  folders").
- `brokers.txt`: the package's `share/openh1/brokers.txt`, unless the player
  puts one next to `config.toml`.

The game is installed when the player cannot write to the game's folder
(`/usr`, `/opt/openh1`), or when `share/openh1/packaged` exists. A package
adds that file (it can be empty) so that the game is installed also when its
folder can be written to: when root starts it, or in a folder that the
player owns. Otherwise the game is portable: it keeps its files in its
folder and, in a release's tree, updates itself, as an unpacked release
does.

A read-only folder without `share/openh1/packaged` (a portable copy on a
read-only disk, or `/opt/halo` with maps that an administrator put there)
keeps the `config.toml` and `maps/` it has: the game reads them there, and
puts in the player's folders only what the folder does not have. Without a
home folder (no `XDG_CONFIG_HOME`, `XDG_DATA_HOME` or `HOME`), an installed
game keeps its files in its folder, as far as it can be written to, and
still does not update itself.

To make a package from the sources, build as the releases do, and lay out
the build as the release's tree:

```sh
python configure.py --release
ninja
python tools/linux_package.py tree "$pkgdir/usr"
```

`tools/linux_package.py tree` lays out the build of this computer's
architecture (`build/linux_x86_64`, or `build/linux_arm64` on 64-bit ARM;
`--build` names another), with the SDL 3 that the build brings in
`lib/openh1`. A build that you make has no build number, so it does not
look for updates in any place.

The game needs: glibc 2.35 or later (or the glibc of the computer that
built it), the Vulkan loader (`libvulkan.so.1`) and a driver with Vulkan
1.3, the X11 or Wayland client libraries, and the PipeWire, PulseAudio or
ALSA client libraries for sound: refer to "Requirements". The first start
finds the disc image itself; its "Browse for the disc image..." is the
desktop's file dialog, through `xdg-desktop-portal` (or `zenity`), which
the game does without.

The 64-bit ARM build downloads `OpenH1-Linux-ARM64.zip` (or
`-debug.zip`), not the x86-64 one. The 64-bit x86 build downloads
`OpenH1-Linux.zip` (or `-debug.zip`), and its VR build
`OpenH1-Linux-VR.zip` ("VR").

## Frame rate

The game calculates its world at 30 Hz, as on the Xbox. On the Xbox, the
game showed one frame for each calculation (tick). This port shows more:
on Linux, Windows and macOS, without vsync, up to twice the refresh rate (`display.max_fps`); with vsync (iOS, Android, the Steam
Deck's Game Mode, or `display.vsync = true`), one frame for each
refresh of the display, for example at 60, 120 or 240 Hz.

On Linux, a `display.max_fps` with vsync off that is the display's refresh
rate, or a whole fraction of it (a half to a quarter), within one frame a
second (60 at 60 Hz, 30 at 60 Hz, 45 at 90 Hz), is shown in step with the
display: each frame is shown for that many refreshes, and
`display.low_latency` starts it just in time (`src/sdl_platform.c`'s
`platform_swap_interval`). Frames spaced by the clock alone at the
display's own rate drift against its refreshes, so now and then one is
shown twice and the next not at all: judder, while the frame counter says
60. (Windows and macOS space them by the clock, as before; the Mac's frames
with vsync off are taken at the display link's refreshes already.)

Each frame shows the world between the last two ticks
(`game/render_interpolation.c`):

- After each tick, the game keeps the camera, the position of each part of
  each object, and the first-person weapon.
- Each frame mixes the last two ticks. The mix agrees with the time since
  the last tick.
- Rotations use quaternions. Positions and scales are linear.
- A teleport, a respawn or a cut of the camera does not mix. It jumps.
- After a long frame (several ticks in one frame), the camera mixes the
  last tick only, as the objects do.
- In cinematics, a camera that moves with an object (the lifepod in a30,
  a Pelican) moves with the object as it is drawn.

Thus the frames are one tick (33 ms) after the calculation. The calculation
does not change. At `game.sim_rate` 60 and 120, the player's movement,
the vehicle a player drives (and its turns, its riders and the view from its
seats) and thrown items are drawn on the path of their sub-steps, not on
the line between two ticks (refer to "Simulation rate"). In a network game
at 60 and 120, other players, bots and the vehicles they drive are drawn
between their two newest sub-steps, not a tick behind: 0 to 8 ms behind the
simulation at 120 (0 to 17 at 60), where they were 25 to 33 ms (17 to 33),
so that they are drawn where shots meet them (`NETCODE.md`, "Remote players
drawn from the newest sub-steps"). Projectiles (bolts, bullets, needles,
rockets, grenades) are drawn so in every game at 60 and 120 (but in
cinematics): a shot is drawn leaving the gun from the frame after the step
that fired it, and on its way, a sub-step behind the simulation at most,
where it was a tick behind.

Other things the game moves once a tick are drawn between ticks as well:

- The motion tracker's sweep (and a custom blip's pulse) moves in each
  frame. The blips are still taken once a tick, as on the Xbox, and leave
  their trail a tick at a time, but the newest of each (a unit, a flag or
  ball) is drawn where its unit or goal is drawn, from where the player
  is drawn.
- A waypoint (nav point) over an object stays over the object as it is
  drawn, an ally or a vehicle on the move too (in VR as well, where the
  waypoint is drawn in the world). So does a multiplayer game's marker
  over the flag or the ball, over the player who carries it, and over
  slayer's target.
- The screen's flashes (a hit, a teleport) and a level's fades, and the
  camera's shake and knock, follow their curves in each frame. The shake
  is random once a tick, as on the Xbox; between ticks it moves from one
  tick's place to the next's. In VR the view does not shake (refer to
  "How it operates" in "VR").
- A moving object's streams of particles (a looping effect's: a
  vehicle's exhaust, a wreck's smoke and sparks) are made through each
  tick where the object is drawn, rather than in 30 clumps a second at its
  place of the tick. A one-time effect's burst (an impact, an explosion)
  is made at once, as before.
- A contrail's head (a rocket's exhaust, a needle's or a plasma bolt's
  trail) stays on the projectile in the frames between ticks, where it
  stayed behind until the next tick.
- An object made moving (a bolt, a rocket, a grenade thrown) is drawn
  from half a tick of its motion back in its first tick, not standing a
  tick at the muzzle (a whole tick back is the eye, where a bolt's sprite
  would fill the view). A projectile with a model (a rocket, a needle, a
  grenade) that hits something is drawn a tick longer, on to where it hit,
  as what it made there begins: it went a tick early, short of the wall,
  as the explosion appeared. That last tick is drawn only: nothing of the
  game sees it. At 60 and 120, where projectiles are drawn from their
  newest sub-steps, a projectile's head start and hold are drawn from half
  a tick of its motion back to where the head start put it, over the tick
  it holds, from the frame after it was fired; and one that hits something
  is drawn through the sub-step it hit in, from where that sub-step began
  to where it hit, never further.
- An object's animated glows and colours (a weapon's charge or heat, a
  vehicle's lights, a shield's flare: the values and change colours its
  shaders read) and a unit's active camouflage change between ticks, as
  its pose does.
- So do the brightness and colour of the lights on an object (a muzzle
  flash, a plasma pistol's charge, a vehicle's lights), and the light of an
  explosion or an impact fades in each frame.

The direction of the view is an exception. The game reads the mouse, the
sticks and the touch controls in each frame. In first person, on foot, each
frame points the view where the player aims at that time
(`display.direct_camera`), with the mouse's motion (and on Android and iOS
the touch controls' swipe and gyroscope) that came while the frame was
calculated: the view reads them again as the frame takes it, after the
simulation, and turns on by that motion, which the next frame's input then
gives the player (only the view drawn takes it early: nothing sent or
simulated changes; the touch controls' not while the aim assist's
magnetism slows them, which would turn the player otherwise). Thus the view
turns in the frame that the mouse moves. The view also stands where the
newest step left the player, carried on by the player's velocity for the
time since that step (where the next step changes that velocity, as the
player speeds up, slows or turns an A-D strafe, the view moves on from
where it was drawn, the difference blended away across over a tick, as a
vehicle's is below: at 30, a Legacy game's rate, it stepped past and back
every tick), and the gun and hands are posed from it with their
animations sampled at the frame's time (each between its frame and the
next, which the game advances a frame a tick, and the sway's springs where
their velocity has them): the player's own movement, shots and
reloads are seen in the first frame after the step that made them, not a
tick (33 ms) later (`debug.latency_log` measures it).

In a vehicle's seat (a driver's, a passenger's or a gunner's, in the first
person or following the vehicle), the vehicle and what it carries (its
riders, the player in the seat, its gun) are drawn as the vehicle's newest
step left it, carried on as that step moved and turned it for the time
since, their pose (the wheels, the turret's aim, a rider's animation)
still between the ticks; and the view stands at the seat's camera point on
the vehicle so drawn, aimed where the player aims at that time, with the
late motion as on foot: in the first person turned and rolled with the
vehicle as the seat's camera turns it; following it, swung about the seat's
point as the frames between the ticks swing it (its pull in where it would
pass through something, which the game finds a frame at a time, stays
smooth), turned with the player's aim (not by the late motion in a
passenger's following view, `display.passenger_third_person`, which keeps
to the firing arc). A
correction of the netcode glides the vehicle and the view together, as it
glided the vehicle before; and as a player gets in or out (or dies, or
respawns in one) the vehicle glides from the one drawing to the other, with
no jump of the tick of motion between them. Where the vehicle's next step
is not where its motion carried on put it (a wheel touching down, a
landing, a bounce, a crash), it moves on from where it was drawn, the
difference blended away over a tick, easing out and in, rather than jumped
(a start from standing is drawn at once). While the player's aim is held
at the seat's pitch limit, which the game eases toward the vehicle's tilt
a step at a time, the view's pitch is the mean of the last step's frames,
so that it moves evenly. A seat whose view is the vehicle's gun's (which
aims once a tick) is drawn as before.

Everything else, other players and their vehicles included, is drawn
between the ticks as before. In cinematics the view mixes as the other
things do, and the VR mode's eyes, on foot and in a seat, stand where they
did.

The menus read the controller, the keyboard and the mouse each frame, and
a press moves the selection or chooses an item in the frame that reads it;
that frame shows it (`debug.latency_log`'s `menu` lines). Holding a
direction repeats it four times a second, and the menus' fades and timers
run on the clock, as on the Xbox; a spinner's arrow lights for half a
second at any frame rate (it was 15 frames). The controller's rumble
starts at the end of the step that made it (a shot, a hit, a grenade) and
a vehicle's in the frame its sound starts, and lasts as long as the game
gives it from then; the game writes the motors as they change and every
33 ms while they run, and a game that stops for 100 ms (a hitch, a map
loading) leaves them stopped (`rumble` lines).

To get 30 frames each second, set `display.interpolation = false`.

### Variable refresh

A display of variable refresh (G-SYNC, FreeSync) shows a frame as it
comes, while the frames come within its range. With the desktop's defaults
(vsync off, at most twice the refresh rate) the frames come faster than
the range and tear; with vsync alone they wait in its queue.
`display.vrr` (Video Setup > Frame Rate & Sync > Variable Refresh) presents
with vsync and holds the frames `display.vrr_cap_margin` a second under the
refresh rate (VRR Frame Cap, by default 3: 117 at 120 Hz): inside the range,
each frame is shown as soon as it is ready, and vsync's queue never fills.
The game is then bounded by the display (at most one frame waits for it),
not paced to a refresh it no longer has. Auto turns it on only where the
system says VRR is active (gamescope's word, a Linux display's DRM, a Mac
screen's variable refresh), as
the log says at start; a display without VRR is unchanged. On Windows,
which says nothing reliable of it, set it to On for a G-SYNC or FreeSync
display (with VRR on in the driver's and the display's settings).

The Variable Refresh row shows what it does on each system: on Linux its
AUTO reads AUTO: ON where the system says VRR is active and AUTO: OFF
where it does not (its words then: no variable refresh screen found, and
to turn it on in the display's or the driver's settings), and ON stays the
player's to choose; on Windows AUTO reads AUTO, with words to turn it on
for a screen with G-Sync or FreeSync on; on the Mac AUTO reads AUTO: ON
where the window's screen has a variable refresh (ProMotion, or an
Adaptive-Sync display set to a variable rate in System Settings >
Displays) and AUTO: OFF where it does not. VRR Frame Cap is dimmed (its
value held) while VRR is not on; both still take the cursor, so their
words can be read.

### Low latency with vsync

With vsync on, the display shows a frame at each refresh, and a game left
to itself draws ahead of it: the Vulkan swapchain (FIFO) holds two or three
finished frames, each waiting for its refresh, and the game starts the next
as soon as an image is free. Its input is read when it starts, so what is
on screen was read two or three refreshes (33 to 50 ms at 60 Hz) before.

`display.low_latency` (`"auto"`: on, with Vulkan: Linux, the Steam Deck,
Windows and Android) paces the game by the display instead (`vulkan/xgpu_vulkan_pacing.c`,
`src/frame_pacing.h`, the command stream's `display_wait`):

- Each present has a number, and a thread waits for each in turn
  (`VK_KHR_present_wait`): it comes back when the display (or the
  compositor: gamescope, on the Deck, takes its frames about 4.6 ms before
  the refresh) has taken the frame. Without present wait (Android), the
  thread asks display timing (`VK_GOOGLE_display_timing`) each millisecond
  when each frame reached the screen and how far apart the refreshes are.
  Where the driver has both, display timing is left alone
  (`HALO_VULKAN_DISPLAY_TIMING=1` asks for it too): gamescope's layer on
  the Steam Deck answered its times `VK_INCOMPLETE` without end, which held
  the next present for good (the game showed no frame), and crashed as a
  swapchain was made from one whose times had been asked for.
- The game is paced only once the display has said when it took a
  present; the first frames go out as they come. A display that says
  nothing of 8 presents in a row is no longer waited for, and a swapchain
  that gives no image for 2 seconds lets pacing go.
- The game starts a frame only while at most one of its frames waits for
  the display, so the swapchain has three images: one on screen, one
  waiting, one drawn into.
- And not before the time it takes ahead of the refresh it is for: the
  most a frame took of the last 128, from its input read to its work done
  on the GPU, and a margin. A frame that started at its time and was done
  that margin early, but still missed its refresh, widens the margin by
  1 ms (a display that takes its frames sooner than the margin gives); 120
  frames in time narrow it by 0.1 ms, down to 0.25 ms over the margin
  that last missed, which itself comes down 0.1 ms a minute. The margin
  starts at 1.5 ms.

The game plays the same; only when each frame starts changes. On a GPU
that cannot draw a frame each refresh, the frames start at once, as before.

Bounded (`display.low_latency = "off"`), the game starts a frame as soon as at most one of its frames waits for the display,
by the same present wait, without waiting for the start time.

And with vsync on, whatever the setting and whatever the display says, the
game starts a frame only while at most one of its frames' work is
unfinished on the GPU, and, while the display has said nothing of its
presents, the swapchain has the least images the surface allows (two at
least). A driver that queues presents without a word cannot then hold more
than a frame or two of the game's. Issue #274's capture (Windows, NVIDIA,
its "Vulkan/OpenGL present method" layered on DXGI, which it chose for
FIFO) had none of this: auto was off on Windows then, five refreshes of
frames waited between a present and the screen (81 ms at 60 Hz), and the
press reached the screen 105 ms after it was made, against 11 ms with vsync
off. Present wait answered, but after longer than the thread waits for a
present (80 ms), so the display was taken for one that says nothing. Auto
is now on there as everywhere, and a present is waited for 80 ms or five
refreshes, the longer.

Measured on Linux (an RTX 4090) in gamescope's headless backend, 1280x720
at 60 Hz, a local SWAT game on Blood Gulch, `game.sim_rate` 60,
`debug.test_input = "latency:7:fire,move,click,turn"`, 80 s a run: the
press to the screen, median in ms, of fire, move, click and turn, and a
present to the screen:

| `display.low_latency` | before | after | present to screen, before → after |
|---|---|---|---|
| `"off"` (as Windows' auto was) | 96 / 100 / 100 / 91 | 41 / 40 / 40 / 41 | 50 → 32 ms |
| `"off"`, the display's answers unheeded (`HALO_VULKAN_UNHEEDED_PRESENTS=1`: the GPU's bound alone) | (as above) | 57 / 57 / 59 / 57 | 50 → 33 ms |
| `"auto"` | 11 / 13 / 11 / 12 | 12 / 12 / 12 / 12 | 1.4 to 2.0 ms |
`HALO_VULKAN_STATS=1` logs, every 600 frames, the refreshes that showed a
frame again, the frames shown after the refresh they were started for (and
how many of those took longer than any before them), the margin and the
input to screen time; `HALO_VULKAN_FRAME_LOG=<file>` writes each frame's
times (`vulkan/README.md`), which `tools/latency_summary.py --frames` joins
to `debug.latency_log`'s presses. With `debug.exit_after`,
`HALO_FRAME_SUMMARY=<seconds>` logs as the game quits its last seconds'
frames as a problem report sums them (`frames:` lines: the average, the
median, the 1% and 0.1% lows, the frames of 50 ms or more and the longest,
the GPU's time and the verdict), on every build; and on the guests' builds
`HALO_AUDIO_MIX_TIMES=<seconds>` logs that often the mixes' count and
their mean, 99th-percentile and longest times (`sound: <n> mixes in ...`:
a mix longer than its buffer's time is a buffer the device ran dry for),
and the device's longest callback. Each mix over
`HALO_AUDIO_MIX_SLOW_MS` (2 by default) is logged twice, by its request's
number: the host's line gives its time, the share of it the thread spent
on the processor (the rest is time the thread was set aside or waited),
the page faults meanwhile and the thread's priority (97 while real-time
on a Mac), and the mixer's gives the voices (listed, mixed, through the
HRTF, started) and each part's time (the hand-off, the voices, the HRTF,
the reverb, the voice chat, putting the mix in, the callback's own).
Measure with the device's own thread, not `SDL_AUDIO_DRIVER=dummy`, whose
thread is an ordinary one: under load its mixes take tens of ms that are
the scheduler's, not the mix's. `HALO_AUDIO_MUTED=1` mixes as ever and
plays silence, for measuring through the device with nobody hearing it.

Measured on Linux (an RTX 4090) in gamescope's headless backend (the Steam
Deck's compositor, without a screen), 1280x720, a local SWAT game on Blood
Gulch with `debug.test_input = "latency:7:fire,move,click,turn"`, 150 s a
run: the press to the first frame that shows it on screen (display
timing's time), median / 95th percentile in ms, off then on:

| display, `game.sim_rate` | fire | move | click | turn |
|---|---|---|---|---|
| 60 Hz, 30 | 91.0 / 115.5 → 18.3 / 36.0 | 90.6 / 113.7 → 23.0 / 37.7 | 95.9 / 119.5 → 23.0 / 36.9 | 90.8 / 116.8 → 15.5 / 22.8 |
| 60 Hz, 60 | 91.4 / 115.8 → 16.6 / 23.3 | 93.6 / 114.5 → 15.0 / 22.6 | 96.2 / 119.4 → 13.4 / 20.6 | 88.9 / 116.0 → 14.9 / 22.6 |
| 60 Hz, 120 | 95.4 / 115.5 → 13.9 / 22.3 | 85.3 / 115.3 → 14.4 / 23.3 | 90.0 / 111.4 → 15.9 / 22.1 | 96.1 / 118.2 → 16.3 / 23.2 |
| 120 Hz, 120 | 51.2 / 61.7 → 10.5 / 14.5 | 49.5 / 61.1 → 11.9 / 19.3 | 50.7 / 60.9 → 11.1 / 14.6 | 52.8 / 60.7 → 10.9 / 14.3 |

Off, a frame waited 54.4 ms from its present to the screen at 60 Hz (three
frames queued, and gamescope's 4.6 ms), 29.4 ms at 120 Hz; on, 5.9 to
6.5 ms. What is left is mostly the wait for the next frame's input read (up
to a refresh) and, at 30 steps a second, for the step. The refreshes that
showed a frame again, from the first press on, in about 7,870 frames a run
at 60 Hz: none off; 0, 1 and 1 on at 30, 60 and 120 steps (one frame that
took 2.5 ms, three times the others, at the same moment of each run), and
2 in 15,740 at 120 Hz.

Against vsync off, which the Linux builds had under gamescope before (the
Steam Deck's Game Mode, where `display.vsync` is now on unless it is set):
the same runs, 75 s each, 1280x800, `game.sim_rate` 60, and the frames
actually on screen (`HALO_VULKAN_FRAME_LOG`'s, a frame mailbox replaced
never is). Press to screen in ms, median / 95th percentile; the refreshes
that showed the frame before again; the frames drawn and never shown:

| display, mode | fire | move | click | turn | shown again | never shown |
|---|---|---|---|---|---|---|
| 60 Hz, vsync on (low latency) | 14.9 / 23.6 | 14.8 / 22.5 | 14.9 | 18.6 / 25.3 | 2 of 3,598 | 0 |
| 60 Hz, `display.max_fps = 60`, vsync off (in step: the same) | 15.6 / 23.4 | 15.5 / 23.3 | 15.7 | 17.4 / 23.6 | 1 of 3,599 | 0 |
| 60 Hz, vsync off (120 a second, mailbox) | 24.0 / 34.0 | 23.7 / 33.8 | 28.0 | 23.1 / 28.3 | 77 of 3,600 | 3,671 (51%) |
| 60 Hz, vsync off, 58 a second by the clock | 22.3 / 35.6 | 20.9 / 35.4 | 21.3 | 18.5 / 24.3 | 152 of 3,602 | 95 |
| 90 Hz, vsync on (low latency) | 17.3 / 28.9 | 12.2 / 24.4 | 15.4 | 11.9 / 17.4 | 1 of 5,397 | 0 |
| 90 Hz, vsync off (180 a second, mailbox) | 22.7 / 30.1 | 18.2 / 28.3 | 20.7 | 13.0 / 21.3 | 37 of 5,400 | 5,427 (51%) |

(Each run also had one hitch of about 0.9 s as the test game started, which
the click's 95th percentile takes; it is left out.) Vsync with low latency
is the smoothest (each refresh a new frame, its content a refresh on from
the last: 0.1 to 0.2% of the steps uneven by more than a quarter of a
refresh, against 1.0 to 1.7% for mailbox and 6.3% for the clock's limit),
has the least latency, and draws half the frames, for the battery. Mailbox
draws twice the frames, gamescope shows the newest it has when it composes,
and the content's age at each refresh wanders. A limit by the clock near the
refresh rate drifts against it: a frame shown twice, the next not at all.

### Battery saver

`display.battery_saver` (Video Setup > Battery Saver) draws less, for a
handheld's (or a laptop's) battery and heat: `"on"`, `"off"` (the default),
or `"auto"`, on while the machine runs on its battery
(`src/battery_saver.c`). The game looks at the battery every 5 seconds on a
thread of its own, with SDL's `SDL_GetPowerInfo`: the system's power supply
on Linux (the Steam Deck's too), IOKit on macOS, the battery broadcast on
Android, Windows' power status. The guest builds reach it through the host
(`host_sdl_power_info`). A machine without a battery, or one whose battery
SDL cannot read, is taken to be on its charger: Auto stays off.

While it is on:

- Each frame stays on screen for a whole number of the display's refreshes,
  as many as bring the frames each second to 60 or fewer, but not fewer than
  30, so that every tick is drawn (`frame_pacing_divisor` in
  `src/frame_pacing.h`): 60 at 60, 120 or 240 Hz, 45 at 90 Hz, 48 at
  144 Hz. A display at 60 Hz or below keeps its own rate, so there battery
  saver changes only the graphics. VR never has it. With every frame on
  screen as long as the others, the motion stays even, and the frames still
  mix the ticks (`display.interpolation`). The Vulkan host (Linux, Windows, Android)
  presents each frame that many times in its FIFO swapchain, so that the
  game waits for the display as it does at every refresh; the Metal host
  (macOS) runs its display link at that rate (a ProMotion display slows to
  it). Without vsync, the frames are spaced by
  the clock (with `display.max_fps`'s limit, the lower).
- The settings that `display.graphics` chooses (refer to "Classic and
  Enhanced") are drawn at their Classic values where they are commented
  out, whatever the preset: no anti-aliasing, no anisotropic filtering,
  128-pixel shadows, lighting at each vertex, stock model detail, the
  game's own dynamic lights. A setting that is set keeps its own value. The
  Settings menu shows the values of the file, which battery saver does not
  change.

Only the drawing changes (`game.enhanced_animations`, which the preset
chooses too, keeps its value): the game calculates its ticks as before, and a
network game is the same on every machine (`HALO_PORT_NETWORK_VERSION` is
unchanged). In VR, battery saver is off: the headset's runtime paces its
frames, and a frame held for two of its refreshes would make the player
sick. The log says when it turns on or off, and why for Auto.

To see the frame rate, set PERFORMANCE OVERLAY in Settings > Video > Frame Rate & Sync > Performance Tools
to SIMPLE, or to DETAILED for the frame's times as well (`display.perf_overlay`; OVERLAY CORNER,
`display.perf_overlay_corner`, moves it to another corner),
which is kept with the other settings. Or, for
the moment:

1. Push \` to open the developer console.
2. Enter `display_framerate true`.

In the game of another host, the console runs only the commands that change
nothing of the game (such as `display_framerate`), and the game puts back
cheats, the game speed and the settings of the drawing that show more of
the world (such as `rasterizer_wireframe`). Refer to `NETCODE.md`.

The frame rate shows at the bottom right of the screen. It is the mean over
half a second.

## 3D audio

In stereo the world's sounds reach each ear as they would reach your head,
as the Xbox's DirectSound put its 3D sounds through its HRTF: a sound to
your left is a little later and duller at your right ear, one behind is
duller, and one above or below has a tone of its own, so ahead, behind,
above and below can be told apart. The Xbox did
this on any stereo output, the television's speakers too (the game asks for
DirectSound's full HRTF whatever the dashboard's speaker setting, and the
capture shows no crosstalk cancellation after it: the effects image's
crosstalk effect would lift the sides' difference below 600 Hz by up to 12
dB, and the capture's is 7 to 11 dB under the sum, as the HRTF's alone), so `"auto"`, the default, does it
on headphones and speakers alike. A capture of an Xbox set to stereo has the
HRTF's spread: above 4 kHz the difference of its sides is as loud as their
sum and they hardly correlate (coherence 0.15 at 4 to 8 kHz), where the pan
has them 15 dB apart (coherence 0.94). The menus, the music, the HUD and the
other 2D sounds are as they were. Each ear hears a sound at its own level
in nine bands and after its own delay, from a table of the directions an
Xbox was recorded from (its final output, a sweep through Halo's own sound
calls every 15 degrees round, at 60, 40 and 20 degrees below and above and
level, and straight up and down), interpolated between them (`hrtf_place`).
Recorded and played here the same way, every one of the 120 directions from
40 below to 40 above is within 3 dB of the Xbox's in each
octave and each ear, and within 60 us in the time between the ears (below
1.5 kHz, mostly within 10 us); and it agrees with the figures measured on
the Xbox's own filters (`tools/harness/tests/hrtf.c` holds both). The VR
mode's HRTF ("Sound from your head") is the same. A sound's distance,
occlusion, reverb and Doppler shift are the pan's. On stereo the reverb's back channels play at -3 dB with the
front ones, as the Xbox's stereo downmix played its back speakers' sound.

`audio.spatial` (Settings > Audio > 3D AUDIO) chooses: `"auto"` and
`"headphones"` the HRTF, `"speakers"` panned left and right, `"transaural"`
the HRTF through a crosstalk canceller for two speakers; changing it
mid-game crossfades each sound between the two over 100 ms, with no click.
On 5.1 the Xbox played the same pair of ears' sound from its front and back
pairs of speakers, never the center or the LFE: a sound behind as the
direction mirrored ahead, its power split between the pairs by its direction
(all in the front pair ahead, half and half to the side, all in the back
pair behind, towards half above and below), as recordings of an Xbox's
Dolby Digital output show; so here, the pan in the HRTF's place with
`"speakers"`. The VR mode keeps `vr.hrtf`. The log
says what the host reports the sound plays on as it changes ("audio: the
sound plays on headphones; the world's sounds through the HRTF"):

- macOS: the default output device: its name (External Headphones, AirPods,
  a headset), the built-in output's data source, Bluetooth (headphones
  unless its name says a speaker).
- iOS: the audio session's route (wired or Bluetooth headphones).
- Windows: the default endpoint's form factor (Headphones or Headset).
- Linux: the sound server's default sink (PulseAudio, or PipeWire's pulse
  server, through libpulse loaded at run time): its form factor, its active
  port, or Bluetooth; else ALSA's headphone or headset jack. The Steam
  Deck's 3.5 mm jack is headphones.
- Android: the devices the game's sound is routed to (Android 13 and
  later), or those connected: wired, Bluetooth and USB headsets and
  headphones, hearing aids.

The HRTF costs a few tens of nanoseconds a 3D sound a frame: the mixer's
bench (`tools/harness/tests/test_mixer.py bench 24 16 indoor hrtf`, 24
sounds indoors) takes 4.8% of a Ryzen AI Max+ 395 core through it and 2.2%
panned, as the model before the recorded table did (on an Apple M2 core
that model took 3.6% and 1.9%; a game on Blood Gulch with bots, 2.0% and
1.4%). `test_mixer.py circle out.wav hrtf` (or
`pan`) writes a sound going round the listener, to listen to.

## Sound delay

A sound is heard some time after the game starts it: the game's sound update
in the next frame; the wait for the sound device's next request for frames,
at most `audio.buffer_frames`; the frames queued on the device ahead of that
request's, which SDL's driver keeps (none on the Mac: below); and the
system's own latency after (its output buffer; a MacBook's built-in speakers
add 27 ms of their own processing). The log says the last two as the device
opens ("sound: the device (coreaudio unit) asks for 256 frames at a time at
48000 Hz ...; 0.0 ms queued ahead of them, the system's latency after 35.0
ms"), and `debug.latency_log` times a shot's sound from the step the weapon
fires in (`game/latency_log.c`).

A smaller buffer is heard sooner, but each request has to be answered
sooner too, or the device runs dry: it plays silence, a click or a crackle.
The mixer runs on a thread of the host's that SDL's audio thread hands each
request to (`port/android/host/host_sdl.c`), at the same priority as SDL's
(but on Android; on the Mac a real-time thread, its period the device's
I/O cycle). The mixer never waits for the game's threads: what the game
sets and submits goes to its own side of each voice, and the mixer takes
it over at the start of each mix only if no game thread holds its lock,
else at the next (`src/dsound_sdl.c`, "the hand-off"; `debug.audio_log`
counts the mixes that left it). A game thread the scheduler sets aside
with the lock held used to make the mix wait up to 50 ms, and the device
run dry. The game times each answer against what the device had
queued (`src/dsound_sdl.c`, "the device's timing"), counts a dropout when it
waited longer, and logs it ("sound: the device ran dry ..."). With
`audio.buffer_frames = 0`, the default, the buffer starts at 256 frames (on
Windows the driver's smallest period, or the step nearest 256) and
doubles, up to 2048, each time the device runs dry (not counting the
first 5 seconds after it opens, the game starting up); the device opens
again at the new size, a moment of silence. A number keeps that size.

What the drivers queue (SDL 3.4):

- macOS: the game plays through CoreAudio's own output unit (AUHAL,
  `port/macos/host_audio_output.c`), not SDL's driver, and nothing is
  queued: the device asks for each buffer one I/O buffer
  (`audio.buffer_frames`, this program's own: other programs keep theirs)
  and its safety offset before it plays it, as the log measures ("the
  device asked for each buffer 6.83 to 6.89 ms before it played it ...; its
  I/O buffer and safety offset: 6.88 ms"). It follows the system's default
  output, or `audio.output_device`, as devices come and go or change rate
  (a moment of silence, logged, which does not grow the buffer).
  `HALO_AUDIO_QUEUE=1` plays through SDL's driver instead, an AudioQueue:
  three buffers, or as many pairs as make 15 ms (`SDL_coreaudio.m`, for
  Bluetooth headsets that record and play at once), all but the one asked
  for ahead, and then its own I/O buffer of 512 frames: 26.7 + 10.7 ms at
  256 frames (the least), 29.3 ms queued at 128, 32 ms at 512 and 768,
  42.7 ms at 1024.
- Linux (PipeWire): one buffer ahead, and the graph's cycle (its quantum)
  becomes the buffer, for the other programs on the device too. PulseAudio
  (without PipeWire) targets the buffer in all.
- Windows (WASAPI, shared): the buffer rounded to the steps the system's
  audio engine allows, within the driver's range (IAudioClient3's shared
  mode periods): most drivers allow only 10 ms (480 frames), and 256 gets
  that; a driver that allows less gets its smallest, or the step nearest
  256 (a 48 kHz endpoint's 336 frames, 7 ms, where 512 got 480), and a
  dropout grows it to the 480.

On the Mac, what is left after the I/O buffer is the device's: its
latency, safety offset and stream latency (the MacBook Air M2's speakers:
70 + 74 + 1280 frames, 29.7 ms, most of it the speakers' own processing),
which no program can change. Headphones on the jack, a USB or HDMI device or
AirPods report their own (AirPods over Bluetooth far more).

Bluetooth headphones (AirPods) and controllers, on the Mac and iOS:

- The radio's buffering is the device's latency. The log names the
  connection and gives the time after the buffer as the device opens
  ("sound: CoreAudio's output unit on AirPods Pro (Bluetooth): ... (N ms
  after the buffer)"), and says when it changes ("sound: the system's
  latency is now N ms"). On iOS that is the audio session's output latency
  and I/O buffer.
- Game Mode (macOS 14 on Apple silicon, iOS 18) doubles Bluetooth's rate
  for AirPods and controllers, which Apple says lowers both delays. It turns
  on while a game is fullscreen in the system's own way: the app's
  `Info.plist` has the games category and `LSSupportsGameMode` (and iOS's
  `GCSupportsGameMode`). On the Mac that is the default fullscreen (and
  `display.mode = "borderless"`), which SDL puts in a Space of its own;
  `"fullscreen"` (the display taken) is not, so Game Mode probably stays
  off there (not tested). The menu bar shows a controller while it is on,
  and `log stream --predicate 'process == "gamepolicyd"'` says "Game mode
  status is now on".
- Voice chat's microphone is the only one the game opens, and only in a
  network game whose host has voice on: for all of it with open mic, and
  from the first press with push to talk. On Bluetooth headphones it moves
  them to their headset mode (lower quality, 16 or 24 kHz) until the game
  ends; the log says so as the sound moves with them.
- The dropout counter's slack is the I/O buffer alone, not the device's
  latency, so a Bluetooth device's long latency neither hides a dropout nor
  grows the buffer.

Measured on an Apple M2 MacBook Air (its speakers) and a Ryzen 9 5900X
(PipeWire, a null sink: its device's own latency is not in it), with the
menus' music, Blood Gulch with 15 bots at 120 ticks through the HRTF and in
5.1, and that with the processor kept busy beside it (8 and 24 busy loops):
a shot to its sound (the median of `debug.latency_log`'s), and the
dropouts:

| `audio.buffer_frames` | macOS: queued + system | macOS: shot to sound | Linux: queued | Linux: shot to sound | Dropouts |
|---|---|---|---|---|---|
| 128 | 0 + 32.3 ms | 40 ms | 2.7 ms | 4.4 ms | Linux, busy: 53 (PipeWire counted 160) |
| 256 | 0 + 35.0 ms | 43 ms | 5.3 ms | 8 ms | macOS, busy: once in 3 runs of 4 (it grew to 512) |
| 512 | 0 + 40.3 ms | 52 ms | 10.7 ms | 15 ms | none |
| 768 | | | 16 ms | 26 ms | none |
| 1024 | 0 + 51.0 ms | | 21.3 ms | 31 ms | none |

Through SDL's AudioQueue (`HALO_AUDIO_QUEUE=1`) the Mac had 26.7 + 40.3 ms
at 256 frames and 76 to 79 ms from a shot to its sound; 42.7 + 40.3 ms and
97 ms at 1024, the default before.

256 never ran dry on Linux with the processor busy, nor on the Mac in the
menus, the fights and the map loads; hence the automatic start. With the
Mac's processor kept busy by eight loops, the mixer at times waits 5 to 35
ms for the lock the game's thread shares with it (a thread holding it put
aside for others), which 256 frames (5.3 ms) does not ride out and the
AudioQueue's 26.7 ms mostly did: the buffer grows to 512 once, still 30 ms
sooner than the AudioQueue.

## Field of view

Video Setup's Field of View sets the view's field of view on foot
(`display.fov`, a passenger's seat too); First Person sets the vehicles'
third-person seats' (`display.vehicle_fov`)
and, on its Weapon & Body page, the weapon and hands' (`display.viewmodel_fov`), from 80 to 150
degrees in steps of 5 (the view's, on foot and in vehicles, to 160), and can
hide the weapon (`display.viewmodel_visible`).
DEFAULT, the setting's `0` (the vehicles' `"default"`), keeps the stock
view; the vehicles' MATCH (`"match"`) takes the view on foot's. `config.toml`
takes any angle from 20 to 150, and the view's to 160: above 150 it is drawn
only with PANINI PROJECTION on (150 while it is off; below).

- An angle is across the screen at 16:9. Another shape keeps the same
  angle up and down, as the stock view does.
- `display.fov` applies on foot, and in a seat seen in first person (a
  passenger's, the Shade's turret), where the player still looks from the
  head. In a seat seen in third person (a driver's, a gunner's, a
  passenger's with `display.passenger_third_person`), entering and leaving
  it too, the view takes `display.vehicle_fov`: by default the stock view,
  as the Xbox drew it (a wider following camera shrinks the vehicle and
  pushes everything away rather than showing more around it). Getting in
  or out, or changing between a first-person and a third-person seat,
  while the two differ, the view eases from one to the other in half a
  second (from when the player is in the seat, and from when the player is
  out of it, while the camera flies back to the head), and turns back from
  where it is if the player changes again on the way. Each local player of
  a split screen has their own. Death, cinematics
  and scripted cameras keep their own view.
- The near clip plane comes nearer at a wide view (`game/near_clip.c`). The
  game clips the world at a plane 0.0625 world units ahead of the eye,
  which at the sides of a wide view is nearly beside it: from about 145
  degrees, a wall the player stands against (0.2 units away, the player's
  collision radius) was cut along a line near the screen's side. The plane
  is brought in until its corners, the view's as drawn (split screen's too),
  are 0.2 units from the eye, so nothing that far or farther is clipped at
  any angle. The stock view, and any up to about 138 degrees at 16:9, keep
  the game's plane and are drawn exactly as before.
- The weapon's own near plane (0.0117 units) comes nearer too, where its
  projection is wider than the stock angle (`display.viewmodel_fov`, or
  `display.panini`, which widens it to keep the weapon its size in the
  middle) or `display.viewmodel_offset_z` moves it toward the eye. A
  wider projection brings the weapon's rear, beside the eye, onto the
  screen, and the stock plane cut it there as it bobbed. The plane's
  corners are kept as far from the eye as at the stock angle, and a move
  toward the eye brings the plane as much nearer (to a 64th of it at
  most). At the stock angle and place it is the game's, exactly.
- A scope's zoom levels keep their stock view, as the Xbox's did: the
  player's extra width (or narrowing) fades out as the zoom comes in, so
  each level is the weapon's own angle at any field of view. First Person's
  SCOPED FIELD OF VIEW at SCALED (`display.scale_scoped_fov`) zooms the
  player's view instead, by the same magnification: every view's tangent of
  half its angle up and down is the game's times the player's over the
  stock view's (`port/linux/include/zoom_fov.h`). Only tangents are scaled,
  never angles, so the zoom magnifies the middle of the screen exactly as
  much as the Xbox's at any field of view; the view's shape (16:9, 4:3,
  ultrawide, split screen) keeps its angle up and down, so the same scale
  holds across it. With PANINI PROJECTION the tangents are the rectilinear
  view's it is fitted to; a zoomed view is narrow enough that the
  projection draws it nearly unchanged.
- The reticles scale with the view, so that they stay on the aim: each
  frame's reticle is scaled from that frame's view, so it grows or shrinks
  with the view as you get in and out and never shows another size. In a
  scope's zoom the weapon's reticle is one of the scope's pieces, drawn at
  the scope's scale with its picture, its range and target marks and the
  pieces drawn only zoomed (the sniper rifle's lines), so that they meet as
  on the Xbox: at a wider view it grows back to its stock size as the zoom
  comes in (#738). With SCOPED FIELD OF VIEW at SCALED
  (`display.scale_scoped_fov`), which keeps the wider view zoomed, it
  keeps its unzoomed size instead (#594).
- By default the weapon keeps its stock view when the world is wider:
  arms and a gun right against the camera stretch at a wide angle.

WEAPON HORIZONTAL, VERTICAL and DEPTH (`display.viewmodel_offset_x`, `_y`
and `_z`) move the weapon and hands right, up and away from the view, in
centimeters (a world unit is ten feet, 304.8 cm), the same for every weapon,
as Halo Infinite's weapon offset does: the sliders go from -20 to 20 in steps
of 0.5, and any value between can be typed. The move is along the
view's own axes, after the weapon is posed and interpolated, so right is
right on the screen at any field of view and weapon field of view, and the
weapon's markers move with it: its muzzle flash, shell casings and lights,
the flashlight, and the arm shields' flare (on the hands' model). A scope's
zoom does not draw the weapon, so it is unchanged. The VR mode keeps the
weapon in the controllers' hands, without the offset.

A value does the same on the screen at any weapon field of view:

- A point of the weapon is drawn at its distance across the view over its
  distance ahead, divided by the tangent of half the angle. A wider weapon
  field of view (`display.viewmodel_fov`) draws the weapon as the stock
  angle does, shrunk toward the screen's middle by the ratio of the two
  tangents (at 150 about 4.7 times; the stock angle, the unit's, is about
  77 across at 16:9). The world's field of view (`display.fov`) does not:
  by default the weapon keeps its stock angle, and Panini (`display.panini`)
  widens the weapon's projection by its center zoom, which draws it back at
  its own size.
- So WEAPON HORIZONTAL and VERTICAL are multiplied by that ratio: they move
  the weapon as far across the screen as at the stock angle, and a weapon
  shrunk by a wide angle can be put back where the stock one is drawn with
  values in the sliders' range (at 150 it would otherwise take more than a
  meter). The ratio is fixed for the weapon field of view: the unit's
  unzoomed angle, not the zoom's transition. At DEFAULT it is 1.
- WEAPON DEPTH is not: a move closer enlarges each point by its distance
  ahead over its distance after the move, at any angle, so it already does
  the same on the screen. What it cannot do is give back the size a wide
  weapon field of view takes away. That needs every point brought in to
  the same part of its distance, which no move does: the right hand is
  about 20 cm ahead of the eye and the gun's body 35 cm, so at 150 the gun
  would have to come within 8 cm and the hand pass behind the eye (110
  would take about 16 cm, at the near plane's edge for the hand). The
  weapon's size is the weapon field of view's to set; DEPTH goes as close
  as the hand allows, -20.

PANINI PROJECTION (`display.panini`, its strength d; Off by default) draws
the 3D view through the Panini projection (Sharpless et al., 2010), which
keeps what is at the sides of a wide view from stretching: at 1, a thing on
the horizon keeps its true shape anywhere across. Vertical lines stay
vertical. The view still sees exactly as far to the sides as the field of
view says (the screen's sides are the flat view's sides), so its middle is
drawn larger: 1.5 times at 120 degrees and strength 1, 2.4 times at 150.
PANINI VERTICAL (`display.panini_vertical`, s, 0 by default) straightens
the lines across above and below the middle (floors, ceilings; at strength 1
they are straight at 0.5), stretching the sides taller. 1 and 0 are the
settings to start from: the shapes at the sides true, the middle no larger
than that needs.

- The game draws the view as ever, rectilinear at the field of view chosen,
  and a pass after the anti-aliasing draws it again through the projection
  (port/linux/include/panini_projection.h has the arithmetic): at those
  settings the flat view covers the whole screen through it, so nothing
  wider is drawn. The pass samples each pixel over the pixels it covers, so
  the sides, drawn smaller, do not shimmer.
- With multisampling (`msaa2x` or `msaa4x`) the pass reads the view's
  pixels resolved and draws into the screen's samples, every sample of a
  pixel given its value, and the HUD is multisampled over it as ever
  (`xgpu_vulkan_post_panini`, `xgpu_metal_post_panini`). The screen stays
  multisampled through the frame: the backends change a target's samples
  only between frames, making its samples again, empty
  (`tools/test_screen_passes_samples.py`).
- So that the middle keeps its sharpness, the screen is supersampled (as
  `display.supersampling` does) by the middle's magnification at the widest
  of `display.fov`'s and `display.vehicle_fov`'s views, at most twice each
  way (or by `display.supersampling`, where that is more): at 150 degrees
  the middle is drawn from 2 pixels for its 2.4. Not on Android, nor with
  Metal (macOS, iOS), which draw only the supersampling the player chooses
  (macOS's `display.supersampling`): there the middle is drawn from the
  pixels the view has, a little softer.
- With the projection on, the view's field of view goes to 160 (above 150
  it is drawn at 150 while the projection is off). A rectilinear view never
  reaches 180 degrees: as it nears it, the flat view the pass draws from
  widens without bound (its tangent grows as 1 / cos of half the angle), so
  the middle is drawn from ever fewer pixels: 2 for its 2.4 at 150, 2 for
  3.4 at 160, 2 for 6.2 at 170, 2 for 12 at 175 (strength 1, 16:9). 160 is
  the widest whose middle keeps over half its sharpness at the most
  supersampling; wider would need the view drawn as several narrower views
  and joined, three times the drawing.
- A model's level of detail is chosen by its size on the screen: the view's
  middle is drawn larger by the projection, so a model is chosen as large as
  it is drawn there, not as the flat view has it.
- The HUD and the menus are not curved. What the HUD places over the world
  is placed through the projection: the teammates' marks and the players'
  names, the waypoints (an arrow off the screen points where the waypoint
  left it), the passenger view's reticle. The reticle at the middle is
  scaled by the middle's magnification, so that it covers the angle it
  did; the middle does not move, so the shots go where the reticle is. The
  first-person weapon's view is widened by as much, so that it is drawn its
  own size at the middle (toward the corners the projection draws it
  smaller, as it draws everything there). What is drawn into the view (the
  lens flares, the effects) is carried with it.
- Split screen's windows each have their own projection, about their own
  middle. Not the VR build's: the headset's eyes need the true perspective.
- Off, nothing of it runs: the frame is drawn as before.

LOWERED RETICLE (`display.lowered_reticle`, off by default) draws the
reticle below the middle of the view, as Halo 2 and Halo 3 do; RETICLE
LOWERED BY (`display.lowered_reticle_amount`) says how far, in percent of
the view's height (10 by default; Halo 2's is about 9, Halo 3's about 11).

- The aim is the game's own. The view turns, not the aim: it looks above
  the aim by the angle that puts the aim on the reticle, at the field of
  view it is drawn at (`display.fov`, `display.vehicle_fov`), so what is
  under the reticle is what the shots hit. The player's facing, the unit's
  aim, the shots, aim assist and its magnetism, the flashlight and what the
  network sends are as without it (`game/lowered_reticle.c`, called as
  `main.c`'s `set_window_camera_values` sets the view from the observer,
  which stays as it was).
- The HUD draws the reticle where the aim lands on the screen, found by
  projecting the aim through the view as drawn (`lowered_reticle_screen_offset`):
  its pieces and the warnings drawn with it, scaled with the field of view
  about that point. The scopes' pictures stay in the middle. With
  `display.panini` the screen shows, at the reticle's point, the direction
  the projection's inverse gives (`panini_projection.h`), and the view is
  turned by that, so the reticle keeps its place on the screen. The Warthog's
  and Scorpion's passenger view behind the vehicle
  (`display.passenger_third_person`) projects its shot through the turned
  view already.
- It applies to the player's own aim: on foot and in a seat, first or third
  person, getting in and out too. Death, cinematics, scripted cameras and
  the director's other views are drawn as they were. In third person the
  view behind the vehicle turns about its own place, so the vehicle sits
  lower on the screen.
- A scope's zoom brings the reticle back to the middle as it zooms in, along
  the zoom's own transition, as Halo 2 and 3 do: the scope's picture is
  drawn about the middle. A view narrowed without a scope (a vehicle's
  zoom) comes back by a 2x zoom.
- The first-person weapon is posed along the aim, not the view: it sits
  lower and points at the reticle, and its muzzle flash, shell casings and
  lights go with it. WEAPON HORIZONTAL, VERTICAL and DEPTH move it along the
  aim's right, up and forward, which are the view's when the reticle is in
  the middle (`lowered_reticle_aim_camera`, the frame a weapon's own place
  or turn would start from).
- Off, nothing is drawn or computed differently. On, only this machine's
  view changes: in a network game the aim travels as it always does. The VR
  mode's view is the head's, and its reticle where the controller points.

HEADSHOT INDICATOR (`display.headshot_indicator`, off by default) draws a
red dot in the middle of the pistol's and the sniper rifle's reticle when
the shot would hit the target's head, as later Halo games
show it (`game/headshot_indicator.c`).

- It reads the game's own aim and changes none of it: the shot's ray as the
  weapon would fire it now (`weapon_get_projectile_ray`, before its error),
  tested as a projectile's (`collision_test_vector`), must first hit the
  aim assist's target, on a material its collision model marks
  as the head, which is what makes a hit a headshot (`damage.c`). Aim
  assist and the shots are as without it, and a client has all of this
  already, so it works the same in a network game.
- The ray is bent by the game's autoaim as the shot would be: fully while the
  reticle is red (the target within half the weapon's autoaim angle and
  distance), less toward the edge of that range, and not at all beyond it,
  where only the magnetism (the stick's slowdown, which bends no shot)
  reaches. So the dot shows for a head the shot would hit anywhere a target
  is found, red reticle or not, and never for a shot bent to the body.
- In a network game it shows only where the host allows it
  (`network.allow_headshot_indicator`, off by default, First Person's ALLOW
  HEADSHOT DOT), as vehicle hijacking is off unless the host turns it on:
  an OpenH1 game's record carries the rule to its OpenH1 clients, read in
  the lobby (`_network_game_no_headshot_indicator_bit`, OpenH1 protocol
  version 37). A Legacy host (Halo PC's, OpenCE's) cannot allow it, so its
  clients show none.
- Only the stock pistol and sniper rifle: the other weapons' damage cannot
  make headshots, or they spread or explode. A map's own weapons and
  reticles (a weapon, its shot, its damage, its HUD or its reticles'
  bitmaps not the stock maps', a Custom Edition map's bitmaps not from the
  stock resource maps) have none, found by a fingerprint as the map loads.
- Only with the high-res HUD (`display.high_res_hud`; the row is dimmed
  without it): the dot is part of the reticle's texture, as the sniper
  rifle's own is, so it is placed and scaled as the reticle is (lowered, as
  a passenger, through a zoom, in split screen). The reticle's middle item
  is drawn from a placeholder for which the texture cache draws a copy of
  its high-res texture: while the shot would be a headshot, the copy with
  the dot (`port/assets/hud/hud_reticles__0__dot.png` and
  `sniper__hud_reticles_scope__0__dot.png`, the same dot on both);
  otherwise the pistol's own texture and the sniper rifle's copy without
  its dot (`sniper__hud_reticles_scope__0__dotless.png`). The copies are
  made by `tools/hud_assets.py`. Off, the reticles are drawn as they are.
- Each player's setting in split screen is their own.

LEGS (`display.first_person_legs`) draws your own body in first person,
but its head and arms, so you see your chest's armour, your belly and your
legs when you look down, walking,
running, strafing, crouching and jumping: it is the body others see, posed
as they see it, but for the heading of its lower body, which is yours alone
(below). These rules place it, the same whatever the view's pitch, so it
neither shakes nor flickers:

- Its lower body has a heading of its own, turned about the eye. Standing,
  it stays planted while you turn the view within 60 degrees of it, so your
  feet stay where they stand, and past that it turns after the view, quickly
  and smoothly. Walking, it faces the way you walk: at an angle it turns
  toward it (as far as halfway to sideways) and walks forward or backward,
  never facing behind you, and straight sideways it sidesteps. Where the
  game plays another walk than the one that heading walks (a sideways walk
  at an angle), the legs are drawn walking theirs, so the feet stay where
  they step. It turns by each frame's time, alike at any frame rate and
  tick rate. Nothing of the game changes: others see the body as they always
  did, and nothing of it is sent.
- The eye is over the front of the body's helmet (about 24 cm before the
  hips' joint, from the body's model), where a Spartan's eyes are, behind
  the visor. The heading is level, so the feet stay put on the ground
  however you tilt the view.
- Its head and arms (yours are the weapon's) are folded away into the top
  of its neck and its shoulders, closing them; the chest is drawn.
- Its upper body leans back about its waist, to 26 degrees back from
  upright whatever the animation's lean (a run leans it 30 degrees
  forward): the game's eye is low in the helmet, as high as the top of the
  chest's armour, and looking down would show the collar under the eye. A
  person's eyes are high over their collar; looking down you see the front
  of your chest, your belly and your legs.
- While it is drawn, the near edge of the view is brought in to about 6 cm
  from the eye at its corners (the game's is 19 cm ahead), so it cuts
  nothing of the chest, at any field of view.
- Where the eye comes down into the body (a crouch jump: the eye drops to
  crouching height while the body keeps its airborne pose, its hips at the
  eye), the body is lowered until its head is as far below the eye as on
  the ground. Standing and crouching on the ground it is never lowered.

It is drawn with the world's camera, so it keeps its place and size at any
field of view, and it casts its whole body's shadow, placed as the legs
are, so the legs stand on their own shadow. Hit boxes, markers and
everything the game does with the body are unchanged. In the VR mode the
body stands under the real head (VR, "Your body").

Only this machine's view changes. Nothing the machines send each other
changes, so players with different settings play together.

## Draw distance

First Person's DRAW DISTANCE (`display.draw_distance`) moves the far clip
plane, past which nothing of the world is drawn: the game's own is 1024
world units (about 3 km), which every stock map fits in; a large custom
map can need more. It goes to 10000, as ChupathingyCE's Far Clip does
(`port/linux/game/far_clip.c`).

- The projection's far plane, the portals the structure's visibility
  walks, and the objects and surfaces culled against the view all follow
  it. It is drawing alone: nothing a tick reads sees the render camera, so
  the game plays the same at any distance, and the network is unchanged.
- A fog that reaches full density nearer still ends the view where it
  does (the far plane is brought in to it, as the game always did); with no
  fog nothing changes but how far the world goes. The teammates' marks fade
  with distance as before (over the game's own 1024).
- The depth buffer is reversed, in 32-bit floats (Vulkan and Metal), so a
  farther far plane costs nothing near the camera, and surfaces far away
  stay apart: at 10000 units the depth's step is a few millimetres.
- A far clip a script or the console sets (`rasterizer_far_clip_distance`)
  nearer than 1024 is kept, as a cinematic means it; otherwise the farther
  of the two is drawn.

## System link

The Xbox game lets 16 players on 4 machines play a system link game. This
port lets up to 128 players on up to 128 machines play. Each machine can
have up to 4 players (split screen).

- `include/halo_port_limits.h` sets the limits.
- `include/halo_port_capacity.h` sets the memory for the limits. The game
  state is 16 MB at `0x81A00000` (3.3 MB on the Xbox). The pools of objects,
  effects, particles, contrails, lights and sounds are also larger.

Obey these rules:

- All the machines in a game must use a build with the same limits.
- The port uses protocol version 2. It does not see the Xbox game or older
  builds of the port. They do not see the port.

These are the differences from the Xbox:

- The host waits up to 60 seconds (15 seconds on the Xbox) for the other
  machines to load the map.
- If a machine does not read the messages of the host for two seconds, the
  host removes it from the game.
- The saved games contain all the game state. Thus a saved game is 16 MB.
  Saved games from older builds of the port do not operate.
- In campaign and in games of up to 16 players, the game removes garbage
  (bodies, dropped weapons) as on the Xbox. In larger games, it keeps more
  garbage, in proportion to the players.
- The lobby shows the local machine and the first three remote machines.
  The other machines are also in the game.
- In free-for-all games, each player is a team.

Linux, Windows and Android machines can play in the same game. Each machine
simulates the players from the same inputs, and the host does not correct
all of the game. Thus each machine must calculate the same floating-point
results, and all the ports:

- Compile without fused multiply-add (`-ffp-contract=off`).
- Use the math functions of musl (`port/include/halo_math.h`,
  `port/third_party/musl-math`), not the math functions of the system.

### Play on one computer

More than one copy of the game can play on one computer. Each copy must
have a different loopback address. A copy with an address gets no
broadcasts. Thus each copy must send its broadcasts to the other copies.

For a host and two clients, enter these commands in three terminals:

```sh
HALO_NET_ADDRESS=127.0.0.200 HALO_NET_BROADCAST=127.0.0.201,127.0.0.202 build/linux_x86_64/halo
HALO_NET_ADDRESS=127.0.0.201 HALO_NET_BROADCAST=127.0.0.200 build/linux_x86_64/halo
HALO_NET_ADDRESS=127.0.0.202 HALO_NET_BROADCAST=127.0.0.200 build/linux_x86_64/halo
```

Do not give 127.0.0.1 to a copy. Each copy gets to its own address through
127.0.0.1. Linux and Windows send all of 127.0.0.0/8 to the loopback
interface. A copy at 127.0.0.1 hosts for this computer alone: internet play
never offers its game (no invite link, its lobby says Local network), so
friends and parties cannot join it.

Two games side by side (two tests at once, say) need ports of their own:
`network.port` (`HALO_NET_PORT`) moves a game's port from 5150 (the
clients' from 5151) to another and the next. Give the host and its clients
the same port, for internet play too: a friend's or party's join finds the
host's game by searching on its own port, through the tunnel. A Mac's loopback interface has 127.0.0.1 alone, so there the
port keeps two hosts apart. The map sharing port (5153) does not move:
turn `network.map_share` off in such tests.

### Test with many machines

`tools/system_link_bots.py` adds simple machines to a game. Each machine has
one player. The machines obey the system link protocol, but they do not
calculate the game or move their players.

1. Start a game on the host.
2. Enter `python tools/system_link_bots.py --host 127.0.0.200 --machines 127 --start`.

Each machine uses its own loopback address, from 127.0.0.2. The option
`--start` starts the game when all the machines are in the lobby. If the
host has no `network.address`, do not give `--host`. For a host with
another `network.port`, give `--port` the same port.

## Internet play

Machines with an invite link can play system link on the internet. This
project has no server.

When a copy of the game starts to host a system link game, it makes an
invite link: `openh1://join/<64 hexadecimal digits>`. The game writes the link
to the standard error and puts it on the clipboard. The links of older
versions of the game (44 digits) do not operate. The game writes a message
when it gets one.

To join a game, do one of these steps:

- Open the link. The game is the handler of `openh1://` links: at each
  start it registers the scheme (a desktop entry on Linux, the registry on
  Windows). `halo://` is OpenCE's scheme, which older versions of OpenH1
  registered too: the game removes a `halo://` registration that runs its
  own executable, and leaves OpenCE's. The game still takes the `halo://`
  links of older versions, from any of these steps. If the game
  already operates, the new copy gives the link to it and stops. A key in a
  file that only the user can read (`halo-ce-universal.key` in
  `$XDG_RUNTIME_DIR`, else `~/.halo-ce-universal.key`; on Windows in
  `%LOCALAPPDATA%`) encrypts the link, so the programs of other users cannot
  read it. On macOS and iOS the system gives the link to the app, running
  or started by it (`port/macos/host_links.c`).
- Copy the link (or the 64 digits) and go to the game.
- Enter `halo <link>`.
- Accept a Discord invite, or ask to join in Discord. Refer to "Discord".
- Open the join page's address (`https://openh1.com/join/#join=<64
  digits>`): refer to "Invites from anywhere".

The game also takes a web address with an invite
(`https://openh1.com/?join=<64 digits>`, or the join page's
`https://openh1.com/join/#join=<64 digits>`), as a link.

When the machines connect, the game of the host shows in Multiplayer,
System Link. Join the game as on a local network. System link on a local
network does not need an invite.

### Parties

Friends can group up before a game and go from game to game together
(`src/p2p_party.c`; the menus' side is `game/party_menu.inc`):

- Multiplayer > PLAY ONLINE > PARTY opens the Party screen. MAKE PARTY makes a party
  of up to 16 players, you its leader, and puts its link on the clipboard:
  `openh1://party/<32 hexadecimal digits>`. COPY INVITE copies an invite to
  paste in any chat (refer to "Invites from anywhere").
  Friends join it as they join an invite: they open the link, copy it and
  go to the game, use JOIN BY LINK, or PASTE LINK on the Party screen. The
  Party screen lists the members, marks the leader, and says where each
  one is.
- When the leader hosts an internet game, or joins one (by a link or from
  the Server Browser), every member joins it too: the Party screen opens
  over the main menu or Multiplayer, and joins the game. A member who
  cannot join (the game is full, a different version of OpenH1, a Legacy
  game that this version cannot join, a host that cannot be reached, or a
  LAN game) sees why in plain words ("Couldn't join your leader's game: the
  game is full."), and stays in the party; the leader sees it too. JOIN
  LEADER tries again. A member in another game joins when it goes back to
  the menus.
- In the Server Browser, the leader sees whether a game has room for the
  whole party: "Room for your party (4)", or the players dimmed and "No room
  for your party of 4". When the leader joins an OpenH1 game, its host holds
  a slot for each member for 20 seconds while they follow, so that no one
  else takes them and splits the party; in a team game it puts the party on
  one team when that team has room. A Legacy game's host, or an older
  OpenH1's, holds nothing: the browser says "Room for your party (4), but
  places aren't held", and the members join as they can.
- After a game the party is where it was. When the host leaves, the party
  is in the menus again, and the leader takes it to the next game.
- LEAVE PARTY leaves; the leader's party passes to the next member (also
  when the leader quits, or is not heard for 12 seconds). The leader can
  END PARTY for everyone.
- In an OpenH1 network game, right-click on the scores to pick a player:
  **Invite to party** invites them to your party (one is made if you have
  none), and **Join their party**, when they are in one, asks them to let
  you in. The player sees "Keyes invites you to their party" (or "Keyes wants
  to join your party") at the top of the screen for 30 seconds; J
  (`controls.party_accept`) or a controller's D-pad Down accepts, the same
  as opening the party's link, and doing nothing lets it go. The picked
  player's menu has Accept too. OpenCE players, bots, and players of an
  older OpenH1 are not offered these, and nothing is sent to their
  machines. Invites from a player you muted are not shown.

A party's messages go through the signalling brokers, encrypted with a key
from its link and signed by each member, on a topic of their own: OpenCE and
older versions of OpenH1 never see them, and a game without a party is as
before. Voice chat in a party is not done yet (the game's voice chat goes
through the host of a game).

### Matchmaking

Matchmaking (`game/matchmaking.c`) finds a game for you and your party by
playlist, with no server of its own: it uses the server browser's public
games and the party's brokers. Its one way in is PRO 2V2's FIND GAME (below):
the Matchmaking screen of every playlist is gone, and the server browser is
the way to every other game. Its playlists stay, by their numbers, for the
games they list (`debug.matchmaking` searches any of them, for a test).

- The playlists: TEAM SLAYER (4 against 4), SLAYER (everyone for
  themselves, 8 at most, parties of 2), CAPTURE THE FLAG (4 against 4), SWAT,
  BIG TEAM BATTLE (8 against 8 on Blood Gulch, Sidewinder and Boarding
  Action), and PRO 2V2 CRISPY and PRO 2V2 CLASSIC (the main menu's PRO 2V2,
  below). Each has its gametypes, maps, players and the biggest party it
  takes; PRO 2V2's have a tick rate too (120, both). A game is listed by its playlist's
  number, so a new playlist is added after the others: an older build of the
  same version does not show it, and passes over its games.
- Your party's leader searches for everyone; a member sees that its leader
  searches. The panel shows the time searched, the games found and what the
  search is doing; CANCEL (X) stops it. The search goes on whatever screen
  is shown.
- The search takes an OpenH1 game hosted for the playlist with room for the
  whole party, the nearest first (then the fullest), and joins it; the party
  follows, its slots held by the host (refer to "Parties"). A game it cannot
  reach or join is passed over.
- When none fits for 20 to 35 seconds, the party hosts one: the member with
  the best connection (one whose network is not strict, when the leader's
  is) leads and hosts, and the others follow. The game is public, named
  after the playlist, on one of its maps with its gametype. Others searching
  the playlist find it. It starts by itself 3 seconds after it is full, or
  after 90 seconds: with bots filling it in playlists of a gametype the bots
  play (all but Race), else with the
  players it has (2 at least). Its bots are on both teams, evening them
  with the players, whatever the host's `bots.teams`.
- It never joins a Legacy game, nor an OpenH1 game of another version. OpenCE
  players can join a game it hosts, as any OpenH1 game, but for PRO 2V2's.
- Without internet play on (`network.online`, `network.public_lobby`), or
  without any of a playlist's maps in the maps folder, a playlist cannot be
  searched, and the panel says why (INTERNET PLAY IS OFF, NO MULTIPLAYER
  MAPS) as soon as its kind is chosen.

### PRO 2V2

The main menu's PRO 2V2 is matchmaking's two against two (until now named 2V2). It asks which kind,
CLASSIC or CRISPY (in Multiplayer's look, a row for each;
`game/matchmaking_menu.inc`),
and A on one opens that kind's **PRO 2V2 browser** (`game/doubles_browser.inc`):

- **Its games**: the server browser itself, kept to the kind's games: the
  OpenH1 games listed for the kind's playlist at its tick rate (120), players'
  and dedicated servers' alike (a server that lists the playlist), never the
  other kind's nor a Legacy game. Its columns, groups (OpenH1 Dedicated
  Servers, Hosted Servers), sorting, searches, pings and stars are the
  server browser's, and so is joining: A on a game joins it, your party
  following you. The line under the title says the kind and its rules
  (CLASSIC · 120 TICK · INSTANT AIM OFF, CRISPY · 120 TICK · INSTANT AIM ON).
- **HOST GAME** hosts the kind's game at once, as matchmaking hosts one: its
  tick rate, Pro Doubles, one of its maps, listed for its playlist so that
  others see it, OpenCE's players kept out, Classic's Instant Aim, bots
  filling the empty places evenly once it has waited 90 seconds.
- **FIND GAME** is matchmaking's search of the kind, as PRO 2V2 did before: a
  game with room for you (and your party: a party of two is one team; the
  party's leader searches), else one hosted that others find. CANCEL
  SEARCH stops it; the panel says what it is doing.
- **The panel** shows the game chosen, as the server browser's does, and
  under it your friends online, those in a 2v2 of this kind first, marked IN
  PRO 2V2 (their presence says "OpenH1 120 Tick · Classic · Pro Doubles on
  ..." in a Classic game, "OpenH1 120 Tick · Pro Doubles on ..." in a Crispy
  one). A
  friend's A joins them, as the Friends screen's JOIN does, or invites them
  to your party. Down from HOST GAME and FIND GAME reaches them. The footer
  names what the friend chosen offers, as the Friends screen does: A JOIN,
  with X INVITE beside it, for a friend you can join (in the menus too: JOIN
  then joins or makes their party); A INVITE for one you can only invite;
  neither offline. REFRESH and SORT give their places while a friend is
  chosen.
- With none of the kind's games, the list says so ("No Pro 2v2 Classic games
  right now", "No Pro 2v2 Crispy games right now") and HOST GAME has the focus. Offline, or without the kind's
  maps, it says why, and HOST GAME and FIND GAME say it again.

- **CLASSIC** is an OpenH1 game at 120 ticks (OpenH1 120 Tick), with INSTANT
  AIM off for every player, so you lead your shots: each machine draws its player's view as with
  `display.direct_camera = false`, the view turning on the game's ticks as
  the original's did, whatever the player's own setting. It is the host's
  word in the game record (`_network_game_no_direct_camera_bit`), so every
  machine of the game has it; the setting itself is not changed, and is the
  player's again after the game. Settings' INSTANT AIM row shows OFF, dimmed,
  during such a game, and its help says why.
- **CRISPY** (LOWEST LATENCY before) is an OpenH1 game at 120 ticks (OpenH1
  120 Tick), each player's INSTANT AIM their own (on by default): the modern
  shooter's aim. (Until OpenH1 protocol version 27 Classic was at 30 ticks,
  the Xbox's rate: a build before it does not see these games, nor these
  builds its.)
- **The Pro 2v2 rules**, both kinds', whatever the host's or a player's own
  settings, which stay as they are and are theirs again after the game:
  - The shields' effects are the stock game's: no overshield flare, no glow
    or light show (the host's `network.shield_effects` taken as `"stock"`,
    sent to every player as it always is).
  - The dynamic lights are the classic ones on every machine
    (`display.dynamic_lights` drawn as `"classic"`: no plasma, muzzle or
    explosion light on the walls), and the map is prepared so. Per-pixel
    lighting, the characters' own smooth shading, is left as each player
    has it: it shows nothing more.
  - No mouse aim assist (the host's `network.block_mouse_aim_assist` taken
    as on); a controller's aim assist is as always.
  - The field of view at most 110 (`display.fov` and a seat's, in their
    degrees across 16:9): the vertical angle a 16:9 view has at 110, which
    every shape of window keeps, as the setting always does (about 94
    degrees across at 4:3, 104 at 16:10, 124 at 21:9).
  - Weapons picked up by holding the action button, the Xbox's way, in both
    kinds (the host's `game.auto_pickup` taken as off): one way for every
    Pro game, and the one competitive play used.
  - The players collide (as every multiplayer game's always do: only
    co-op's PLAYER COLLISIONS lets them pass through each other).
  - No mods that replace sounds, bitmaps or models: a player whose game
    plays one is refused as they join, told "Pro 2v2 doesn't allow mods that
    change what you see or hear: ...", and the host's log says why. Mods of
    text alone (a translation) are allowed. What a player's game says of
    its mods is all a host knows of them: a game that says less than it
    plays is not caught.
  - No teammates' feeds (the Spartan link's, to come: it asks
    `network_standard_teammate_feeds_allowed`); pings and spectating on
    death stay. A hit sounds switch, when there is one, is the host's to
    turn off in the same way.
  Settings' rows these hold (DYNAMIC LIGHTS, SHIELD GLOW, GLOW INTENSITY,
  OVERSHIELD, MOUSE AIM ASSIST, and Classic's INSTANT AIM) show the value the
  game plays at, dimmed, during such a game, and their notes say why; FIELD
  OF VIEW's note says it is capped.
- Only Classic's aim differs. Both play Pro
  Doubles on the same maps: Chill Out, Hang 'Em High, Prisoner, Damnation
  and Derelict, the Team Slayer maps of the competitive 2v2 rules below, all
  stock multiplayer maps. Pro Doubles (`pro_doubles` for
  `debug.network_test` and a dedicated server's gametype; `game/game_modes.c`)
  is Team Slayer as competitive Halo 1 2v2 was played, from a 2v2 tournament's
  published rules for the original game ("2v2 Rules Halo 1 Original"): to 50
  kills, a respawn of 5 seconds and a suicide penalty of 5, infinite lives,
  100% health, shields on, the normal weapons, generic starting equipment,
  other players not on the radar, no objective indicator, friends'
  indicators on, no death bonus, kill penalty, kill in order, odd man out or
  respawn growth. What the rules leave unsaid is Team Slayer's: friendly fire
  on, no time limit.
- A kind only ever meets its own: each is a playlist of its own, listed by
  its number, and its search takes only a game listed for that number at
  its rate (a Classic search never a Crispy game, nor the other way, though
  both are at 120). The machine that hosts one hosts it at the kind's rate whatever its
  `network.game_mode` and `network.sim_rate` say, closed to OpenCE's players
  (Host Controls cannot open it to them), and the next game it hosts is its
  settings' again.
- PRO 2V2 cannot be searched or hosted without internet play, or without any of
  its maps: the browser says why.

### Friends

Multiplayer > PLAY ONLINE > FRIENDS keeps lasting friends for each player
profile (`src/p2p_friends.c`; the screen is `game/friends_menu.inc`), with
no server of its own: their messages go through the same signalling brokers
as invites and parties, sealed and signed, on topics only the players
concerned can work out.

- Each profile has a key of its own, made the first time and kept in
  `friends.txt` in the profile's folder (keep it to yourself: it is the
  profile's identity to its friends). Its **friend code** is a hash of the key,
  12 letters and digits in groups of four, `K7QM-2XPA-9DTR`. Its last character
  is a check: a mistyped character, or two swapped, is caught. Lower case, I or
  L for 1, O for 0 and the dashes are all taken.
- The first row is your code: COPY CODE puts it on the clipboard, and ADD BY
  CODE sends a friend request to a code typed (a code on the clipboard is
  filled in). The other player sees the request (and a toast); ACCEPT makes
  you friends, IGNORE turns it down for good (they can't send it again, until
  you add them). Two players who ask each other are friends at once. A
  request is sent again each start and every 5 minutes until it is answered
  or cancelled, so the other player need not be online.
- The list shows your friends online first (where they are: the menus, a
  party, hosting or playing a game, and which), then the requests, the
  friends offline, the requests you sent, your recent players and the codes
  you blocked. A toast says when a friend comes online, sends a request, or
  accepts yours.
- **JOIN** joins a friend's party, or, out of one, makes a party with them as
  its leader (the same spare party Discord's Ask to Join uses); the party
  then follows them into their games, as any party does. **INVITE** sends a
  friend your party's link (a party is made if you have none): they see "Keyes
  invites you to their party" with J or D-pad Down to join (Esc or D-pad Up:
  not now), as a Discord friend's ask; on a touchscreen they join from the
  Friends screen.
- **REMOVE** and **BLOCK** (each pressed twice) end a friendship on both sides.
  A blocked code's requests and invites are let go; UNBLOCK lets them in
  again.
- **Online status**: each game shares where it is with its friends only, on a
  topic and key that only they hold (a new key is made when you remove or
  block a friend, so they can no longer read it), once a minute and when it
  changes. APPEAR OFFLINE (or `friends.share_status = false`) publishes
  nothing: friends see you offline at once, and you still see them.
- **Recent players**: the last 50 players of your network games, with when and
  in what game. In an OpenH1 game each machine tells the host its player's
  friend code, which the host tells the other OpenH1 players: ADD FRIEND
  works on them here, and the scoreboard's player menu (right-click on the
  scores) has **Add friend**. OpenCE players, players of older builds and
  every player of a Legacy game have no code: they are listed, and can't be
  added.
- Internet play (`network.online`) must be on. With it, the game keeps its
  connection to the brokers while a profile has a code.

### Text chat

Network games have a text chat, as the PC version had. Press T
(`controls.chat`) to type a line, or Y (`controls.team_chat`) to type one
to your team (in a game without teams, to all the players). While you type,
Tab changes who the line is to, in turn: all the players, your team, or your
vehicle (the players riding in the vehicle you ride in, whatever the map's
vehicles are, Custom Edition maps' too; on foot, only you see it). Enter
sends the line, Escape cancels it. While you type, your player does not
move.

T starts the line to whoever you chose last, with Y or Tab (or a
controller's buttons, below), in this game or an earlier one; all the
players at first (`network.chat_channels`, which keeps each split-screen
player's). Where that does not apply, it starts to the next that does: a
team in a game without teams to all the players, a vehicle on foot to your
team (or, without teams, all the players), and what you chose is kept for
the next game.

With a controller, D-pad Up opens an on-screen keyboard at the bottom right
(on Android, at the bottom in the middle) for a line to whoever you chose
last, as T does (the team chat and vehicle chat buttons, when you give them
buttons, open it to the team and the vehicle):
the left stick (or D-pad Left and Right) moves between the keys, A types
the key, X deletes, Y switches capitals, D-pad Up and Down change who the
line is to (all the players, your team, your vehicle), Start sends the
line, and B closes the keyboard (the button that closed it does nothing in
the game until you let it go). Its last row has Aa (capitals), #+= (the
symbols), space, DEL and SEND. On a touchscreen (Android, iOS), the touch
controls' D-pad Up opens it, a tap on a key
types it, and a tap anywhere else closes it: the touch controls hide while
it is up. While the keyboard is up the controller and the touch controls
move nothing in the game. The face buttons are the same places on
other controllers (on a PlayStation controller: Cross types, Square
deletes, Triangle switches capitals, Circle closes).

The lines show above the motion sensor, in a column a little over half the
screen wide: a long line wraps onto the next rows, and the line you type
shows its end when it is wider. The player's name is in the colour of
their team (blue in a game without teams), the text in a pale blue, and the
host's notices in a pale gold; WHITE in CHAT TEXT in Settings > Network
Setup > Multiplayer HUD (`display.chat_style`) draws them all white, as
Custom Edition does. A line to the
team says "(team)" after the name, one to the vehicle "(vehicle)". The
lines go after ten seconds; while you type, the last six rows show. Where
the touch controls are (Android, iOS), the lines go at the top left, the newest highest. In split screen,
each player's view shows the lines that player hears, and the first player
types. No line shows, and none can be typed, in a menu, in a cinematic or
while the HUD is hidden; opening a menu ends the line being typed. A new
game starts with no lines. A line has 63 characters at most, letters,
numbers and punctuation but `|` only (ASCII; `|` becomes `?`). `debug.txt`
gets every line.

Streamer mode (refer to "Streamer mode") hides offensive words in the
chat's lines and players' names as it does in all the text the game draws:
only on your screen, never in what is sent, and never in the line you are
typing.

The host sends each line on: a player of an older build does not see the
lines and cannot send them. The host takes 5 lines at once from a machine,
then one each 1.5 seconds; a machine that joins starts afresh.

TEXT CHAT in Settings > Network Setup > Multiplayer HUD (`display.text_chat`)
can HIDE the chat entirely, for purists and streamers: no lines show, and
its keys open nothing.

The host chooses the text chat for its games with TEXT CHAT in Server
Setup > Teamplay Options (in co-op, Voice and Voting; `network.text_chat`):
ON (the default: a line with a link, such as `discord.gg/...`,
`example.com`, `www.`, an address, or `example [dot] com`, is refused),
WITH LINKS, or OFF. A domain that is a word as well (`.me`, `.to`, `.is`)
counts only with a path after it (`youtu.be/...`), so that `go.to` and
`he.is` are not refused. Every game has the text chat its host chooses,
public (listed in the server browser), private or LAN, a player's or a
dedicated server's; it is on by default. An OpenCE player, or one on an
older OpenH1, has none in a public game a player hosts: their game keeps
the chat off there. The host can mute a player (`/mute`, or MUTE FOR ALL in
Host Controls), and `display.text_chat` hides the chat on one machine.
Pressing T where the chat
is off says so, and a refused line tells its sender why.

On the scoreboard (right-click, then click the player), Mute voice, chat
and pings mutes a player for you alone: you no longer see their lines, hear
their voice or see and hear their pings, and nobody else is told. The host's
scoreboard also has Mute for everyone: no machine sees the player's lines,
hears their voice or shows their pings for 20 minutes, or until the host picks Unmute for everyone, and all the players
see "Milenko muted for 20 minutes". The mute holds in the lobby too. A
machine's voice is one: muting one of two players in split screen mutes
the other's voice, lines and pings too.

The host can also mute a player from the chat: type `/mute <player>
<minutes>`, as `/mute Milenko 5` (20 minutes when you give none, 1440 at
most), which mutes their voice and pings too. The player is found as the console's `kick` finds one: the whole
name in either case, else the one player whose name begins with what you
typed. All the players see "Milenko muted for 5 minutes". The muted
player's lines go to no one, and they see how many minutes are left. The
mute ends when its minutes are up, or with `/unmute <player>`. A player
who leaves and joins again under the same name, in either case, is still
muted. Only the
host mutes: a player's `/mute` is not sent.

### Pings

The middle mouse button (`controls.ping`), or a controller's D-pad Right
(PING in Button Remapping), pings what you aim at for your allies: Halo's
nav point, the campaign's arrow with its distance in meters, over it, in
your colour (your team's; in co-op your profile's) with your name over it.
It shows through walls (the arrow's dimmer look while something is in
the way, at the screen's edge while it is off the screen) for 8 seconds,
then fades. Aimed at, or near, an enemy, an ally, a vehicle, a weapon or
equipment, it follows it; else it marks the spot you aim at. You have one
ping at a time: a new one takes the last's place, and pinging the same thing,
or a spot within about 5 meters of the last, again takes it away. Each ping
your view sees plays the menus' cursor sound. You can ping 3 times at once,
then once each 1.2 seconds.

Pings are played in co-op and in multiplayer games with teams, by your
team, online or in split screen; a game without teams has none, but a
Glassed game (`game.glassed`) has them for its squads: your squad sees your
pings, no other squad does, and only while you and they are both in the
fight (riding the Pelican, falling, standing or down). A gulag fighter, a
spectator and a player out see none of the squad's pings, and once you are
out your ping goes from your mates' screens. In Glassed a gulag fighter, a
spectator and a player out cannot ping, and their D-pad Right strafes as
ever. One player alone on a computer has
no pings either (their D-pad Right strafes as ever).
In a network game the host sends them on (`port/linux/NETCODE.md`, "Pings"),
in OpenH1 games only: a Legacy game has none, and an OpenCE player of a
mixed game neither sends nor sees them. The host chooses with PINGS in Server
Setup > Teamplay Options (in co-op, Voice and Voting; `network.pings`, on by
default). The switch is there for a Glassed game too, though it has no
teams: the classic menus show Teamplay Options in every game but co-op, and
the new menus' Server Setup shows its VOICE & CHAT tab in every network
game, whatever the game's teams.

A player you mute on the scoreboard (Mute voice, chat and pings, refer to
"Text chat") has their pings neither shown nor heard on your computer, and
nobody else is told. A player the host mutes for everyone (`/mute`, Mute for
everyone, Host Controls' MUTE) cannot ping: the host takes none of their
pings until the mute ends.

### Spartan link

B (`controls.spartan_link`, Settings > Controls > Key Bindings, COMMUNICATION),
or a controller's D-pad Down in the stock layouts (which then does not move
the player back), turns the Spartan link on and off: a live feed of each
living teammate's view, up to four, in a row beside the motion tracker,
within its height (clear of the text chat and the messages above it, and
of the bottom right's timer), where the tracker would be while it is
hidden; each split screen window beside its own. Each is the teammate's
first-person view (their eye, aim and zoom, their weapon and arms, none of
their HUD) in its true colors, in an upright frame of the tracker's own
color and translucency, with their name under it at the left and, at the
right, their shield and health as their HUD draws them (their unit HUD's
own meters, made small; thin bars where a map's HUD has none). A teammate
in a seat whose camera follows the vehicle is seen from behind. A teammate
who dies shows DOWN for a moment and drops out, and comes back as they
respawn: the link stays on until you turn it off, and stays as you left it
from game to game (`display.spartan_link_shown`, each profile's own). While
you are dead it hides (spectating fills the screen) and comes back as you
respawn. The first time you are in a game that has it, its key is shown
beside the tracker, once a profile.

With the scoreboard open in a network game, the pointer a right click brings
up works on the feeds as on the names: a feed under it (its picture and the
row under it) lights, and a click opens that teammate's player menu, the one
their name on the scoreboard opens, beside the feed.

The link is for co-op (network and split screen; each window has its own,
of its player's teammates) and games with teams, and shows only teammates.
In a free-for-all game, in Pro 2V2 (Classic and Crispy), and in a team game
whose host turned it off (the lobby's LINK, Host Controls' SPARTAN LINK,
`game.spartan_link`), the key says so on the HUD and shows nothing.
Settings > Interface > Spartan Link turns it on or off and sets the feeds'
size (small, medium, large) or turns the key off (`display.spartan_link`),
puts the row at the bottom beside the tracker or at the top of the view
(`display.spartan_link_position`), and shows or hides the names, shields and
health under the feeds (`display.spartan_link_stats`).

The feeds are drawn from this computer's copy of the game, as the rest of
the picture is: nothing is sent, and a far teammate moves as smoothly as the
host's updates of them do. Every feed is drawn every frame, as smoothly as
the screen, each into an image of its own at the size it has on the screen
(`port/linux/src/d3d8_device.c`'s extra views), without the anti-aliasing
pass, multisampling, the world's ambient occlusion, the objects' shadows,
lens flares, decals, grass or the weather, with coarser model detail: about
0.2 ms of the game's thread a feed at 4K in the stress test; with the link
hidden, nothing. `debug.spartan_link_feed_rate` draws them fewer times a
second instead, in turn. The weapon and arms move as on the teammate's own
screen: each shot's kick, a melee, a reload, a grenade's throw, a weapon
put away and readied, a plasma weapon overheating and venting, a charge,
walking's sway; while they zoom the weapon is hidden, as for them. This
computer plays each teammate's weapon from what it already knows of them
(`source/interface/first_person_weapons.c`'s feeds' slots), making no sound
or effect of it. Not yet in VR, nor on the touch controls
(`port/linux/game/spartan_link.c`).

### Voice chat

Network games have voice chat, on the local network and on the internet.
Hold V (`controls.push_to_talk`, Settings > Controls Setup) to talk, or set
VOICE CHAT in Settings > Audio > MULTIPLAYER to OPEN MIC. VOICE VOLUME there sets the volume of
the other players. On Android, set VOICE CHAT to OPEN MIC to talk: the game
then asks for the microphone.

OUTPUT DEVICE in Settings > Audio and INPUT DEVICE in its MULTIPLAYER page select the speakers and
the microphone (SYSTEM DEFAULT, the default, follows the system). The list
has the devices that the computer had when the game started.

The host sets voice chat for all players in Server Setup > Teamplay Options
(`network.voice_*` in `config.toml`):

- In the lobby, before and after a game, all players hear all players
  (LOBBY VOICE CHAT).
- During a game (VOICE CHAT): OFF; TEAM NEAR; ANYONE NEAR; TEAM; or TEAM,
  ENEMIES NEAR (the default). Near is VOICE NEAR DISTANCE (45 metres is the
  default), and both players must be alive. A player who is near sounds
  quieter when further, and from their direction. In a game without teams
  all players are enemies; in co-op, all are teammates.
- The quality (VOICE QUALITY), 8 to 64 kilobits per second (24 is the
  default), in the lobby and in the game.

In co-op, Server Setup has no Teamplay Options: the same settings are in
Server Setup > Voice and Voting.

A speaker shows next to the name of a player who talks: in the lobby, on
the scoreboard, in a list at the left of the screen during a game, and
beside the name above their head (when names are shown there:
`display.player_names`). To mute a player, open the scoreboard,
right-click, click the player, and click Mute voice, chat and pings. You no
longer hear them or see their text chat lines and pings, and nobody else is
told. The host's
Mute for everyone silences a player's voice for every machine (refer to
"Text chat").

The host sends each voice on to the players who can hear it. The host
accepts a voice only from the machine of the player (with a key that it
gives each machine on its connection), only at the quality it set, at most
50 frames each second from a machine, and from at most 8 players at a time.
The voices are compressed with Opus (`port/third_party/opus`).

### Server browser

Server Setup in Create Game > Internet has a LISTING row:

- PUBLIC (the default): the game also shows in Join Game > Server Browser
  on every machine. Anyone can see and join the game.
- PRIVATE: only players with the invite link can join.

Each new game starts as PUBLIC (`network.host_public = false` makes new
games start as PRIVATE). An online co-op game is listed as its WHO CAN JOIN
says (`network.coop_join`: ANYONE is PUBLIC, FRIENDS and INVITE ONLY are
PRIVATE); its LISTING writes ANYONE or FRIENDS there. A LAN game is never listed. `network.public_lobby = false` turns the server browser off.

A PUBLIC game can also have a PASSWORD (a row of Server Setup, below
LISTING). The Server Browser shows a lock at the left of a game with a
password. A player who selects that game must type the password, and JOIN
GAME joins only with the correct password. The invite link of the game joins
it without the password. The host keeps the password only while the game
runs.

The Server Browser, the LAN list and Join by Link are laid out as Settings
is: tabs across the top, the games under their columns (Server, Map, Mode,
Players, Ping), the chosen game's details in a panel at the right with JOIN
GAME, and the keys at the bottom (F Favorite, R Refresh, Tab Sort, Esc Back
on the keyboard; a controller's Y, right trigger, X and B). A name, map or
mode too long for its column ends in "..."; the panel shows all of it. A
click selects a game, and a click on the selected game, a double click, A,
Enter or JOIN GAME joins it. The game joins the invite of the game, as for a
link. When it reaches the host, it opens the lobby. If it cannot reach the
host in 10 seconds, it marks the game failed, and the panel says why in
words for anyone, with no technical terms ("Couldn't join. Your network is
blocking it."; with the game's name when another game is chosen); the log
has the cause (`menus: could not reach
...`: whether a signalling broker answered, whether the host did, and
whether this network's NAT or the host's is strict). The connecting box
that a link (PASTE LINK) or a game opens says the same, with what to try:

| The box says | When |
| --- | --- |
| INTERNET PLAY IS OFF | `network.online` is off |
| CAN'T GET ONLINE: check your internet connection | No signalling broker is reached |
| GAME NOT FOUND: the game may have ended, or its host is offline (ask the host for a new invite link; a server browser's game: try another) | The host never answered (an invite works only while the copy of the game that made it runs) |
| NETWORK BLOCKED: your network is blocking the connection | This machine's NAT gives each destination its own port and no router forwards `network.tunnel_port`: it says to turn on OPEN ROUTER PORT (`network.allow_upnp`) if that is off, else to try another network (on a phone, Wi-Fi instead of mobile data) or have someone else host |
| CAN'T REACH THE HOST: the host's network is blocking the connection | The host's addresses show that its NAT is the strict one: the host is asked to turn on OPEN ROUTER PORT |
| CAN'T REACH THE HOST: a network is blocking the connection | The host answered, but no path opened, and neither side is known to be strict |

Port forwarding (a fixed `network.tunnel_port` forwarded on the router)
helps too, on a computer: refer to "Connection".

The Ping column shows the round trip to each host in milliseconds, coloured
by how good it is, with bars before it. The browser times it as a join would
reach the host: it makes the tunnel with the listing's invite, keeps the
shortest of three pings, and closes the tunnel again. It times a few hosts
at once, each again every two minutes and on Refresh. Joining a host whose
tunnel is open uses that tunnel. While it is timed the column shows a faded
"…"; a game with a password, whose invite the listing hides, a host not
reached and a LAN game show "–". Refresh also asks the hosts for their
listings again.

The Mode column names an OpenCE gametype's kind (SWAT, INFECTION, GUN GAME,
or HC and the game engine for Hardcore: HC CTF, HC SLAYER), which the host
sends with the game (network version 37), and otherwise the game engine's
(SLAYER, CTF, KING OF THE HILL). The preview of a game before joining it
names it the same way. An OpenH1 game shows its tick rate in a badge after
its name ("60", "120"); a Legacy game shows none. The panel names the
chosen game's kind (OPENH1 or LEGACY), its tick rate (a Legacy game's 30),
and OPENCE CAN JOIN for one OpenCE players join too (an OpenH1 game at 30,
the default, and every Legacy game: NETCODE.md, "OpenH1 and Legacy games").

Sorting and the tabs, in all three lists, kept for the next time the game
starts (`network.browser_tab`, `network.browser_sort`,
`network.browser_sort_descending`, which the browsers write as you choose):

- Choosing a column's title sorts the games by it; choosing it again sorts
  the other way. Click or tap the title, or with a controller press up from
  the first game to reach the titles, left and right to pick one, and A.
  The title sorted by is brighter, with an arrow its way. Players sort the
  most first; a ping not known goes last either way. Tab (X) sorts by the
  next column.
- The tabs (Q and E, LB and RB, or a click; not in Join by Link) show every
  game, OpenH1's own only (those OpenCE players can join too among them),
  Legacy ones only, co-op games, or the favorites.
- Favorites stay at the top, sorted the same way among themselves; those
  not found stay at the bottom of All and Favorites, grey.
- The Server Browser's list is in three groups, in this order, each under
  its heading when it has games: "OpenH1 Dedicated Servers" (OpenH1's
  dedicated servers, the project's own first, then the community's),
  "Hosted Servers" (OpenH1 games a player hosts), then "Legacy (Slow)
  Servers" (OpenCE's netcode, 30 ticks). In each group, and among the
  project's servers and the others, favorites come first and the rest
  are sorted the same way. Legacy games are never hidden: the LEGACY tab
  lists only them, without the heading. A heading is not a game: the
  D-pad, the arrow keys and the stick go past it, a click on it does
  nothing, and the counts leave it out. The local network's list and Join
  by Link have no groups.

A server is the project's own only on the word of the project's master
(`https://master.goath1.com`): the master's list is signed with its key,
built into the game, and each entry names its publisher by the id that
master gave it when it approved the publisher. A server is the project's
when its entry in that master's list has one of the project's publisher
ids (`project_publishers` in `port/linux/src/master_list.c`, built in). A
server's name, its own listing, the brokers and any other master's list
cannot make it the project's; a `masters.txt` that pins another key for
the project's master turns this off. Nothing is sent for it: the browser
reads what the master's list already carries.

Filters, in the server browser and the local network's list (not in Join
by Link, whose games are the invites you took): FILTERS in the footer (the
left trigger, L on the keyboard, or a click), or Settings > Online > SERVER
BROWSER FILTERS, opens the Filters page. Its OK keeps the choices in
`config.toml` (the `network.browser_*` settings), so they stay for the next
time the game starts; Cancel leaves them as they were.

- SHOW FULL GAMES, SHOW EMPTY GAMES, SHOW PASSWORD GAMES: YES or NO.
- PING: ANY, or only games under 300, 250, 150, 100 or 50 ms. A game whose
  ping is not known (a local network game's, a dedicated server's, one
  still being timed) stays listed.
- TICK RATE: ANY, OPENH1 30, OPENH1 60, OPENH1 120 (OpenH1 games at that
  rate) or LEGACY (OpenCE's netcode, at 30).
- GAME TYPE: ANY, or one of SLAYER (free for all), TEAM SLAYER, CAPTURE THE
  FLAG, ODDBALL, KING OF THE HILL, RACE, OpenCE's SWAT, INFECTION and GUN
  GAME, CO-OP (the campaign) and PRO 2V2 (games hosted for PRO 2V2's
  playlists, which are Team Slayer games too). A Hardcore game goes with
  its game type. A local network game's advertisement names no playlist,
  so PRO 2V2 lists none of them. (The SHOW or HIDE rows of each game type
  before it, `network.browser_show_ctf` and the others, are gone: an older
  `config.toml`'s lines are taken out.)

Both are what the games' listings already carry (their netcode and rate,
game engine, teams, OpenCE mode and playlist): nothing new is sent.

The filters apply on every tab, the favorites too. The counts above the
list say how many games are shown of how many (`2 OF 18 GAMES`), and a
list that they leave empty says so.

Searches, in the same two lists: the SERVER and MAP column titles each have
a magnifying glass. Click it (or choose it with the D-pad and press A) and
type: the list shows only the games whose server name, or map, has what
you typed, as you type it. Case, spaces and punctuation don't count ("blood
gulch" finds bloodgulch), and a map is found by its name as shown or its
file's name. Both searches can be on at once, with the filters too. Enter
keeps the words; the field's X clears them; Esc (B, Back) while you type
clears that search and shows the magnifying glass again. SEARCH in the
footer (R3 on a controller, / on the keyboard) types into the server's
search, and again into the map's; on a Steam Deck the screen keyboard comes
up. A list the searches leave empty says "No servers match your search."
with CLEAR SEARCH under it. The searches stay while you are in the browser,
Filters opened and closed too, and go when you leave it; they are not kept
in `config.toml`.

On a phone or a tablet (the touchscreen's browser, which has no column
titles) the search is one field at the top, beside the title: tap it and
type on the system's keyboard, and the list shows the games whose server
name or map has what you typed, matched the same way. Its X clears it; the
keyboard's Enter, or a tap elsewhere, keeps the words, and a tap on the
field brings the keyboard back. Every menu text field (a game's name, a
password, a friend code) brings up the system's keyboard on Android and
iOS.

The browser lists two kinds of games: the dedicated servers that the
master servers list (`masters.txt`, `network.masters_file`: the
project's, `https://master.goath1.com`, and OpenCE's,
`https://master.opencommunityedition.com`, also built in for when the file
names none), and the games
that players host, which come through the brokers. `network.listings`
chooses the kinds that the browser asks for: both (the default), only the
master servers, or only the brokers.

- The top-left tab chooses the games that the list shows: DEDICATED (at
  first), P2P GAMES or ALL GAMES (left and right, `network.browser_source`).
  When `network.listings` is `"masters"`, the tab shows DEDICATED only;
  when it is `"brokers"`, P2P GAMES only.
  PLAYERS, the sum of the players in the games shown, is in the middle tab.
- The column titles sort the list (A or Enter on a title, or a click).
  The titles are: server name, map, game, players, the lock (the games
  with a password first) and the dedicated icon (dedicated servers first).
  A second choice of the same title reverses the order, and an arrow on
  the title shows the direction. The default order is the games with
  the most players first; of games with as many players, the OpenH1 games
  first, the dedicated servers first among them and among the Legacy games
  after them, then by name. The browser
  keeps the order in `network.browser_sort`.
- FILTERS hides games from the list: refer to "Filters" above.
- A dedicated server's row shows the dedicated icon of Custom Edition.
  Instead of a ping, a dedicated server shows its region (EU, NA-E),
  because the browser does not ping the servers that the master servers
  list. The row shows JOINING while a join runs. A game of another network
  version stays in the list in grey, after the other games, with NEWER or
  OLDER. Its row does not join the game: it shows the message about the
  version. The server count above the list adds the number of dedicated
  servers (`SERVERS: 8 (5 dedicated)`) when the list shows all the games on
  one page. PAGE shows only when the list has more than one page.
- The two lines below the list describe the selected game. The first line
  shows its players, map, game and region. The second line shows where the
  game comes from: "Dedicated server by <publisher>, listed on N master
  servers" (the operator's name comes from the master server, and only this
  line shows it), "Hosted by a player (anonymous listing)", "Password
  required", or, for a game of another version, the update that it needs.
  During a join, the second line shows the steps of the join, and how many
  seconds it has taken. The steps are: the request to the brokers for the
  host, the answer of the host and the connection attempt (UDP hole
  punching), and the connection to the host. If the join fails, the line
  shows the reason:
  - the host did not answer;
  - no route to the host (the line says strict NAT when that is the cause);
  - the host refused the join: the game is full or closed, this machine is
    banned, the password is wrong, the version is different, or the invite
    changed.
  The browser shows a refusal when it opens again after the main menu
  error.
- If no master server answers but the brokers do, the second line shows "No
  master server answered: showing player-hosted games only", and the list
  shows the games from the brokers. An error panel covers the list in two
  cases: internet play is off, or nothing answers (no master server and no
  broker) after 15 seconds. OK, Enter or B closes the panel.
- In the lobby of a dedicated server, the panel at the right shows the
  name of the server and "dedicated" on its first line. It shows "Waiting
  for players" while the server waits for enough players
  (`server.min_players`) to start its countdown.

How it operates (`src/p2p_lobby.c`):

- The host of a public game publishes a listing: the invite, and the name,
  map, gametype and player counts of the game. The listing goes to the
  same MQTT brokers as the invites (`network.brokers_file`), retained,
  to a topic of the host (`hceu/3/lobby/s/<hash of its key>`).
- The key of the host signs the listing (Ed25519). The key is the key of the
  invite, so no other machine can list the invite of the host, change its
  listing, or list a game with false details.
- The host publishes the listing again every 30 seconds, when the game
  changes, and when a browser asks. If the topic of the host is empty or
  holds another listing, the host publishes again in 5 seconds or less. Thus
  a broker that deletes the listing does not remove the game.
- When the host stops (it stops hosting, the game becomes private, or the
  game quits), it publishes a closed listing, and then empties its topic.
  If the host loses its connection, the broker empties its topic (the will
  of the connection). A browser removes a game that it does not hear for 90
  seconds.
- When a public game becomes private, the host makes a new invite. Thus a
  player who saw the listing cannot join with the old invite.
- The listing of a game with a password does not hold the invite in clear
  text. The secret part of the invite (its token) is encrypted with a key
  from the password (Argon2id, salted with the key of the host, then
  XChaCha20-Poly1305). The browser makes the key from the password that the
  player types, and opens the invite only if the password is correct. When
  the host sets or changes the password, it makes a new invite. A player who
  has the listing can try passwords on their own machine without the host,
  so use a long password.

A public game does not publish the address of the host. But any machine
with the invite can ask the host to connect, and the host then sends its
addresses. Thus anyone can learn the address of the host of a public game,
as for any public server.

The brokers are in `brokers.txt` (from `port/assets/network/brokers.txt`:
`share/openh1/brokers.txt` in the Linux release, next to the executable in
a build and on Windows; on Android, the app writes it next to `config.toml`
at each start), one `host:port` on each line. A `brokers.txt` next to
`config.toml` comes first. The game uses
all of them at once (up to 4), so one that works is enough. Without the
file (a game run from somewhere the builds did not put it), the game uses
its own copy of the list. An update
replaces `brokers.txt`: to use brokers of your own, put them in another
file and name it in `network.brokers_file`. All the players must use the
same broker to see each other's games. The game uses
MQTT 5 if the broker has it, else MQTT 3.1.1. A broker that does not keep
retained messages, or does not let clients subscribe with wildcards, carries
only invites, not listings.

### MCC package sharing

A host shares MCC packages as Custom Edition maps are shared, under the same
SHARE MAPS (Server Setup > Map Sharing, `network.map_share`, on by
default), from the host alone and apart from Custom Edition's transfers: it
offers its validated local and Workshop packages. Loose maps and the
`mcc_maps/_shared` resources are not packages, and are never sent: a
package that needs the base resources is shared without them, and each
player needs matching copies of their own (their MCC install's, or
`mcc_maps/_shared`). An `mcc_share.txt` in a package names its maker.

A joining player who lacks the package, or has a different copy, is asked
first (DOWNLOAD MAPS, `network.map_download`, on by default): the offer
shows its size and maker, and accepting downloads it from the host. A copy
that matches is used as it is. On Windows and Linux the offer also has
OPEN IN STEAM and OPEN IN BROWSER, for the package's Workshop page (built
from its numeric ID only); Android opens the browser.

The download is checked in a staging folder of its own and then installed
as a separate `mcc_maps/dl_<digest>` folder: a player's own packages, Steam
folders and saves are never overwritten, and a cancelled or failed download
removes only its own files. It is not a Steam subscription and is not
updated by Steam. The host's upload limit is `network.map_share_upload`
(1024 KiB/s by default); clients do not pass MCC packages on.

### Map sharing

When you join a game on a Custom Edition map that you do not have, the game
downloads the map from the players of the game, if the host shares its maps
(SHARE MAPS in Server Setup > Map Sharing, `network.map_share`, on by
default). This operates on a local network and
on the internet. It also downloads the resource maps that the map needs
(`bitmaps.map`, `sounds.map`, `loc.map`) if you do not have them. A line at
the top of the screen shows the progress. In the lobby, the game starts when
every player has the map. If the game already operates, you join it when
the download is complete. If no player sends any of the map for a minute,
you leave the game, and the main menu tells you why. If the downloaded map
cannot be played, the game deletes the files that it downloaded, and you
leave the game.

All the players help (HELP SEND MAPS in Settings > Network Setup > Map
Sharing, `network.map_seed`), as the peers of a torrent do:
the downloaded map comes in pieces from the host and from each player who
has it or has a part of it. The game checks each piece against its hash, so
a player cannot send a different map. A player who sends a bad piece is not
asked again. To keep the upload free for the game, the host sends at most
`network.map_share_upload` (1024 KB/s: UPLOAD LIMIT in Server Setup > Map
Sharing) and each other player at most `network.map_seed_upload` (256 KB/s:
UPLOAD LIMIT in Settings > Network Setup > Map Sharing). Set these lower on
a slow connection. A download from one machine goes at most about 1 MB a
frame (some 50 MB/s at 60 frames a second, 100 MB/s at 144), whatever the
limit; the host's limit is shared by every download at once, so a host with
a fast connection can choose up to 250 MB/s. DOWNLOAD MAPS there
(`network.map_download`) turns downloading off: you then leave a game whose
map you do not have.

Maps keep their names. A game is on a map by its name (`hugeass`), and says
which version of it by the start of the map's hash, so a game always loads
the version of the host, whatever your copy is called. A downloaded map
takes its own name (`hugeass.map`); if you have another version of that
name, the download is named with the start of its hash
(`hugeass_0e2b3ee4.map`), and the menus show it as "Hugeass (2)". A map that
an earlier build renamed this way gets its name back, unless you have a map
of that name. A download that stops leaves a `.part` file in `custom_maps`
(only of the last map whose download stopped, and only if it holds part of
the map); the next download of that map continues from it. The host shares
maps in the folder of a Halo Custom Edition install (`paths.custom_edition`)
too; downloads go to `custom_maps`.

Over the internet, the players of a game connect only to the host. To send
each other a map, a player answers the other players of the game (who have
its invite) as the host does, and a player who downloads connects to them in
the same way that it connected to the host. Map sharing uses port 5153 for
its connections. Refer to `NETCODE.md`, "Map sharing".

### Security

Only machines with the invite can find the game:

- Each copy of the game makes an Ed25519 key pair when it starts, and from
  it an X25519 key pair (Monocypher, `port/third_party/monocypher`). Its
  identifier is from the hash of its X25519 public key. The Ed25519 key
  signs the listing of a public game.
- The link contains a 16-byte hash of the public key of the host and a
  random 16-byte token. The identifier of the host is from the first 6
  bytes of the hash.
- The machines exchange their public keys and addresses through public MQTT
  brokers (`network.brokers_file`). The topics are HMACs of the token.
  A key from the token encrypts and authenticates the messages
  (`src/p2p_signal.c`, `src/p2p_crypto.c`). The host authenticates its answer
  with a key that only it and the player can calculate. Its public key must
  agree with the hash in the link. The hash is long, so no other machine can
  find a key with the same hash.
- Then the player shows in the same way that it has the private key of its
  public key. Only then does the host make a session for the player. Thus
  other machines with the invite cannot make sessions in the name of a
  player (such a session would keep the player out).
- Each two machines get the keys of their packets from their key pairs and
  a random number from each. The keys do not go through the brokers. Thus
  other machines with the invite cannot read or change the packets.
- Each packet is encrypted and authenticated, with a different key in each
  direction. A machine ignores a packet that it already received.
- A machine can send only to the ports of the game on the other machine.
- The host makes one session from each request of a player. If a person
  sends a copy of an old request again, the host ignores it. A player that
  must ask again sends a new request.
- The host tries to reach at most 8 new players at the same time. The
  other players ask again.
- The host answers a request that is not proven at most one time each
  second through each broker. It answers at most 20 of these requests each
  second, after a first 32. Each answer goes only through the broker that
  brought the request. Thus a flood of requests does not use much of the
  bandwidth of the host.
- The host does the key work of at most 20 requests each second from keys
  that it does not know, after a first 32. It keeps the key work of the
  last 256 keys. Thus the proof of a player does not need more key work. A
  flood of requests can make players join more slowly. A player asks again
  for 90 seconds.
- The host refuses the predicted movement of a player whose game runs
  faster than time (a speed hack). If the messages on the player's
  connection were also ahead for ten seconds, the host drops and bans the
  player: each player sees who in red on the console, and the host adds a
  line to `cheaters.txt` and `bans.txt` (beside `debug.txt`) with the
  address and hardware id of the player, and the Discord name and id that
  the game of the player told it, marked `(self-reported)` (a player can
  change these). The host refuses a machine whose address or hardware id is
  in `bans.txt`. If only the player's datagrams were ahead, the host does
  not drop the player, because another machine can send datagrams with the
  player's address: it adds an `unverified` line to `cheaters.txt`.
- The host can ban a player with `ban <player name>` in the developer
  console (Tab completes the name), or from HOST CONTROLS (its pause menu,
  above). Unban a player in HOST CONTROLS > BANS, or remove their line from
  `bans.txt`. Refer to `NETCODE.md`. `kick <player name>` drops the player the same
  way, but keeps nothing: no line in `bans.txt`, and the player can join
  again at once. In co-op, `bringto` brings every player to the host.
- Players can vote to kick a player. The host turns this on or off with
  VOTE KICK in Server Setup > Teamplay Options (`network.votekick`; in
  co-op, Server Setup > Voice and Voting). Hold the scoreboard key (in Glassed,
  tap it and then hold it), right-click to show the pointer, and click the
  name of the player. Then click **Start
  a vote to kick**. With a controller (or the keyboard), hold Back (the
  scoreboard key; in Glassed, tap it and then hold it, for a plain hold
  shows the map): a player is lit, and X (Enter) opens their menu. The
  D-pad (the arrow keys) moves the light and pins the scoreboard open, so
  Back can be let go of; while it is pinned the player stands, the left stick
  moves the light too, A (Enter) opens the menu, and B (Esc) or Back
  closes the scoreboard (in Glassed too: the next hold is the map). In the
  menu, up and down pick an item, A (Enter) does it and B (Esc) goes back. In
  split screen each player picks on
  their own view with their own controller. Other players vote in the same way, and see the vote on
  the scoreboard. While a vote runs, every player sees its box at the
  left of the screen: F1 votes yes, F2 no, or with a controller the D-pad's
  left and right (only while the vote runs: then they do nothing else; the
  box shows the keys of what you last used). `!yes` and `!no` in the chat do
  the same. Players can also vote to end the game: say `!endgame` in the
  chat (`network.vote_end_game`). `votekick <player name>` in the developer console does
  the same. The host also gets **Kick** and **Ban** in this menu: these do
  the same as the `kick` and `ban` commands (click **Ban** two times). The
  host counts the votes, and these rules prevent abuse:
  - The yes votes needed scale with the players: more than half of them up
    to 8 players, then 40% (at least 5) up to 32, then 30% (at least 13),
    and at least two; and there must be more yes than no. The host can set
    a fixed percentage instead (`network.votekick_threshold = "static"`,
    `network.votekick_percent`, 50 by default). The player of
    the vote is counted, but cannot vote. Thus, in a small game of two
    equal teams, one team cannot kick a player of the other team without
    help.
  - The host counts one vote for each internet address (for internet
    play, the real address of the player, not the address of the tunnel).
    Two machines at one address, or with one hardware id, have one vote.
  - To start a vote, a player must have played for
    `network.votekick_minutes` (5) on this server. To vote, a player must
    have played for 2 minutes (or less, if that setting is less). The host
    counts the time. When a player joins again, the time starts again.
    Players who cannot vote yet are not counted.
  - The host only accepts a vote that comes on the connection of the
    player, not a datagram, which another machine can send with the
    address of the player.
  - One vote runs at a time, for 45 seconds, with 30 seconds before the
    next vote. If a vote fails, the player who started it cannot start a
    vote for 5 minutes, and nobody can start a vote against the same player
    for 10 minutes.
  - Nobody can vote to kick a player of the host.
  - A player kicked by a vote cannot join again for
    `network.votekick_ban_minutes` (30), by address and hardware id.
  - A player who leaves during a vote against them is kept out the same
    way, as if the vote passed. While the vote runs, the host refuses the
    player if they try to join again. Thus nobody can avoid a vote by
    leaving.
  So that every player can be named, the host trims the spaces around a
  name and removes characters that draw as nothing. A
  letter with a mark is typed as the plain letter (`ban jose` for "José").
  A name with nothing left to type becomes "Player", and a name that another
  player already has gets a number ("Player 2"). The game refuses a profile
  name that is blank, and a multiplayer game refuses a profile whose name was
  made blank before this check.
- An invite operates while the copy of the game that made it operates.

### Connection

Each machine gets its public address from public STUN servers. Then the two
machines send packets to each other until the packets get through (UDP hole
punching).

Some networks give a different port for each destination (for example some
mobile and company networks, and carrier-grade NAT). Two machines behind such
networks cannot connect directly. A relay (below) connects them; so does a
forward of `network.tunnel_port` on the router of one of the machines.

The game can ask the router to forward the port (UPnP,
`src/posix_upnp.c`, with `port/third_party/miniupnpc`):

- The host asks its router when a player uses its invite.
- A player that joins asks its router when it does not reach the host in
  5 seconds.
- The forwarded port is one more address that the machine gives to the
  other machine.
- The forward has a duration of one hour. The game makes it longer while
  it operates. When the game stops normally, it removes the forward. It
  does not remove the forward after a crash, or if a request to the router
  is still under way 3 seconds after the game starts to stop. Some routers only make forwards without a duration.
- When the game finds the router, it removes the forwards to this machine
  that have the description "Halo internet play" and that no copy of the
  game uses now (forwards that a copy of the game did not remove).
- UPnP does not help behind a second NAT, for example the NAT of a mobile
  network provider. Then the router has a private address, and the game
  does not ask.

To stop all UPnP requests, set `network.allow_upnp` to `false`.

#### Relays

When two machines do not connect directly in 4 seconds (1.5 seconds when
both networks are known to give a port for each destination), they try
relays (`src/p2p_relay.c`): a third machine that both can reach passes their
packets on. A relay is never a player's machine. It is a dedicated server,
or a relay that runs alone (`halo --relay`, on a small server): refer to
"Relays" in `docs/dedicated_server.md`.

- Each machine offers the other the relays it knows: those in `relays.txt`
  (`network.relays_file`, next to `config.toml`, else next to the game: on
  each line `host[:port]`, the port 2302 if none; the release's file, and
  the game when it finds none, names the project's, `net.goath1.com`:
  `deploy/net`), and those the dedicated server of the game it plays in tells it of.
  Both machines connect to every relay of both offers (6 at most). The
  first relay that gets their packets through carries the connection; the
  others stay ready. If that relay stops, another takes over in a few
  seconds.
- While relayed, the machines still try to connect directly now and then.
  A direct connection takes over only when it has passed packets for 5
  seconds without a gap; the relays are kept 30 seconds more, in case it
  stops.
- The connecting box says "Trying a relay..." and then "Connected through a
  relay.", and waits 20 seconds instead of 10 while relays are tried. The
  latency meter includes the relay.
- What a relay learns: the addresses of the two machines. It cannot read
  or change what they send: the packets are encrypted and authenticated with
  keys that only the two machines have, as on a direct connection. The
  relay tells the host the address it sees the player's packets come from,
  and the host bans and votes by that address (as on a direct connection);
  the relay tells the player nothing about the host.
- A machine shows each relay a token of its own, made from the secret of
  the session with the other machine. A relay cannot use it at another
  relay, and cannot learn the secret from it.
- An OpenCE machine, or an older OpenH1, never offers relays: it connects
  as before, and is sent 3 offers at most, which it ignores.

To use no relays, set `network.use_relays` to `false`.

#### Fronts

A host behind a network that no one can connect through (carrier-grade NAT,
a NAT that gives a port for each destination) cannot be joined by players
whose game does not try relays (OpenCE, older OpenH1). A front fixes that:
a relay of `halo --relay` with public ports (`server.front_ports`) gives the
host one of them (`network.front` names the front; `src/p2p_front.c`). The
host offers that port to joiners as one more of its addresses, and the
front passes their packets to the host and its answers back. The joiner's
game sees only an address of the host, and the packets stay encrypted and
authenticated end to end, as on a direct connection; the front learns the
addresses alone. The host registers with its publisher key (`halo
--keygen`), which the front's operator must allow. Setting one up is in
`docs/dedicated_server.md`, "Fronts".

In the game, each machine has an address in 100.64.0.0/10:

- `src/xnet.c` gives the datagrams that the bound UDP sockets of the game
  send to such an address to `src/p2p.c`. Other datagrams (of sockets that
  are not bound yet, or that are connected to the address) and the TCP
  connections of the game go through local sockets on 127.0.0.1 (or
  `network.address`). The traffic from the other machines comes to the
  game from local sockets too.
- `src/p2p.c` sends that traffic through one UDP socket. UDP datagrams go
  as they are. TCP connections go as KCP streams (`port/third_party/kcp`).
- The broadcasts of the game go to all the machines. Thus the game of the
  host shows on the other machines.

### Invites from anywhere

Steam's chat, and most other apps, make only `https://` links clickable,
not `openh1://`. COPY INVITE (on the Party screen, and in the lobby's footer)
copies a short message for any chat (`p2p_invite_message`):

```
Join my GOAT H1 party: https://openh1.com/join/#party=<32 hexadecimal digits>
Or paste this into GOAT H1's Join by Link: openh1://party/<32 hexadecimal digits>
```

In a party it is the party's invite: a friend joins the party, then follows
its leader into the lobby or the game. Out of a party, in an internet game,
it is the game's (`#join=` and `openh1://join/`, 64 digits).

The address opens the join page (`website/public/join`, on openh1.com). The
code is after `#`, which a browser never sends to the site. The page opens
the `openh1://` link (the game is its handler on Windows, Linux, Android,
macOS and iOS), shows the link to copy into JOIN BY LINK (or the Party
screen's PASTE LINK; the game also joins a link that it finds on the
clipboard when it comes to the front), and shows the downloads for a friend who does not
have OpenH1 yet. The game takes the join page's addresses, as it takes every
other form of the links (`openh1://join/`, `openh1://party/`, older
versions' `halo://join/` and `halo://party/`, a bare code, `?join=`,
`?party=`).

### Discord

If the Discord desktop client operates, Discord shows what you do in
OpenH1 (`src/p2p_discord.c`, through the application of
`discord.application_id`; `discord.rich_presence = false` shows nothing):

- In the menus: "In the menus", and in a party "In a party (3 of 16)".
- When you host: "Hosting OpenH1 120 Tick · Slayer on Blood Gulch", and
  "In the lobby" or "Playing" with the number of players (or the party).
- In the game of another machine: what the game is, the same way.
- In the campaign: "Campaign on" the level.

Friends join you through Discord (`discord.allow_join_requests`):

- A friend clicks **Ask to Join** on your status. The game shows "Bob asks
  to join your party" for 30 seconds, over the menus or at the top of the
  game: J (`controls.party_accept`) or a controller's D-pad Down lets them
  in, Esc or the D-pad's Up declines. The keys are taken for the answer
  only (Esc does not also go back or pause). An ask not answered is
  declined.
- You send **Invite to Join** from Discord.
- In a party, they join your party (its link is the activity's join
  secret), then follow its leader into the lobby or the game. When you play
  an internet game out of a party, they join the game (its invite). In the
  menus out of a party, a party is made for them, you its leader: when you
  let them in, or when a friend that you invited arrives (the game listens
  for them on the party's topic, as long as Discord has its link). In a LAN
  game, or the campaign, no one can join through Discord.

Discord gives the secret only to the friends that you invite or let in.
When you accept an invite in Discord, or a friend lets you in, the game
joins it as it joins a link. If the game does not operate, Discord starts
it. The game connects only to a Discord client of the same user.

#### OpenH1's Discord application

Discord shows the name of the application (`discord.application_id`) as
the game that you play, and its pictures. OpenH1's application is
`1561963518344036434`, made at
<https://discord.com/developers/applications> with the App Icon
`port/assets/icon/openh1-icon.png` and these three images in **Rich
Presence** > **Art Assets**, with these names exactly (the game sends the
names; Discord can take a few minutes to show new art):

| Name | File | Where Discord shows it |
| --- | --- | --- |
| `logo` | `port/assets/discord/logo.png` | The large picture, always |
| `party` | `port/assets/discord/party.png` | The small picture in its corner, in a party |
| `host` | `port/assets/discord/host.png` | The small picture, when you host |

The SVG files beside them are their sources (1024 × 1024 pixels). To try
another application on one computer, put it in `config.toml`:
`application_id = "<id>"` under `[discord]`. The game sends the small
pictures only with an application other than OpenCE's
(`1553978809840050229`), whose art has `logo` alone. Ask to Join, Join and
Invite to Join need no other setting of the application.

### Discord account

Dedicated servers refuse by default players who join from the address of a
VPN, a Tor exit or a datacenter (`server.vpn_policy`), unless the player has
linked a Discord account at a master server the server publishes to.
Settings > Online > Discord Account links one (the Online tab's row shows
the account's state): a row for each master server of `masters.txt` (up to
4), named by its host, says whether the account is linked with it, and
selecting it opens that master's page in the browser at once
(`player_link.c`), which shows a code that the master's row shows too, and
logs in with Discord (its username and id alone). The game then holds a
pass that master signs, for 72 hours, and asks for a new one before it runs
out. A server that refuses the game for its VPN asks for it, and the game
joins again at once with the pass of the master it is linked with among
those that list the server (any it holds, in turn, for a game joined by an
invite): the server sees the account's username and id (SHOW TO SERVERS,
`network.link_share`, also offers ALWAYS and NEVER). A server listed by none
of the masters the game is linked with is refused for it, and the join's
message points to the page, which marks that master (LINK NEEDED) and opens
on its row. Masters share no links: linking with one master does not link
with another. UNLINK, selected twice, deletes the key and its passes; each
master's page
`/link/manage` deletes its record of them.

The game keeps its key in `player.key` and the passes in
`pass-<master key id>.bin`, next to `config.toml`. The key is this
machine's: whoever has it joins as the account. Refer to
`docs/master_protocol.md`, "Player keys, links and passes".

## Dedicated server

`halo --server` (or `server.enabled = true`) runs the game as a host with no
window, sound or player of its own, for a VPS, a container or a game panel.
It hosts the games of `server.rotation` one after another: the lobby counts
down when `server.min_players` are in, the game is played, its scores show,
and the lobby opens with the next entry. Players join it as they join any
host: on the LAN, with its invite link, or from the server browser.
`docs/dedicated_server.md` is the reference: the command line, the exit
codes, the commands, the HTTP API, the remote console, the events and the
files.

```sh
./halo --server                                  # the settings of config.toml
HALO_SERVER_ROTATION="bloodgulch:ctf, prisoner:slayer+score=25" ./halo --server
./halo --server --config /srv/opence/config.toml
```

The server needs the game data (`maps/`, as for the game); without
`maps/ui.map` it stops at once with exit code 2. At the first start it
writes the `server.*` settings to `config.toml` (they are written only by a
server) and a web password if there is none. It writes one line for each
event to the standard output (`server.log_format = "json"` for JSON
lines), and the game's own log to `debug.txt` as the game does
(`paths.logs` moves it, so that the data root can be read-only).

- **Commands.** The standard input, `init.txt` (`server.init_file`) and the
  web page take the same commands: `sv_status`, `sv_players`, `say`, `tell`,
  `kick`, `ban <player> 2h <reason>`, `unban`, `mute`, `sv_map`,
  `sv_map_next`, `sv_end_game`, `sv_rotation_set`, `sv_set <setting>
  <value>`, `sv_reload`, `sv_ban_address <address|hardware id>`,
  `sv_stop [now|game|empty] [notice]`, `sv_restart`, `quit`. `help` lists
  them. `sv_stop game` (or `empty`) withdraws the listings, refuses new
  players and stops once the game is over (or nobody plays), without
  cutting a game short; `sv_stop cancel` undoes it. The game's own console
  commands need the owner role: the standard input and `init.txt` take
  them, and the web page and the remote console with
  `server.web_owner_password` from the machine itself; with another
  password they do not (and `kick` and `ban` are always the server's).
- **OpenH1 games.** By default the server hosts OpenH1 120 Tick games,
  listed in the server browser's OpenH1 tab, which OpenCE players join too
  at 30 when `network.allow_opence` is on (it is off by default). `server.game_mode =
  "openh1_60"` hosts 60 Tick games, and `"legacy"` Legacy games (OpenCE's
  netcode, 30 ticks a second, for everyone). A change waits for the server to be empty,
  in its lobby (`docs/dedicated_server.md`, "OpenH1 games").
- **Web page.** `server.web_port` (8080, on `127.0.0.1`) serves an admin
  page, a JSON API, a remote console over WebSocket, `/healthz` and
  `/metrics`. Sign in with `server.web_password` (the admin); the moderator
  and viewer passwords give fewer rights, and `server.web_owner_password`,
  from the machine itself alone, the owner's. To reach it from another
  computer, use an SSH tunnel, or a reverse proxy with TLS,
  `server.web_bind` and `server.web_trusted_proxy`; bound beyond loopback,
  every web password must have 8 characters or more.
- **Signals.** SIGTERM and SIGINT stop the server cleanly (a game in
  progress shows its scores, every machine is told, the listings are
  withdrawn); SIGHUP reads the settings and the rotation again.
- **Listing.** A public server (`server.public`) with `network.online` is
  published to the master servers of `masters.txt`, signed with the
  operator's key: `halo --server --keygen` makes `publisher.key` and prints
  the public key, which the operator gives to a master server's Discord
  bot: `/apply` in the master's Discord server (the master's `/apply` page
  links to it), with `halo --server --sign <nonce>`'s proof of key. Until a
  master approves it, the server is not listed
  there (its log says so), but players can join it with its invite link
  and on the LAN. A change the lists show (public or private, the
  players, the name, the map) is published within 5 seconds; made
  private, the server makes a new invite and takes itself off the
  masters' lists, as `network.public_lobby = false` does
  (`docs/dedicated_server.md`, "The listing"). `server.list_on_brokers`
  also lists it with the games players host. A player's public game is published to the masters too
  when `publisher.key` is next to `config.toml` (not as a dedicated
  server), and withdrawn when it ends. `docs/master_protocol.md` is the
  protocol.
- **Ports.** The tunnel's UDP port (`network.tunnel_port`, 2302 for a
  server) must be reachable from the internet; `network.public_address`
  names the address and forwarded port behind a NAT. The web port is TCP
  and best kept private.
- **Updates.** `server.auto_update = "install"` (the default) installs a
  new release as soon as a check finds it (every 30 minutes,
  `server.update_check_minutes`; on a thread of its own: the server goes on
  meanwhile), and stops with exit code 5, so that what runs it (systemd,
  Docker, a panel) starts the new build: once it has been empty for 10
  minutes, or, for a release of a new network version, when the game ends
  (a game is ended after `server.update_game_minutes`, 30). An install that
  fails is tried again at the next check. It updates the Linux release's
  tree it runs from (or the Windows build's folder); a build from the
  sources, or one a package manager installed, says so and is updated by
  what runs it.
- **Probe.** `halo --probe <invite>` prints the state of the invite's game
  (a server's name, map, gametype and players) as one line of JSON, for a
  list site, and exits: the game of the invite's host alone. It never
  starts a server, whatever the settings say, and writes nothing to
  `config.toml`.

OpenCE's `deploy/` folder (a systemd unit, a Docker image, a Helm chart, panels'
templates, example gametype files and `init.txt`) is not in OpenH1; its
files work with OpenH1's server too, run as `bin/openh1 --server`.

**Fleets.** For many servers on many machines, beside the panels,
`opence-fleet`
([github.com/OpenCommunityEdition/opence-fleet](https://github.com/OpenCommunityEdition/opence-fleet))
is one control plane over them all: an agent on each machine runs its
servers and drives each through the API as the owner, from the machine
itself (`server.web_owner_password`), drains a server before an update
(`sv_stop game`, `POST /api/stop`) and bans an address on every server at
once (`POST /api/bans`); `docs/dedicated_server.md`, "Panels and fleets".

## Mods

A mod is a folder in `mods/` in the data root with a `mod.toml` and a
`tags` folder of Halo PC tag files, as the Halo Editing Kit and Invader write
them: sounds, bitmaps, string lists and models that play over the maps' tags
of the same names, on this machine only (a high-res audio or texture pack, a
translation, higher-detail models that keep the map's nodes, markers and
regions). Every mod in the folder is on, in alphabetical order moved as the
mods ask (`load_after`, `load_before`); Settings > Mods > Manage Mods lists them as a
resource pack list does, the mod at the top playing over those below it,
turns them off and moves them, and keeps that in `mods/load_order.toml`.
Mods that say they cannot be played together (`incompatible`) are asked
about at startup. The console's `mods_list` lists them, `mods_reload` reads
their files again and `mods_enable false` plays the maps' own tags. The game
checks every file before it plays it, and leaves out (with a line in
`debug.txt`) one it cannot trust or that does not fit the map's tag it
replaces. A mod changes nothing that the machines of a
network game agree on. Refer to [docs/mods.md](../../docs/mods.md).

## Streamer mode

Streamer mode (Settings > Network Setup > Streamer Mode, `streamer.enabled`)
hides offensive words as stars wherever the game draws text that other
people or files wrote: the text chat's lines, players' names over their
heads, in the chat, in the kill feed, on
the scoreboards and in the lobbies, the server browser's games, the host's
notices in the console, map and mod names, and the text of a map's or mod's
own string lists, as well as the message boxes about mods and maps. It
changes only what this machine shows: the names others see, and what the
machines send each other, stay as they are.

The words come from Surge AI's rated list of English profanities, reviewed
for the game (`port/assets/text_filter`), in three groups, each with a level
that hides that severity and worse:

| Group | Setting | Default | What it has |
| --- | --- | --- | --- |
| SLURS | `streamer.slurs` | `"mild"` (all) | Slurs about race, ethnicity, nationality, religion, sexuality, gender and disability |
| SWEARING | `streamer.swearing` | `"strong"` | Swearing and sexual words; the mildest (damn, hell) show at `"strong"` |
| INSULTS | `streamer.insults` | `"off"` | Name-calling that is not a slur |

A word is found however it is dressed: in capitals or with accents, in
look-alike letters (Cyrillic, Greek, full-width, small capitals), in leet
(`0` for o, `@` for a, `ph` for f), with its letters stretched ("fuuuck"),
with punctuation between them (`f.u.c.k`), spaced out (`f u c k`, `fu ck`, though not across the
edges of other words: "push it" shows as it is),
and with characters the game does not draw (zero-width spaces, the menus'
`|` codes) between them. Each word may be found inside a name, at a word's
start, or only as a whole word, as fits it, and some words are never
hidden though a hidden one is inside them (Scunthorpe). `python3
tools/text_filter_terms.py --check "some text"` shows what would be hidden.

What it cannot catch: letters added into a word or its letters scrambled, new
spellings, a word split between two names or two lines, voice chat (mute a
player from the scoreboard, or set `audio.voice_volume` to 0), and pictures.
What you type is shown as you type it.

Your own words: `text_filter.txt` in the data root, with lines of `add
<word>` (hidden whenever streamer mode is on) and `allow <word>` (never
hidden), read when the game starts and when the settings change.

## Map checks

The game reads a map's tags straight into memory and uses them as its own
structures: every pointer, count, index and enum in them is the map's, and
the game writes values into tags as it runs. So before anything reads a
map's tags, the port checks every tag against a schema of its group
(`game/tag_schema_*.c`, read by `game/tag_validate.c`), and each structure
BSP as it loads:

- Every block and every piece of data must lie in the tags (or the BSP) and
  overlap no other. Otherwise the game refuses the map.
- A block with more elements than the game has room for is cut to the
  maximum. A tag reference that is not a tag of the right group becomes
  none. So do an index past its block and an enum past its values (or they
  become 0, where the game cannot take none). A string gets its terminator.
  Values that the game sets as it runs are reset.
- Checks that the schema cannot express run last: the BSPs' and the models'
  graphs, vertex and index buffers, and indices into other tags.

Each correction goes to `debug.txt`. The game's own maps need none.
`build/map_validate/map_validate [--strict] map.map...` runs the same checks
on map files without the game, and `tools/test_linux_port.py` runs it on
the maps in `assets/maps`. `python tools/x86_game_abi.py` builds it: a test
tool compiled in the game's 32-bit x86 ABI, which needs clang and the C
library's 32-bit files (`gcc-multilib` on Debian and Ubuntu, `lib32-glibc`
on Arch Linux) on 64-bit x86 Linux. Nothing 32-bit ships.
`map_validate --fuzz <runs> map.map` changes a few words of the tags at
random in each run. The checks must not crash or hang, and a map that they
let through must need no more corrections.

A map's scripts can call only the script functions that a map needs (the
allowlist in `hs/hs.c`). They cannot call the functions for files, the
saved state of the game, the console, debugging or cheats. A script that
calls one does not run. The developer console can call every function.

Halo Custom Edition maps get the same checks (those that need OpenSauce are
refused). Their own loader (`game/cache_file_formats.c`) reads them into
their tag cache at 0x40440000 and converts what Custom Edition lays out
differently, then the validator checks their tags and each of their BSPs as
it checks this build's maps, before the game converts their models, BSP
geometry and scripts. Put them with `bitmaps.map`, `sounds.map` and
`loc.map` in `custom_maps`, beside `maps`, or set `paths.custom_edition` to
a Custom Edition install; the map lists show them as CUSTOM SINGLEPLAYER and
CUSTOM MULTIPLAYER, played as campaign levels (alone, or as network co-op)
or as multiplayer maps by their scenario type, and `game.custom_edition =
false` refuses them. `map_validate` checks them too, with the resource maps
beside each map or in `--maps <folder>`. See
`docs/custom_edition_caches.md`.

Defensive checks stay in the game code too. An index into a tag block, the
tags or a tag's data that is out of range gets zeros (`tag_empty_data` in
`tag_files/tag_groups.c`), not other memory.

A map's name must be its file's: the cache file slots are found by the name
in the map's header, so a map file whose header names another map (a
renamed one) is refused, not copied again for ever. The `loading.tga` a map
pack may put in the maps folder is read only if it is an uncompressed 24-bit
picture of 320 by 240, the loading screen's texture.

A checkpoint (`savegame.bin`, in the profile's folder) and a core are
images of the game state's memory: with the data arrays' pointers to their
elements, the objects' memory pool's blocks and the references to them, and
the caches' procedures. Before one is taken, each of those is checked
against what the game made at startup (`game_state_image_accept` in
`saved games/game_state.c`): an image that does not match (a damaged or
crafted file) is refused, and the level starts over.
The menus that show whether there is one (Campaign, Choose Mission, Load
Game) find the checkpoint checked (its 20 MB summed against its checksum) on
a thread, as the main menu shows and again whenever the file changes
(`src/saved_game_check.c`), not as their screens open.
The Campaign menu's RESTART MISSION, and Choose Mission's RESTART on that
mission's card, ask first, then play the mission from its start at the saved
game's difficulty without loading it. Quitting writes the profile's saved
game from the last checkpoint; before a map's first checkpoint nothing is
written, so a restart left early keeps the saved game it would have
replaced.

The checkpoint a revert goes back to (`savegame.bin` in `z:\`) holds the
part of the game state in use, its allocations (18 MB of the 20 MB it has
room for). The game's thread copies it, and a thread of its own writes the
copy (`src/saved_game_writer.c`): beside the file, on the disk, then renamed
over it, so that the file is always a whole image, even if the game stops in
the middle of a write. A revert, and the next checkpoint, wait for the
write. It had been the game's thread's, in the middle of a frame: 20 MB,
which an M2 Mac takes 30 to 45 ms to write.

### Kept checkpoints

Every campaign checkpoint a solo game or a network co-op host saves is also
kept (#1443, `game/checkpoint_history.c`), in player 1's profile's
`checkpoints` folder: the same image, deflated (`.bin`: written after the
checkpoint's own file by the same thread, as `coopsave.bin` is), the co-op host's vehicle
homes (`.homes`, as `coophomes.bin`) or a solo game's BIGGER BATTLES
(`.battles`, as `bigbattles.bin`), and a label (`.label`: its level,
chapter title, difficulty, date and time, the players' names, the structure
BSPs the team had been in, and a 280 by 228 screenshot of the next frame
drawn, its middle cut to the menus' pictures' shape). A file's name is the
level's and the moment's: `a30_20261129_135409_1611.bin` (tick 1611). The
last 20 of each level are kept; a pinned one is kept for good. The 19 MB
image deflates to about 300 KB (some 50 ms on the writer's thread), and the
label with its screenshot is 190 KB, so a profile with all ten levels' last
20 holds about 100 MB. A
split-screen game, a demo's playback and the menus' pictures keep none.

Choose Mission's CONTINUE FROM... (the left trigger, L on the keyboard;
solo, and co-op's HOST) lists them by level, newest first, each with its
screenshot (`port/assets/menus/screens/checkpoints.xml`,
`game/checkpoint_menu.inc`). One chosen plays its mission at its difficulty
and loads as the map starts, as CONTINUE loads `savegame.bin` (solo) or
`coopsave.bin` (the co-op host: `game/network_coop.c`'s
`network_coop_game_started`, no network message of its own). Any players
may continue it: a co-op one solo (the saved partners leave), a solo one in
co-op, and one saved with player B by C and D (NETCODE.md, co-op). A label
of another build's saved games' layout, or one whose image is missing, is
listed as unavailable, with the reason, and never loaded.

In a co-op level, the host's Host Controls has CHECKPOINTS... (its GAME
tab; the console's `host_controls checkpoints`): the same screen, of this
level's kept checkpoints alone, newest first. REVERT TO THIS, pressed twice,
takes every machine back to the one chosen, as the pause menu's Restart at
checkpoint does (`network_coop_restart_at_kept`), with the players now; PIN
keeps one (the last checkpoint, chosen as it opens) for good. Clients have
neither.

## 64-bit ARM

`ninja linux_arm64` builds the game for 64-bit ARM Linux. It was tested on
a Steam Frame (SteamOS, Adreno 750 with Mesa). Enter it on a 64-bit ARM
computer: on such a computer, `ninja` without a target builds it.

| Result | Item |
| --- | --- |
| `build/linux_arm64/halo` | The game, an AArch64 executable |
| `build/linux_arm64/libSDL3.so.0` | SDL 3.4.16. The game finds it next to the executable (in `lib/openh1` in the release, `OpenH1-Linux-ARM64.zip`: "Packaging"). |
| `build/linux_arm64/SDL3-LICENSE.txt` | The license of SDL |

The game data, the settings, the saved games, the controls and system link
are the same as on 64-bit x86, and so is the renderer: Vulkan 1.3, in the
host. Linux arm64, Linux x86-64, Windows, macOS and Android machines can
play in the same game.

What the Linux builds (each a guest build) do not have yet, as the guest
reaches SDL only through the host's imports (`host/host_imports.list`),
which do not include what they need: the window's icon, and the names of
gamepads in the log.

### Requirements

As in "Requirements" above. The option `--linux-arm64-cc` of `configure.py`
selects a different clang for the host and the guest, which then needs the
`arm64_32` target, `ld.lld`, `llvm-ar` and `llvm-objdump`. `configure.py`
downloads the build's sources to `build/linux_arm64/third_party`. The
release builds of GitHub Actions are built on Ubuntu 22.04 (the
`linux-arm64` job), and use glibc 2.35 or later.

### How it operates

Recent 64-bit ARM processors (the Steam Frame's, for example) cannot
execute 32-bit ARM code, and few distributions have 32-bit ARM libraries
(SDL3, Mesa). Thus this build operates as the Android port does: the game is
ILP32 AArch64 code, a guest image in a 64-bit process. Refer to "How the
port operates" in [port/android/README.md](../android/README.md#how-the-port-operates).

- The guest image is the image of the Android build
  (`generate_guest_image` in `tools/android_build.py`, for the architecture
  `ARM64_32` of `tools/guest_arch.py`), with the desktop code paths of the
  platform layer. `tools/linux_guest_build.py` builds it and the host; each
  of its builds (`LINUX_GUESTS`) is for one architecture. The guest code has
  `HALO_GUEST` (and `HALO_ARM64_GUEST`, `HALO_GUEST_MACHO`) and
  `HALO_VULKAN`, not `HALO_ANDROID`.
- The host is the Android host (`port/android/host`) as a Linux executable.
  `host/host_main.c` replaces its `host_main.c` and `host_touch.c`; what
  both entry points do is in its `host_common.c`. The host's log is the
  standard error stream, as is the report of a crash (the registers and
  the frame chain). The executable contains
  the guest image (`host/guest_image.S`). The guest gets the variables of
  the environment that it reads (the `HALO_` settings, `HOME`, the XDG
  folders), so the `HALO_` settings operate.
- The desktop code paths use more of SDL than the Android app:
  `host/guest_desktop.c` and `host/host_desktop.c` supply it, and
  `host/host_imports.list` lists their imports. The guest does SDL's
  threads, mutexes, atomic values, files and `SDL_GlobDirectory` itself.
  The host does the windows, the displays, the 2D renderer, the dialogs
  and the downloads of the self-updater (`src/posix_update.c`).
- The renderer is Vulkan's, in the host ("The renderer's command stream",
  below, and [the Vulkan README](vulkan/README.md)).
- The host keeps the GPU driver from the kernel's `trace_marker`
  (`src/posix_trace_marker.c`, under "The platform layer" below): on the
  Steam Frame, its markers took the game from the headset's 72 Hz to about
  50 frames a second.
- The guest's memory is the low 4 GB of the process. With
  `configure.py --guest-base`, it is at a base that the host chooses: each
  guest address is an offset from a base register, which every memory
  access of the guest adds (`tools/guest_base_register.py`;
  `android/host/host_memory_base.c`).
- The guest's 4 KB pages operate on kernels with larger pages (16 KB or
  64 KB, as some ARM kernels have), in either case: the host keeps each
  guest page's protection, and the write tracking and the vertex mirror
  work in the kernel's pages (refer to "Pages of 16 KB" in
  [port/android/README.md](../android/README.md#pages-of-16-kb)).

### The renderer's command stream

The renderer's backend runs on the 64-bit host, not in the guest. The
game's renderer is in two halves (`src/xgpu_backend.h`): a front end that
knows the Xbox's Direct3D, and a backend that drives the GPU. The front
end's calls go to a command stream instead of a backend in the guest
(`src/xgpu_stream.h`). The guest writes each call
as a record into a ring in its own memory (`src/xgpu_stream_encode.c`), and
one host call each frame hands the frame over. A thread of the host plays
the records into a backend of the host: Vulkan on Linux and Android, Metal
on macOS (`android/host/host_render_stream.c`, whose `host_render_backend`
is the table of a backend's functions). It does so while the game goes on
to the next frame, so the GPU driver's work leaves the game's thread, and
no graphics call crosses from the guest to the host.

- The records hold only fixed-width integers and floats, alike in the
  ILP32 guest and the 64-bit host. Guest data in them is a guest address,
  which the host reads in place.
- Data that the game rewrites before the GPU reads it is copied into the
  ring: streamed vertices, indices, immediate mode, constants, uniforms,
  the mirror's writes, the dynamic lights. Data too large for the ring (an
  eighth of it) is copied into a buffer of its own, which is freed when
  the host is done with it. Textures and palettes are read where they are,
  as on the Xbox, whose GPU reads the game's memory a frame behind.
- Pipeline keys and vertex layouts are sent once, then named by a
  number. Draw states, textures and vertex inputs are sent when they
  change. A busy frame is a few MB, most of it streamed vertices.
- The game waits only when the ring (32 MB) is full, or when two frames
  are not done yet: the GPU draws one frame while the host's thread plays
  the next, and the game writes the third.
- The calls whose answer the front end needs now are answered without a
  wait. The capabilities and the VR mode's sizes are answered once, at
  start-up. A pipeline that cannot be made is reported a frame later. The
  visibility tests' counts are written into the guest's memory by the
  host. A screenshot waits for the frame's end; the Screenshot key's is
  written by the host (`XGPU_STREAM_SCREENSHOT`).
- In the VR mode, the host submits the frame to OpenXR as it plays the
  frame's last record: the moment to take the newest head pose.

- Textures are the host's to read and cache (`vulkan/xgpu_vulkan_textures.c`;
  the decoding, `src/xbox_texture_decode.c`, is every backend's). The
  high-res replacements (the HUD's, the menus' art, the high-res text) are
  images: their pixels in the game's memory (`src/xgpu_images.c`), which a
  texture stage names in the Xbox texture's place. The game's thread only makes
  an image of pixels made ahead on other threads: the menus' art
  (`port/assets/menus`) is decoded ahead of the screens that draw it (those
  the screen shown opens: `pc_menu_screen_shown` in `game/menu_tags.c`), the
  menus' pictures of ui.map's drawn larger are upscaled on a thread
  (`src/xbox_textures.c`, the original drawn until they are). The high-res
  text's glyphs are distance fields baked with the build, and any other is
  made on the game's thread as it is first drawn, into an atlas that only
  gains glyphs where nothing drawn is, and that starts over as a new image
  (`src/text_hires.c`).

Every build uses it: the Linux builds, Windows and Android with the Vulkan
backend (`vulkan/`, its [README](vulkan/README.md)), and macOS and iOS with
the Metal backend (port/macos/README.md, "Metal"). On Linux:

- The host builds the Vulkan backend (`tools/vulkan_build.py`), with the
  texture decoding.
- The guest makes the window (`src/sdl_platform.c`) and hands it to the
  host (`host_vulkan_window_open`; `vulkan/guest_vulkan.c`,
  `vulkan/host_vulkan.c`): the host makes its Vulkan surface and swapchain,
  and its render thread draws and presents the frames, with the present
  mode that `display.vsync` chooses ("The window" in
  [the Vulkan README](vulkan/README.md)).
- The VR mode (`--vr`): OpenXR's calls that use the Vulkan device (the
  session made, the swapchains' images acquired and released, the frame
  begun and ended) are made on the render thread (`host/host_vr.c`,
  `host/host_vr_stream.c`, `vulkan/host_vulkan_vr.c`); the game's thread
  waits for the runtime's frames and locates the head and hands. What the
  frame's composition reads of `src/vr.c` and `src/vr_visor.c` (the scope,
  a cockpit's display, the vignette, the visor, the rim) comes as a record
  before it, as do the gaze for the foveation, the poses the eyes are
  drawn from (the late latch: "VR", "How it operates") and the layers the
  game submits; what `vr.c` sets as the frame is drawn (the eyes' transforms, the
  sky, the feed, the tint) are records in their order. The host ends each
  frame as it plays its last record. The screenshots of the eyes, the HUD
  and the scope are the host's.
- At exit the guest has the host play the frames submitted (the last one
  shown, the VR mode's ended).
- The visibility tests' counts are what the GPU has written by the end of
  the frame the host plays. The game's next frame reads them while the
  host plays its frames, so they can be a frame older or newer than those
  of a backend in the game, whose own depend on the frame's pacing. Each
  count is written with the number of the test it is of (the front end
  numbers the tests, `d3d8_visibility_test_number`, and
  `D3DDevice_GetVisibilityTestResult` gives the number as the time stamp),
  so that the game takes a slot's count only once it is of its own test:
  each lens flare is tested in a slot of its own (`rasterizer_lights.c`).

`tools/test_render_stream.py` tests the stream with a backend of its
own.

## 64-bit x86

`ninja linux_x86_64` builds the game as a 64-bit x86 Linux executable. It
is the default build of a 64-bit x86 computer. It runs the game as the
64-bit ARM build does, as a guest image of 32-bit-pointer code in a 64-bit
process: here x32 code, the x86-64 instruction set with 32-bit pointers. It
needs no 32-bit libraries or drivers.

| Result | Item |
| --- | --- |
| `build/linux_x86_64/halo` | The game, an x86-64 executable |
| `build/linux_x86_64/libSDL3.so.0` | SDL 3.4.16. The game finds it next to the executable (in `lib/openh1` in the release, `OpenH1-Linux.zip`: "Packaging"). |
| `build/linux_x86_64/SDL3-LICENSE.txt` | The license of SDL |

The game data, the settings (`config.toml` in the game's folder), the
saved games, the controls and system link are the same as in the 64-bit
ARM build, and so is the renderer: Vulkan 1.3, in the host. The game is
computed with the same code and options as in the other builds (SSE
arithmetic, no fused multiply-add, the vendored musl maths); its
`long double` is a `double`, as MSVC's is.

### Requirements

As in "Requirements" above. The guest is compiled for x32
(`x86_64-linux-gnux32`). The option `--linux-x86-64-cc` of `configure.py`
selects a different clang for the host and the guest, which then needs the
x32 target, `ld.lld`, `llvm-ar` and `llvm-objdump`. The kernel's own x32
support is not needed: the guest never calls the kernel itself.
`configure.py` downloads the build's sources to
`build/linux_x86_64/third_party`. The release builds of GitHub Actions are
built on Ubuntu 22.04 (the `linux-x86_64` job), and use glibc 2.35 or
later.

### How it operates

As "How it operates" under "64-bit ARM", with these differences:

- The guest is compiled by clang for x32 (`X32` in `tools/guest_arch.py`),
  which writes ELF objects itself: no assembly is converted. Its C library
  is musl with `guest/libc/arch/x32` of `port/android`: musl's x86 bits,
  with the guest's own types and system calls, as for `arm64_32`.
- The guest image is linked at `0x70000000`, below 2 GB, not above the
  Xbox memory (`0x80000000` to `0xA0000000`) as on AArch64: x32's static code addresses
  its own symbols with 32-bit values that are sign-extended, which cannot
  reach 2 GB or more. The Xbox memory above it is reached through
  registers, and its addresses compute with 32-bit wraparound, as on the
  Xbox.
- The Xbox memory is 512 MB, as on every build, with the desktop builds'
  256 MB texture cache, all of it for every map, and their 16 MB sound
  cache, which Custom Edition maps need (`halo_port_capacity.h`). The
  64-bit ARM build and Android give an Xbox map 22 MB of the texture cache
  and keep the Xbox's 4 MB sound cache.
- The guest calls the host's functions through import stubs that jump
  through a table of 64-bit addresses. The host's functions read pointer
  arguments as 64-bit registers, and x32 code passes them zero-extended,
  which `tools/test_host_units.py` tests (`x32_boundary_test.c`). The host
  passes the guest its own arguments zero-extended in turn
  (`host_call_guest`). An argument after the sixth is on the stack, in an
  8-byte slot, where clang's x32 code also writes a pointer zero-extended;
  as only the registers are tested, such an argument is kept a 32-bit or
  64-bit integer, never a pointer (`tools/check_host_imports.py`).
- The thread pointer (`%fs`) belongs to the host's glibc. The guest's
  thread-local variables are emulated, and the build stops if the image
  uses `%fs` or `%gs`, or has thread-local storage
  (`tools/guest_image_check.py`).
- The image needs no runtime library (`libgcc` or compiler-rt): x86-64 has
  every operation that its integers and floats need, and the link stops if
  that changes.
- The host is a position-independent executable, which leaves the low 4 GB
  of the address space to the guest.

## Vulkan

Both Linux builds draw with the Vulkan renderer (`vulkan/`), in the host,
as Android does. A GPU and driver with Vulkan 1.3 are needed; the rest of
what the driver must have, and the renderer's own variables, are in
[the Vulkan README](vulkan/README.md). With `--vr` the build has the VR
mode, through OpenXR's `XR_KHR_vulkan_enable2` ("VR").

It draws everything the renderer has: the enhanced dynamic lights, FXAA and
SMAA, and the clears of some of a target's colour channels (a fog screen's,
and a split screen's windows' ends, clear alpha alone). It takes the
graphics' debugging settings: `debug.gpu_stats`, `debug.gpu_dump_shaders`
(SPIR-V), `debug.gpu_validation` (the validation layers; `debug.gl_debug`
is its old name) and `debug.texture_dump_directory`.
`debug.gpu_debug_expression` is Metal's alone, and does nothing with Vulkan.

## VR

`python3 configure.py --vr`, then `ninja` (`ninja linux_x86_64` or
`ninja linux_arm64`), builds the computer's Linux build with a VR mode: the
game plays in an OpenXR headset, in stereo, with the head tracked in 6
degrees of freedom. It was made on a Steam Frame with SteamVR. The VR build
draws with Vulkan, as every Linux build does, and gives the runtime its
Vulkan device through `XR_KHR_vulkan_enable2`, the only binding it has
([the Vulkan README](vulkan/README.md)). Without `--vr` the build has no
VR mode. It needs no OpenXR package, as it
loads the active runtime itself (or a `libopenxr_loader.so.1` where there is
one). Configuring it downloads the OpenXR SDK's four headers (to
`build/<build>/third_party/openxr`, checked against their SHA-256 in
`tools/linux_guest_build.py`).

To play, start SteamVR, then start `halo` (`bin/openh1` in a release; from a terminal of the headset's
desktop session, or as a non-Steam game in Steam). Without a runtime or a
headset the game plays flat, in its window. `vr.enabled = false` (or
`HALO_VR=0`) plays flat too.

On a PC, the releases have the 64-bit x86 VR build,
`OpenH1-Linux-VR.zip`, beside the one without VR
(`tools/ci_build.py linux_x86_64 release --vr`): unpack it to a folder of
its own, with the maps ("Start the game"), and start `bin/openh1`. It
updates itself to the release's VR build, never to the other. The build
without VR has no VR mode, and the VR build starts the
runtime (SteamVR's server) whenever it starts, so it is a download of its
own. For the Steam Frame, the releases have the 64-bit ARM VR build as the
Frame's package, `OpenH1-Steam-Frame.zip`
(`tools/ci_build.py linux_arm64 release --vr`, which runs
`tools/frame_package.py --zip`). On the Frame the VR build updates itself
to the release's package, through its launcher ("On the Steam Frame" in
"Updates"); or install a new one with its `install.sh`, or
`tools/frame_install.sh` (below).

### Steam Frame

On the Frame, the game is in `~/apps/halo-vr/`, and Steam starts it
through a shortcut (a non-Steam game) to the launcher there,
`halo-vr.sh` (`port/linux/frame/halo-vr.sh`, whose comments list the
environment it gives the game). On the Frame itself, in desktop mode:
download the latest release's package, unzip it and open `install.sh` in
it (port/linux/frame/README.md): it installs the game, asks for the maps,
and adds it to Steam with its library artwork. From a computer with SSH to the Frame,
the latest release's package
([OpenH1-Steam-Frame.zip](https://github.com/OpenH1/goath1/releases/latest/download/OpenH1-Steam-Frame.zip)):

```sh
tools/frame_install.sh --package OpenH1-Steam-Frame.zip <frame>
```

or one built here:

```sh
python3 configure.py --vr && ninja linux_arm64
python3 tools/frame_package.py
tools/frame_install.sh <frame>
```

- `tools/frame_package.py` makes the package, `dist/halo-vr-frame/` and
  `dist/halo-vr-frame.tar.gz`: the game, `libSDL3.so.0`, `halo-vr.sh`,
  `install.sh` (`tools/linux_install.sh`, the Linux release's installer:
  "Steam Deck"), `brokers.txt` (without which internet play finds no
  games), the menu entry (`openh1.desktop`) and its icon (`openh1.png`),
  Steam's library artwork for OpenH1 VR (`steam-<kind>.png`), a README
  (`port/linux/frame/README.md`: install, update, uninstall, the files),
  the libraries' licenses, `VERSION` (the commit) and `SHA256SUMS`. It
  takes the game from `build/linux_arm64` (`--build` names another), and
  stops if the game is not the VR build, or needs a library that
  neither the package nor SteamOS has. `--zip <file>` also writes it as a
  zip (the `halo-vr-frame` folder, with the files' modes), as the release's
  `OpenH1-Steam-Frame.zip`.
- The package's `install.sh`, opened on the Frame, installs the package
  it is in into `~/apps/halo-vr/`, as the Linux release's does its tree
  ("Steam Deck": one script, `tools/linux_install.sh`, with a small part
  of its own for each package). It refuses while the game runs
  (`pgrep -x halo`), checks the package against its `SHA256SUMS`, and
  never starts the game. Each file that differs goes in as `<name>.new`,
  checked, and once all are, each takes its name (a rename, so a stopped
  install leaves the old game whole). The replaced `halo`,
  `libSDL3.so.0` and `halo-vr.sh` are kept as `<name>.prev` (the last
  only): `mv halo.prev halo` goes back. Files an earlier package had and
  this one has not are removed; `brokers.txt` is replaced. It prints what
  changed (and the commits, from `VERSION`). It never touches
  `config.toml`, `halo-vr.env`, the maps, the logs or the saved games.
- `tools/frame_install.sh <host>` (`--package` for another package, a
  folder, the `.tar.gz` or a release's `.zip`) does the same from a
  computer, over SSH: it copies the package and the repository's
  `tools/linux_install.sh` to a folder of the Frame's `/tmp`, runs it
  there with `--batch` (no questions, and no `steamos-add-to-steam`,
  which needs the Frame's own session), then deletes the folder.
  `--local <folder>` installs into `<folder>/apps/halo-vr` instead, the
  folder standing in for the Frame's home (to test the script).
- The Steam shortcut: the install writes the menu entry
  `~/.local/share/applications/openh1-vr.desktop` (the package's
  `openh1.desktop`, named OpenH1 VR, with its `openh1.png`), and, opened
  on the Frame, asks the running Steam to add it (SteamOS's
  `steamos-add-to-steam`) when Steam has no shortcut to the launcher (in
  `~/.local/share/Steam/userdata/*/config/shortcuts.vdf`, which the
  install only reads: Steam rewrites it while it runs, which on the Frame
  is always). Otherwise it prints how to add it on the Frame: in Steam's
  desktop mode, Games > Add a Non-Steam Game to My Library, OpenH1 VR,
  Add Selected Programs.
- The shortcut's library artwork: the package's `steam-<kind>.png`, put
  in Steam's grid folder under the shortcut's app ID, as on a Steam Deck
  ("Steam Deck"), once Steam has the shortcut. A running Steam may not
  show it until it restarts.
- The maps go in `~/apps/halo-vr/maps` (or `paths.data`); the install
  says so when there are none. Opened on the Frame, it first asks for the
  disc's maps folder (`kdialog`) and copies its `.map` files. Or put the
  disc image in the Frame's Downloads: the game's first start, in the
  headset, finds it and copies its maps ("Game data").
- Settings of your own for the launcher (`HALO_*=value` lines) go in
  `~/apps/halo-vr/halo-vr.env`, which updates keep, or in the shortcut's
  launch options in Steam (`HALO_VR=0 %command%`).
- Started from Steam, the game's output (and a crash's backtrace) is in
  `~/apps/halo-vr/halo-vr.log`, the previous run's in `halo-vr.log.prev`;
  its log is `debug.txt` beside the maps.

### SteamVR on a desktop PC

Before its window opens, the game asks the runtime whether it offers
`XR_KHR_vulkan_enable2` (`host_vr_probe`): the runtime then chooses the
Vulkan device, which the host's renderer takes. A runtime without it gets
no session: the game says so in its log (`vr: the OpenXR runtime has no
Vulkan binding`) and plays flat. The window stays hidden while the headset
shows the game; if the session cannot be made after all (no headset, the
runtime's compositor failing), the game says so in its log, shows the
window and plays flat in it.

`tools/vr_test/openxr_probe.c` loads a runtime as the game does and lists
its extensions and whether it has a headset; its comment says how to build
it. `openxr_probe --extensions-only <manifest>` does not start the runtime;
without it, the probe goes on to `xrCreateInstance` and `xrGetSystem`
(which start SteamVR's server).

What it found with SteamVR 2.18.3 on x86-64 Linux (CachyOS, KDE Plasma on
Wayland, an RTX 4090 with NVIDIA 615.78, `steamxr_linux64.json`, October
2026), with no headset connected, when the VR build still drew with OpenGL
(through EGL's binding, `XR_MNDX_egl_enable`), before it drew with Vulkan:

- The runtime offers 41 extensions, `XR_KHR_opengl_enable` (12) and
  `XR_MNDX_egl_enable` (2) among them. It also offers `XR_FB_display_refresh_rate`,
  `XR_KHR_composition_layer_depth`, `XR_EXT_eye_gaze_interaction`,
  `XR_VALVE_frame_controller_interaction` and `XR_MND_headless`, but not
  `XR_KHR_composition_layer_cylinder`: the visor's HUD is a quad, curved in
  its image (`vr_visor.c`). Listing them needs neither SteamVR running nor a
  headset.
- Without a headset `xrCreateInstance` fails (`XR_ERROR_RUNTIME_FAILURE`),
  not `xrGetSystem`: the runtime starts `vrserver`, which refuses the
  connection (`VRInitError_Driver_WirelessHmdNotConnected` in
  `vrserver.txt`, the Frame's `vrlink` driver having no headset).
- SteamVR's null driver gives a headset to test with. It is a setting
  (`steamvr.vrsettings`: `"driver_null": { "enable": true }` and
  `"steamvr": { "forcedDriver": "null" }`), which a configuration folder of
  its own can hold without changing the user's: an `openvrpaths.vrpath`
  in `$XDG_CONFIG_HOME/openvr` naming that folder as `config` (and a `log`
  folder), with `XDG_CONFIG_HOME` set for the game alone (and `HOME` with
  links to `~/.steam`'s `root`, `sdk32`, `sdk64`, `bin32` and `bin64`, which
  SteamVR's launchers look for there: SteamVR still runs from the user's
  Steam folder, and may write its logs and caches there). With it, the
  game's instance is `SteamVR/OpenXR 2.18.3`, its system
  `SteamVR/OpenXR : null`, and its OpenGL context of then (OpenGL 4.5,
  EGL's, under XWayland) met the runtime's requirements (OpenGL 4.3 to
  4.6).
- With the null driver the session does not open: `xrCreateSession` fails
  (`XR_ERROR_RUNTIME_FAILURE`) and the game plays flat. SteamVR's compositor
  on Linux shows a headset only in direct mode, on a display of its own,
  even the null driver's: it looks for one through RandR and Vulkan's
  display extensions (`VK_EXT_direct_mode_display`,
  `VK_EXT_acquire_xlib_display`), or, under Wayland, leases one from the
  desktop (`wp_drm_lease_device_v1`), and with none, stops (`CHmdWindowSDL:
  VR requires direct mode`, `VRInitError_Compositor_CannotDRMLeaseDisplay`
  in `vrcompositor.txt`). It opens no window on the desktop for the null
  headset, and a virtual display (`IVRVirtualDisplay`) does not change that.
- A driver whose headset takes the frames itself, in driver direct mode
  (`IVRDriverDirectModeComponent`, as streamed headsets' drivers do), needs
  no display: `tools/vr_test/steamvr_driver.sh` (`tools/vr_test/README.md`)
  runs SteamVR with such a driver of the tests', with settings and logs in
  a configuration folder of its own (the user's SteamVR settings untouched;
  Steam's own folder may get logs and caches), and stops what it started
  however it ends. With it the game's session opens and reaches FOCUSED. SteamVR
  asks the driver for 2268x2520 swap images (its 150% of the driver's
  1512x1680) and recommends the game 1852x2056 eyes. Each frame comes to the
  driver as two layers: the game's eyes as it drew them, and SteamVR's
  system layer, where SteamVR draws the game's quad layers (the visor's HUD
  panels, which SteamVR's OpenXR runtime makes overlays) over a clear
  image. A headset that holds perfectly still goes into standby after some
  seconds, and the game's session to VISIBLE and SYNCHRONIZED, its frames no
  longer shown: the driver sways it by a tenth of a millimetre.

What was measured on x86-64, an RTX 4090, the head turning, fixed
foveation, a release build, 90 Hz (11.1 ms a frame), with the OpenGL
renderer the VR build had then (not yet measured again with Vulkan):

- With SteamVR and the test driver, at 1852x2056 eyes. The game's CPU time
  includes `xrEndFrame`'s 2.5 ms; SteamVR's "ApplicationTime" is its own
  measure of the game's frame (`vrcompositor.txt`); its compositor, in
  driver direct mode, takes 0.1 ms of CPU and measures no GPU time of its
  own (`GetFrameTimings`); "Total GPU" is the GPU's time for all of a frame.

  | Level | The game's time a frame (CPU) | SteamVR's ApplicationTime (CPU / GPU) | Total GPU | Late frames |
  | --- | --- | --- | --- | --- |
  | a10 | 4.5 ms | 2.4 / 6.0 ms | 5.6 to 7.1 ms | 0 of 300, none dropped or reprojected |
  | b30 | 6.6 to 6.8 ms | 4.6 / 8.1 ms | 8.4 to 9.5 ms | 0 of 300, none dropped or reprojected |

The game kept 90 Hz on an RTX 4090 with room to spare. A headset's own
latency and its display are not in these.

### Controls

The Steam Frame's controllers are the halves of an Xbox controller:

| Controller | Game |
| --- | --- |
| Left stick | Move (click: crouch) |
| Head | Crouch: crouch in the room, and the game crouches (`vr.physical_crouch`) |
| Right stick, left and right | Turn: in steps (`vr.turn = "snap"`) or smoothly (`"smooth"`) |
| Right stick click | Zoom: a window about the reticle (`vr.scope_view = "smartlink"`), or a raised scope's magnification (`"eye"`): below |
| Head | Look |
| Right controller | Aim: it holds the weapon, and the reticle shows where it points (`vr.aim = "controller"`). With `vr.aim = "head"`, the head aims and the reticle stays in the middle of the view. |
| Left controller | The left hand, where the controller is; the left grip closes it (`vr.hands`). The right index finger lies off the right trigger until your finger touches it, then rests on it and pulls with it ("The trigger finger", below). |
| Right trigger, left trigger | Fire, throw a grenade (the left trigger only with `vr.grenade_throw = "both"` or `"button"`: by default the hand throws, below) |
| A, B, X, Y | Jump, melee, action and reload, switch weapon |
| Left grip, the left hand on a long gun's foregrip | Aim it with both hands, along the line from the right hand to the left (`vr.two_handed`) |
| A swing of the right controller: hard, or softer with the right grip held | Melee (`vr.melee_gesture`, below) |
| The right hand over the right shoulder or at the right hip, gripping | Draw the weapon carried there (`vr.holsters`, below) |
| The sniper rifle's or the pistol's scope raised to an eye | Look through it, magnified (`vr.scope_view = "eye"`, below) |
| The left hand gripping at the left hip and pushing what it took into the weapon (the right stick pushed down ejects the magazine first, if you like) | Reload by hand: take another magazine, the one in the weapon ejecting itself, and push it in (`vr.manual_reload`, below) |
| The left grip held, the left hand drawn back and swung, the grip let go | Throw a grenade where the hand threw it, as hard as it did (`vr.grenade_throw`, below) |
| Beside an overturned vehicle, both hands low gripping it, then lifted together | Flip it (`vr.vehicle_flip`, below; X reloads there) |
| The right hand reaching down to a weapon on the ground, gripping | Pick it up, or swap the one in hand for it (`vr.grab_world`, below; X held as ever) |
| Either hand pushed into a control (a door's panel, a bridge's, a lift's) | Press it, as X (`vr.grab_world`, below; X as ever) |
| Left bumper, right bumper | Flashlight, switch grenade |
| D-pad (left controller), View, Menu | The menus' d-pad, Back (scoreboard; in Glassed the map, and the scoreboard on a tap and then a hold), Start (pause) |
| Both grips, held | Recentre: the head's place and heading become the player's eye and facing (not while the left hand holds a foregrip, nor while the hands hold a vehicle to lift it, nor on a Ghost's handlebars) |
| Both grips on a Ghost's handles, turned as a bike's | Steer it, its guns aiming where the bars point (`vr.ghost_steering`, below) |
| Both grips on a Warthog's wheel, turned as a car's | Steer it (`vr.warthog_steering`, below) |
| Driving, the hands off the handlebars or the wheel: either stick pushed sideways | Steer (the Ghost, the Warthog); in the Scorpion, the left stick turns you and the aim, which it drives toward. The left stick's forward and back throttle as ever |
| A gamepad's Back (View), held 1 s | Recentre, as both grips do |

Other controllers that SteamVR maps to the Touch layout operate as well
(the grips as the bumpers).

#### Left-handed (`vr.dominant_hand`, `vr.swap_sticks`)

`vr.dominant_hand = "left"` (VR Display's DOMINANT HAND: LEFT) puts the
weapon in your left hand, and all that the right hand does above the left
does, and the other way round: the left trigger fires, its touch lays the
index finger on it, the left controller aims (the reticle, the shot, the
smart-link's view, a scope raised to your left eye) and swings to melee, and
the left grip draws from the holsters, which are on your left (a long gun
over your left shoulder, a pistol at your left hip). The right hand holds a
long gun's foregrip, takes magazines from your right hip (the rocket
launcher's tubes from behind your right shoulder) and pushes them in, and
throws the grenades (the right trigger with `vr.grenade_throw = "both"`). The
haptics are swapped with the hands, the game's rumble too (the weapon's in
the left controller).

- The first-person weapon and both hands are drawn mirrored, a left hand
  holding a left-handed weapon (the game's models are right-handed): the
  weapon in the left hand, the right hand on its foregrip, the arms from
  the shoulders on their own sides, the magazine and its well, the trigger
  and the finger on it mirrored with it. The assault rifle's counter reads
  as it does (its digits and its compass the right way round); the other
  marks on its display are mirrored.
- The sticks swap with the hand (`vr.swap_sticks = "auto"`, VR Display's
  SWAP STICKS): the right stick moves (its click crouches) and the left
  turns, its click zooms and pushed down it ejects the magazine.
  `vr.swap_sticks = "no"` keeps the left stick moving, `"yes"` swaps them
  for a right hand too.
- The buttons stay where they are, as the game's prompts name them: A and
  B on the right, X and Y, the d-pad and View on the left, the bumpers.
- A vehicle's handlebars and wheel are held by both hands as ever, each
  hand on its own side's handle; a turret fires with the left trigger and
  aims where the left controller points.
- Not with `vr.aim = "gamepad"`, where the controllers are a gamepad's
  halves (the gamepad's own STICK LAYOUT swaps its sticks).
- SteamVR's dominant hand for the game (its per-application setting) is not
  read: OpenXR, which this build uses, does not expose it (SteamVR gives it
  to OpenVR applications alone), so the setting says.

#### The trigger finger

The Steam Frame's triggers sense a finger on them (capacitive touch), as
the Touch's do, besides how far they are pulled (analog, 0 to 1). The right
index finger on the weapon follows yours: off the trigger it lies straight
along the right side of the weapon, out of the guard, as you keep a finger
off a trigger; touch the trigger and it comes to rest on it (in about
0.08 s), and it pulls as far as you pull, the weapon's trigger going back
with it (`vr_hands.c`, each weapon's own curls). A trigger pulled at all
holds the finger on it, whatever the touch says. A controller whose
trigger senses no touch (the runtime binds none) leaves the finger resting
on the trigger, as before; the log says which (`vr: the right trigger
senses ...`).

The Frame's controllers are bound through Valve's interaction profile,
`/interaction_profiles/valve/frame_controller_valve` as Valve documents it
(and `/interaction_profiles/valve/frame_controller`, as this build named it
first, for a runtime that has that one), with `trigger/touch` on each
hand; other controllers through the Touch's, which has it too. The log
names the profile the runtime chose for each hand (`vr: right hand: ...`).

#### Meleeing with a swing (`vr.melee_gesture`)

Whack with the weapon in your right hand, as you would with a real one: a
hard swing in any direction (sideways, down, forward, the butt or the body
of the gun leading) melees, as B does (B still melees too). With the right
grip held, a softer swing will do. A melee that lands on anything (a body,
a wall, the ground) knocks the right controller.

- Hard: the hand faster than 2.6 m/s; with the right grip squeezed, faster
  than 1.8 m/s. Either for at least 10 cm, 40 ms and three frames of the
  swing (a twitch, or the tracking jumping when it finds the controller
  again, is none).
- One melee a swing: the hand must slow down (below 1 m/s) before the next
  swing melees, and no sooner than 0.6 s after the last.
- What is not a swing: the hand carried by your body or your head (a quick
  turn to a new target, a step, crouching: its speed from your head, as it
  moves and turns too, is less than half its own), aiming (a sweep to a new
  target is slower than a whack), and, the grip open as it begins, a hand
  going back toward your body (drawing back, reaching to your hip or over
  your shoulder for a holster, to grip there).
- A swing past a holster or through one is a swing, whatever the right
  grip does. A holster claims your hand only when you squeeze the grip in
  it, the hand all but still there (slower than 2 m/s, and not in a swing
  that has melee'd): that is a draw (or a grip on an empty holster), and no
  swing melees while that grip is held, nor half a second after a draw,
  nor the swing that brings the drawn weapon out, however long your hand
  waits there. A grip squeezed by a swing passing through draws nothing,
  nor does a grip held since before (a draw is a squeeze at the holster).
  Held through a fast reach to a holster, the grip makes that reach a
  swing: reach with it open, as a draw is.
- Nor while your left hand throws a grenade (its swing and its release) or
  holds a magazine, or for 0.4 s after (the throw's swing, the reload's
  push). Holding a grenade before the throw does not keep the right hand
  from meleeing.
- The right grip's other use: with the left grip, it recentres (held both
  for 0.75 s; a whack is far shorter). It closes no hand: the right hand
  holds the weapon.
- Only on foot, in play (not in a vehicle, the menus or a cinematic), with
  the controllers aiming (not `vr.aim = "gamepad"`). The swing presses the
  game's B, so it melees as B does in a network game too (the host is told
  of a melee as of a press of B).

`debug.vr_melee_log = true` logs the swings that did not melee too: how
fast and how far each went, and why (too slow, a holster, a throw...); the
thresholds are named constants at the top of `src/vr.c` (`MELEE_*`).

#### Aiming with the controller (`vr.aim = "controller"`)

The reticle is where the right controller's line meets the world (as far
as what it is on, in both eyes), and the shot goes there: the game fires
from its own eye (the Master Chief's, crouched or not, which is not where
your hand is), so it is aimed from its eye at the point the reticle is on.
The reticle turns red, and the bullets' own autoaim helps, as the game
judges them from its eye along that aim. At any range, held low and to
the side, after a step in the room away from the game's eye or in a
vehicle's seat, what the reticle is on is what you hit.

- A reticle nearer than 1.5 m (a wall at arm's length) aims at the point
  1.5 m along your line, as the game's aim would swing about wildly
  otherwise as the line crossed edges near and far: the shot meets so near
  a wall within a few centimetres of the reticle anyway.
- As the line moves from something near to something far, the reticle
  moves to it along the line over a few hundredths of a second (its
  distance smoothed, so that it does not jump), and the shot goes where
  the line is on at once.
- Only the aim's direction changes: the netcode sends it as ever.
- Aim assist (`vr.aim_assist`): near an enemy the game's own aim assist
  would be drawn to (as it is for a gamepad's stick: within the weapon's
  magnetism angle and distance), the reticle is slow to leave it: as your
  hand moves the aim off it, the aim moves less than your hand (half as much
  at the enemy's middle), never more, and never against your hand, nor on
  its own with your hand still (but for the zoomed pull below). Following a moving enemy is not slowed.
  Zoomed, the aim is also drawn gently toward it (1 degree a second at
  most). "It" is the part of the enemy you can see from your weapon,
  nearest where you aim, from its hips to its head: aimed at a head, the
  aim stays on the head. An enemy in a vehicle or on a turret (a Shade's
  gunner, a Ghost's driver) is the target, never the vehicle, and the
  vehicle's body is no part of it: over a Shade's gun you are held on the
  gunner's head, not drawn down onto the turret; a Banshee's pilot, out of
  sight in its cockpit, is no target, nor is an empty vehicle. The reticle may lag your weapon so by 3 degrees at
  most, and away from an enemy catches up with it smoothly (no faster than
  6 degrees a second, more only as your hand moves). The reticle, the
  smart-link's view and the shot follow the assisted aim; the bullets' own
  autoaim is the game's, whatever this is. VR Controls' AIM ASSIST: OFF,
  WEAK, ON or STRONG.

#### Throwing a grenade with the left hand (`vr.grenade_throw = "gesture"`)

Throw it as you would a ball: squeeze the left grip to take a grenade (a
short buzz says you hold one; only with a grenade to throw, on foot;
anywhere but at the magazines' pouch on your left hip, below), draw
the hand back (beside your head, or low for a lob), swing it forward and
open the hand. The grenade leaves from your hand as you let go, along the
way the hand was going (lifted 8 degrees), as hard as you threw it: a
throw of 4 m/s or faster throws as far as the game's throw does, slower
ones shorter (to 30% of it), never farther. Only the hand throws: on foot
the left trigger throws nothing (`vr.grenade_throw = "both"` lets it throw
as well, `"button"` alone; in a vehicle it is the vehicle's, as ever). The
right bumper switches the grenade. From the moment you
take it until it flies, the grenade (frag or plasma, the one selected) is
in your left hand, whatever `vr.hands` is, and it leaves from just where
you held it. It is drawn at 0.6 of the game's size (the game's frag is about
20 cm, larger than the hand, which it hid), the fingers closing about it
rather than through it, and the plasma grenade lit by its own blue light,
as a live one is.

- What counts as a swing: the hand moving forward (the way your head
  faces) faster than 1.6 m/s, with the grip held for 0.1 s at least, from
  no farther than 15 cm ahead of your eyes since you took it. A hand held
  out (on a foregrip, reaching) and pushed forward is no throw; nor is the
  grip let go of before a swing.
- The swing starts the game's throw (as the left trigger would), and the
  game's grenade is then yours: a swing held without letting go throws it
  anyway after 0.75 s.
- The left grip on a long gun's foregrip takes the foregrip instead
  (`vr.two_handed`), and both grips held recentre: neither takes a grenade.
  Nor does the left grip at your left hip, or within 4 cm of it,
  whatever the weapon (with the rocket launcher, nor behind your left
  shoulder): that is where magazines are taken (`vr.manual_reload`,
  below), and a grip there never brings a grenade, even with nothing to
  reload (two weak ticks say so). Grenades have no place of their own on
  the body: the grip takes one wherever else the hand is, as the throw
  starts from wherever the hand is drawn back to.
- Your left hand and arm are the throw in first person: the weapon stays
  in your right hand (with `vr.hands = "game"` the game's arms throw, timed
  to yours). The player's body throws as you do: its throw waits before
  letting go while you hold on, and lets go when you do (below, "How it
  operates", for what the other players of a network game see).

`debug.vr_throw_log = true` logs each step of a throw (the grip, the
swing or why it was not one, the release's speed and direction, the
game's throw timed to it); the thresholds are named constants at the top
of `src/vr.c`.

#### Holsters (`vr.holsters`)

You carry two weapons and hold one; the other is on your body, where you
can reach for it: a long gun over your right shoulder, a pistol or the
needler at your right hip. Reach there with your right hand and squeeze
the right grip to draw it: the game switches to it (as Y does, through the
game's switch, which others in the game see as ever), and the one you held
takes its place in its own holster. The weapon in its holster lights up as
your hand comes near it, and the right controller ticks as your hand gets
there, so you can find it without looking: your shield's energy wraps it,
in pale blue, rising from about 35 cm away and full once your hand is
there, and its metal takes on the blue. The shoulder's holster, out of
sight, ticks too as your hand nears it, from about 30 cm, the ticks
quicker and stronger the nearer, until the tick of getting there (the
hip's does not: your hand passes by it and rests by it).

- The holsters follow your body, which faces where your head does, but
  only once your head turns more than 40 degrees from it, and then slowly:
  looking about does not move them, nor does looking down (they hang from
  your neck, as your body does, not from your eyes, which a nod moves
  forward). Recentring (both grips) sets them again. Your body drawn
  (below) and your arms' shoulders face the same way.
- The shoulder's holster is behind and just above your right shoulder,
  the hip's at your right hip, about 70 cm below your eyes: from about
  20 cm away from either, your hand is there.
- The long gun is slung across the back of your body drawn (below, "Your
  body"), as a sling holds a rifle: on its side, about 2 cm behind the
  farthest back of the armour, its middle at the middle of the back, its
  butt up over the right shoulder and its barrel down across the back to
  the left, 30 degrees from upright; it leans back with your body as you
  look down. The assault rifle's butt is just above the shoulder, a long
  gun's (the sniper rifle's, the rocket launcher's) behind your head, its
  muzzle by your left thigh. Where your hand reaches for it stays over the
  shoulder. The weapon at the hip is where your hand reaches, but beside
  your body's hips: a wide one (the needler) is moved out until it is
  about 2 cm clear of them. (Drawn at the reach's own place, a long gun lay
  through the shoulder and the collar, up to 19 cm into them, and a big one
  rose through the shoulder beside your head.)
- A gripping hand in the other holster (with nothing in it) does nothing.
  A squeeze there draws only with the hand all but still: a swing passing
  through, the grip squeezed or held, draws nothing (and melees: below). A
  swing does not melee while the grip taken at a holster is held, nor for
  half a second after you draw, nor as it brings the drawn weapon out
  (drawing is a fast move forward).
- Only on foot, with `vr.aim = "controller"`.

#### Scopes (`vr.scopes`, `vr.scope_view`)

The flat game zooms by narrowing the whole view, which in a headset would
swing the world with your head. In the VR mode the zoom magnifies a view of
its own instead, and the rest of your view stays as it was, in one of two
ways (`vr.scope_view`; VR Controls' SCOPES: SMART-LINK, AT THE EYE or OFF).

##### Smart-link (`vr.scope_view = "smartlink"`, the default)

As the MJOLNIR armour's smart-link pipes the weapon's sight into the
helmet's HUD (the pistol's scope is a "smart-linked scope"), the zoom shows
on your visor: you never bring a scope to your eye.

- The right stick's click zooms as on the flat screen, wherever you hold
  the weapon: it steps through the weapon's levels and from the last
  unzooms (the sniper rifle 2x, then "10x", which magnifies 8 times as on
  the flat screen, then none; the pistol 2x, then none; the rocket
  launcher's too). What unzooms the game unzooms it: a hit, a reload, a
  grenade, a switch of weapons.
- The sniper rifle's and the pistol's zoom is the flat screen's zoomed
  view, fed into the HUD: the game's own scope, drawn from the same art
  (the sniper rifle's rounded frame with its elevation ladders on both
  edges, the diamond reticle, the crosshair's bars and its "2x" or "10x";
  the pistol's round lens, its reticle and "2x"), with the scope's mask
  darkening and blurring the zoomed view about it as on the flat screen.
  While zoomed it shows in a 4:3 window about the reticle: the sniper
  rifle's frame 60 degrees across (`vr.smartlink_size`), the pistol's lens
  to the same scale (about 38 degrees, as much smaller as on the flat
  screen), the window as wide as the HUD (`vr.hud_size`) or a fifth wider
  than the sniper rifle's frame, its edge fading into the world over about
  1.5 degrees. Outside it your view stays the world, unmagnified and a
  little dimmed (12%).
- Other weapons that zoom (the rocket launcher), and a seat's zoom
  (below), have no scope of their own on the flat screen: theirs is a wide
  16:9 window, the smart-link's own, `vr.smartlink_size` across. In it: a
  faint blue tint and scan lines, its edges darkened, a thin line of the
  HUD's blue about it with heavier corners and a soft glow outside; a fine
  crosshair across it with range ticks and a gap at the aim, a ring and a
  faint red dot where the shot goes; and along its bottom edge the zoom,
  the range to what the aim meets and the rounds ("2X   RANGE 014.1   AMMO
  4/8").
- Either window's middle is on the reticle and at the reticle's depth
  (each eye sees it where it sees the reticle; the scopes' no nearer than
  1.5 m), facing you and level with the horizon. It stays where the weapon
  aims: turning or tilting your head does not move or turn it. It shows
  where the weapon aims, magnified (2 or 8 times the world about it). With
  `vr.smartlink_place = "visor"` it is on your visor instead, where the HUD
  is: it stays before your eyes as the flat screen does, and the weapon
  aims what it shows. It is drawn over the weapon in your hand
  (`vr.scope_gun`: or the weapon faintly through it, or in front of it)
  and under the HUD.
- As you zoom, the scope's window grows from the reticle over 0.1 s while
  the view in it pushes in from the world's size to the zoom's over 0.17 s,
  as the flat screen's zoom does; from 2x to 10x the view eases in over
  0.17 s; unzoomed, it is gone at once, as on the flat screen. The 16:9
  window opens out from the reticle over
  about 0.18 s, a bright line sweeping down it and a little interference
  settling, the sight and the readout last; from 2x to 10x its view eases in
  over 0.2 s with a brief flicker; unzoomed, it shrinks back and switches off
  as a CRT does (about 0.1 s), to a line through the reticle and a point.
  With `debug.screenshot_every = 1` (the game slowed by the screenshots)
  these step a 72 Hz frame each frame, so that each shows.
- While zoomed, the aim is steadied, the more the more it magnifies (and
  more still with your left hand on a long gun's foregrip): your hand's
  small shake and slow sway are damped, while a deliberate swing passes
  through promptly, its reticle a little behind it and caught up within a
  quarter of a second once you stop. The reticle, the magnified view and
  the shot all follow the steadied aim: the shot goes where the reticle
  shows, and the weapon in your hand stays where your hand is.
- In a vehicle's seat whose weapon you aim, seen from the seat
  (`vr.vehicle_view = "first_person"`): the Scorpion's driver (either
  `vr.scorpion_view`), and the same in any seat that makes you the
  vehicle's gunner (a turret's, the Warthog's gun). There you hold no weapon of your own
  and the vehicles' weapons have no zoom, so the game's click does nothing,
  on the flat screen too. In the headset the click zooms the same window
  about the seat's reticle, where the right controller aims (the turret
  turns to it): 2x, then 4x, then none (`vr.vehicle_zoom`), its readouts
  the range and the Scorpion's shells; none for a plasma weapon. It is the
  view alone: the game is not zoomed (nothing changes for the shot, the aim
  assist or the network). The sight looks out of the vehicle: its view does
  not show the vehicle, nor the Scorpion's compartment or hatch, and the
  window is drawn over them. Getting out unzooms it.

##### At the eye (`vr.scope_view = "eye"`)

The sniper rifle's and the pistol's scopes magnify as real ones do: raise
one to your eye and look through it, and the view within its lens is
magnified. The lens shows to the eye looking through it; your other eye
sees the scope from outside, as it would.

- The sniper rifle's is a rifle scope, held at the eye: bring the back of
  its scope (where its display is) within about 12 cm of an eye, looking
  along it. Its lens, about 5 cm across, fills a good part of the view.
- The pistol's (the smart-linked scope on the front of its slide) is a
  pistol scope, of long eye relief: hold the pistol out, up to about 65 cm
  from your eye, and line your eye up with the scope (within about 4 cm of
  its line). Its lens is shown as a window of at least 12 degrees, larger
  than the scope itself: its sight's display.
- Raised, it is as many times larger in the lens as the game's zoom is
  (the sniper rifle 2x, the pistol 2x), and the right stick's click steps
  through the levels (the sniper rifle's 2x and 10x, and back; its "10x"
  magnifies 8 times, as on the flat screen). A scope
  raised again has the level it had last, until you switch weapons.
  Lowered, nothing zooms, and the click does nothing.
- The scope also counts as the game's zoom (sent to the other players as
  ever: the zoom's sounds, and what it does to the weapon), so what
  unzooms the game unzooms the scope: a hit, a reload, a grenade. Its lens
  then shows the world at its own size until you click.
- The lens has a reticle (fine lines through the middle, thick posts from
  its edge, and a faint red dot), which is where the shot goes: the world's
  reticle is not drawn while a scope is raised. The zoom is shown small in
  the lens, below and right of its middle, as the game's HUD labels it
  ("2x", "10x"; about 1.6 degrees tall, larger in the pistol's small
  window), not while unzoomed. The flat game's zoomed view (its "2x" and
  "10x" with their dial, the range ticks) is not drawn while a scope is
  raised, which in the HUD would float beside the lens, nor the display on
  the back of the sniper rifle's scope (its green waveform and dial), all
  about the lens at your eye; lowered, the rifle shows it again. It must point within about
  20 degrees of where your head looks; it is lowered past 25 degrees, or
  once your eye leaves it by a quarter more than it came in.
- Other weapons that zoom (the rocket launcher) zoom as the game does,
  which magnifies nothing in the headset.

Either way, the zoom is the game's (sent to the other players as ever),
the first-person weapon stays in your hand while zoomed, and the controller
aims as fast as ever. Only with `vr.aim = "controller"`, on foot.
`vr.scopes = false` (or `vr.scope_view = "off"`): the game's zoom, which
magnifies nothing in the headset.

#### Reloading by hand (`vr.manual_reload`)

Reload as you would a real gun: reach to your left hip with your left hand
and squeeze the left grip to take a magazine (a tick as your hand gets
there, a firmer one as you take it), whenever the weapon has room for one
and rounds to fill it: the magazine in the weapon ejects itself as you take
the new one (a clack and the magazine sliding out, in the right hand; the
weapon is empty now, and does not fire). Push it into the weapon where it
goes, still gripping (a firm click in the left hand as it seats, and a
lighter one in the right). The right stick pushed down ejects the magazine
before you reach, if you like (the same clack). These are firmer than the
pouch's ticks, and the game's rumble (a weapon's firing goes on a moment
after it stops) and the weapons' and the hits' feel ("The weapons' feel",
below) wait while they play. The rounds are in the weapon the moment
it is pushed home: the HUD counts them, and the weapon fires at once (your
hand took the reload's time: the game's own reload, its time and its
animation, is not run). The ammunition is the game's, as a reload by X
would leave it; others see your count change, not your body reload. Your
weapon stays in your hand, as the flat screen's reload animation would not
leave it.

- Where it goes is where the weapon's own magazine is, in its first-person
  model (on the assault rifle, a bullpup, behind the grip, under your
  forearm). The magazine you hold is the weapon's own, drawn in your hand;
  the needler, whose model has none, has its ammunition's pickup, which goes
  in under its body, ahead of your hand. While your hand holds one, where it goes lights up
  in your shield's energy, as the holsters do, the more the nearer it comes;
  within about 7 cm of it, it goes in. While the magazine is out, the
  weapon is drawn without it. Whenever one is to be taken (the weapon not
  full, with rounds to fill it), the magazine at your hip lights up as your
  hand comes to it.
- The shotgun is fed a shell at a time, with nothing to eject: take a shell
  from your hip whenever it has room, and push it in at the loading port,
  under the receiver ahead of the grip. Each shell is loaded as it goes
  in (a short click in each hand), one round (on the flat screen the game loads to full).
- The rocket launcher: the right stick ejects its tubes, and new ones are
  behind your left shoulder (where your left hand reaches over it, as the
  right one does for a long gun).
- The plasma weapons have no magazine, and are as ever.
- An empty weapon does not reload itself, as it does on the flat screen:
  reload it by hand, or with X, which reloads as ever (with its animation).
- A grip at your left hip is the reload's until you let go, whether it
  took a magazine or not (full, no rounds left, a plasma weapon): it holds
  no foregrip and takes no grenade. So is a grip a little short of it
  (within 4 cm of where it takes a magazine), which takes the magazine as
  your hand gets there. With nothing to take, the pouch does not light up,
  and the grip there gives two weak ticks: full. Letting go before the
  magazine is in drops it (the old one is out: take another).
- In a network game the host runs your weapon: as a client, its copy
  reloads an empty weapon by itself and loads the shotgun to full, and
  yours then takes the host's ammunition, as it always does. Your hand's
  reload is a press of reload there, as X is, so as a client the magazine
  pushed home is loaded after the game's reload time, as before (the
  host is not told a reload was the hand's: the network's messages have no
  room for it without a new network version). As the host, or alone, it is
  loaded at once.
- Only on foot, with `vr.aim = "controller"`.

#### The weapons' feel (`vr.recoil`, `vr.weapon_haptics`)

Each shot kicks the weapon in your hand and is felt in the controllers,
each weapon its own way; a hit on you is felt in the hand on the side it
came from.

- The kick: the weapon in your right hand (your hand with it, and your left
  on its foregrip) turns up about your hand and comes back a little toward
  you, and is where your hand holds it again within about a tenth of a
  second (the heavy weapons a little longer): the pistol's snap (5 degrees
  and 1.5 cm at its height), the assault rifle's chatter (1.6 degrees a
  round, quick), the shotgun's shove (8 degrees, 3.5 cm), the sniper
  rifle's heavy kick (9 degrees, 3.5 cm), the rocket launcher's push (6 cm
  back and 4 degrees, slower; the fuel rod gun's alike), the plasma
  weapons' and the needler's light pulse (1 to 1.5 degrees), the plasma
  pistol's charged shot three times its own. However fast a weapon fires it
  kicks no more than 1.6 times a shot's. It is drawn only: the aim is where
  your controller points, so the reticle, where the shot goes and the
  smart-link's view do not move with it; while a scope is raised to your
  eye (`vr.scope_view = "eye"`) the weapon does not kick at all.
- The game's own first-person animations do not move the weapon out of
  your hand: on the flat screen firing (the plasma pistol's charged shot
  most of all), the plasma weapons' venting, a melee, a reload, drawing a
  weapon and putting it away, standing idle and walking swing the weapon
  and the arms about the view, which in your hand would fling it away from
  where you hold it, the arm after it. In VR the weapon stays in your hand
  and only the kick above moves it; what moves on the weapon itself still
  does (the pistol's slide, the plasma pistol's cover and dial as it
  charges and vents, the plasma rifle's vents, the needler's needles, the
  magazines, the shotgun's pump), and the muzzle flash and the other
  effects come from the weapon where it is. Your left hand on a long
  gun's foregrip follows the animation's hand while it stays near the grip
  (the shotgun's pump), and stays on the gun when the animation would take
  it away. With `vr.aim = "gamepad"` the weapon is posed as on the flat
  screen, its animations with it.
- The feel, in the weapon's hand (and a third as strong in the left on a
  long gun's foregrip): the pistol's sharp tap, the assault rifle's fast
  buzz (a short pulse a round), the shotgun's heavy thump, the sniper
  rifle's crack and its decay, the rocket launcher's long push, the plasma
  weapons' soft pulse, the plasma pistol's charged shot's surge (and,
  while it charges, a hum in your hand, rising until it is charged), the
  needler's ticks, the flamethrower's continuous rumble. It replaces the
  rumble the game gives a gamepad for your own firing.
- A hit with damage: a pulse and its echo in the hand on the side it came
  from (from the one who dealt it, else back along the way it pushed), as
  your head faces: from straight ahead or behind, or from above, in both
  hands alike. The more damage, the harder, from about a third for a graze
  to full for 40 points of damage (the assault rifle's bullet deals 10, the
  plasma pistol's bolt about 17). Your shields breaking are a crackle of
  three sharp pulses and a fading rumble in both hands, stronger on the
  side of the hit that broke them. These replace the gamepad's rumble for
  the hits; the game's other rumble (an explosion nearby that does no
  damage, a level's scripted one) is as ever.
- The reload's patterns and the lift's (above, and "Flipping a vehicle")
  come first: while one plays in a hand, a shot or a hit is not felt in
  that hand.
- `vr.recoil` scales the kick and `vr.weapon_haptics` the feel, from 0
  (none: nor the gamepad's rumble for your firing and the hits) to 1 (not
  in VR Controls).
- In a network game, a client fires its own weapon at once (it spends its
  ammunition as it fires), so its kick and feel are at once too; a hit is
  felt as the host's damage reaches it.
- Only with `vr.aim = "controller"`. With a gamepad the game's rumble is
  as ever.

#### Flipping a vehicle (`vr.vehicle_flip`)

Where the game offers to flip a vehicle lying on its side or its roof (on
foot, beside it, nobody driving it: its prompt), lift it over with both
hands, as you would take a bumper or the frame's edge: reach both hands low
toward it (below your waist: about 50 cm below your eyes as recentred,
standing `vr.player_height`; and out toward the vehicle, their middle at
least 25 cm before you that way), squeeze both grips (a tick in each hand
as it takes hold, then a firmer squeeze in both as both hold), and lift
both together, upward (and a little forward, if you like), fast: 20 cm
within 0.3 s. That flips it, as X does on the flat screen: the game's
action, pressed for you (a heavy thump in both hands). The prompt in the
HUD says "Grip low with both hands and lift to flip Warthog" (naming the
vehicle, as the game's does). The game flips the
vehicle as ever: as a network game's client, the host does, as it would for
X.

- X does not flip it (`vr.vehicle_flip = "lift"`, the default): beside an
  overturned vehicle the flip outranks everything else X would do there
  (enter, pick up), so X reloads there instead, as it does where there is
  nothing else to do. `"both"`: X flips it too, and the prompt is the
  game's; `"button"`: X alone, as before.
- One hand, the grips open, or a slow lift (20 cm taking longer than 0.3 s)
  flips nothing. Let go of either grip and take hold again to try again.
- The hands' grips there are the lift's until you let go: they take no
  grenade, no magazine from the left hip, no weapon from the right hip,
  hold no foregrip, and held together they do not recentre (both grips
  held elsewhere still recentre, a flip offered or not). A swing does not
  melee while they hold, nor for half a second after the lift. One hand
  low at the hip and the other up, as for a magazine, is the pouch's or
  the holster's as ever.
- The Warthog and the Ghost turn upright. The game offers the Scorpion's
  flip too, but its flip does not right the tank, by X as by the lift (on
  its roof it rocks and stays; on its side it rolls onto its roof).
- Not with `vr.aim = "gamepad"`: the gamepad's X flips, as on the flat
  screen.

#### Picking up a weapon by hand (`vr.grab_world`)

Where the game offers a weapon lying on the ground (at your feet: "Hold X
to pick up", or to swap for the one you hold), take it with your hand:
reach down to it with your right hand (crouch, as you would) and squeeze
the right grip. The weapon lights up as your hand comes, as the holsters'
weapons do (your shield's energy over it, in pale blue, rising from about
35 cm away and full once your hand is there), and the right controller
ticks as your hand gets there: within 20 cm of the weapon (of the line
along it, its middle and its ends), a firmer tick as the grip takes it.
The grip is the game's pick-up, as X held: the weapon goes where the game
puts it, in your hand, the one you held dropped for it (with two carried)
or into its holster on your body (with one). As a network game's client,
the host picks it up as it would for X.

- With several weapons at your feet the game offers the one nearest your
  body; the one your hand reaches for (its light) is offered instead, and
  the HUD's prompt names it. As a network game's client, the host decides
  which, by your body as ever: your hand takes the one the prompt names.
- The grip is the holsters' at your right hip and over your right
  shoulder: a weapon on the ground is far from both. Squeezed in a swing
  passing by (the hand faster than 2 m/s), it takes nothing. A swing does
  not melee while the grip taken at a weapon is held, nor for half a second
  after. The left grip takes grenades and magazines, as ever: only the
  right hand takes weapons.
- X held picks up as ever (`vr.grab_world = false`: X alone). Ammunition
  is picked up by walking over it, as ever. Entering a vehicle stays on X:
  no gesture is as plain as the button there (a hand on a door, a seat's
  edge, differs for each seat, and a reach past a vehicle would climb in).
- Only on foot, with `vr.aim = "controller"`.

#### Pressing a control by hand (`vr.grab_world`)

Where the game offers a control to activate ("Press X to activate": a
door's panel, a bridge's, a lift's, the holo panels of the Forerunner
buildings), press it with your hand: push either hand into its face, as
you would a button (the left hand open, or the right hand's fist, the
weapon in it). Your fingers (9 cm before the controller's grip, where it
points) pushed to its face within half its size of its middle (from 6 cm
to 50 cm: the holo panels are 2 m across) press it, a click in that hand:
the game's action, as X. Once your fingers have left it (5 cm back), they
press it again.

- The game offers a control along your aim, which is the right
  controller's, whatever the hand pressing does: as your hand presses, the
  game's aim turns to the control for a few hundredths of a second, until
  the game offers it, then the action. The reticle, your weapon and the
  view stay with your hands and head: only your body, as others see it,
  looks at what you press. As a network game's client, the host decides
  the controls you use by your aim, which it is told, as for X: it presses
  it as it would for X.
- Not the left hand on a long gun's foregrip, holding a grenade or a
  magazine. A swing does not melee for 0.4 s after a press (a brisk push).
- X activates as ever (`vr.grab_world = false`: X alone).
- Only on foot, with `vr.aim = "controller"`.

#### Driving a Ghost by its handlebars (`vr.ghost_steering`)

In a Ghost's driver seat, grip its handles with both hands and turn them as
a bike's handlebars: the Ghost turns, and its guns aim where the bars point.
The left stick throttles and strafes as ever, the right trigger fires, and
jump brakes (the Ghost has no boost).

You need not take hold to drive: with the hands off the handles, push
either stick sideways and the Ghost turns that way, up to 90 degrees a
second at a full push (past a fifth of the stick: a resting thumb steers
nothing); let it come back and the Ghost holds its course. The left stick
then throttles and steers, as a car game's, and does not strafe; it strafes
again once both hands hold the handles. Its guns fire straight ahead.

- Take hold: squeeze each grip with the hand near its handle (within
  30 cm: the handles, on each side of the cockpit, are wide apart for the
  Chief), a tick in that hand; from then on that hand is drawn on its
  handle, closed about it, wherever your hand is, and the other where its
  controller is, until you let go.
- Steer: with both hands on, turn the bars (the line from your left hand to
  your right) and the Ghost turns, 2 degrees a second for each degree of
  the bars, up to 90 degrees a second (from 45 degrees of bars); bars held
  turned keep it turning, straight bars hold it straight (2 degrees either
  way are straight: hands are never quite still). Tilting your hands up or
  down (from how they pointed as you took hold) pitches the guns, 35
  degrees at most. The reticle is where the guns aim.
- Let go of either grip and the Ghost holds its course: the turn eases out
  over a few tenths of a second, never a sudden turn; your head looks
  about freely and steers nothing.
- The view turns with the Ghost: your heading is the Ghost's, smoothed
  each frame (not in the steps of the game's 30 ticks a second), and you
  look about from there; the right stick turns the view nothing (it steers
  the Ghost while your hands are off the handles), and both grips are the
  bars, not a recentring. You take the Ghost's heading as your eye comes
  into the seat, the room turning gently to it (no faster than 45 degrees a
  second; with `vr.seat_motion = "blink"`, in the blink), and keep it as you
  get out. The horizon stays level, and your eye is held in the Ghost as it
  would be level: its pitching and rolling as it hovers (up to 9 degrees,
  your eye 1.45 m behind its middle) reach your head only slowly, as a
  slope's, not as its quick wobble.
- The edges of your view dim a little while it turns fast (from 40 degrees
  a second, most at 120) or the Ghost speeds up or slows hard
  (`vr.comfort_vignette`, on by default).
- The Ghost's handles do not turn on its model (it has no node for them).
  The steering is the driver's facing, the game's own (the Ghost turns
  toward its driver's facing), which is all a network game sends of it: it
  steers so as a client too.
- `"look"`: the Ghost steers and aims where the right controller points, as
  any other vehicle does, and the view turns with the stick, not the Ghost.
- Only with `vr.aim = "controller"`; the Warthog's driver seat is steered
  by its wheel (below); other vehicles are as before (the Banshee is to
  come).

#### Driving a Warthog by its wheel (`vr.warthog_steering`)

In a Warthog's driver seat, take its wheel with both hands and turn it as a
car's: the Warthog's wheels turn, and it turns as they do. The left stick
throttles (and reverses) as ever, jump brakes.

Or drive without taking hold: with the hands off the wheel, push either
stick sideways and the Warthog's wheels turn that way, to their lock at a
full push (past a fifth of the stick), the other way as it reverses, as the
wheel does; let it come back and they straighten.

- Take hold: squeeze each grip with the hand near its side of the wheel
  (within 30 cm of the wheel's grips: about 70 cm before your eyes and 25 cm
  below them, 29 cm apart), a tick in that hand; from then on that hand is
  drawn on the wheel, closed about its rim, and turns with it.
- Steer: with both hands on, turn the wheel (the line from your left hand
  to your right, turned about the wheel's axis from where it was as you took
  hold) and the Warthog's front wheels turn a quarter as far, to their
  lock (30 degrees either way: the wheel turned 120 degrees), the rear ones
  the other way, as the game steers them; how fast it turns is its speed's
  doing, as a car's: at 20 m/s, 10 degrees of its wheels (40 of yours)
  turn it some 80 degrees a second. Reversing, it turns the other way, as a
  car does. 2 degrees of your wheel either way are straight.
- Let go of either grip and the wheel comes back straight over a few tenths
  of a second: the Warthog holds its course.
- The model's wheel turns as the game turns the Warthog's wheels (its
  "frame steering wheel", by the game's steering animation), and your hands
  with it.
- The ride is the Ghost's (the view turns with the Warthog, level; the
  vignette), for the Warthog's suspension: its pitch and roll (past 40
  degrees on b30's beach) reach your eye over half a second. Your eye rises
  and falls with it, which it does with the ground, slowly (under 2 Hz:
  there is no quick bounce to smooth).
- The steering is the driver's facing, the game's own (the game turns the
  wheels toward the facing), which is all a network game sends of it.
- `"look"`: the Warthog steers where the right controller points, as before,
  the view turned by the stick. Only with `vr.aim = "controller"`.

In a Warthog's passenger seat, your hands are as on foot, the weapon in your
right hand (a passenger shoots as ever, CE's passenger's aim reaching 90
degrees either side), and the ride is the driver's: the view turns with the
Warthog, level, your eye held level in it, the vignette. The game turns a
passenger's facing as the Warthog tilts (as the flat screen's camera tilts
with it): the VR mode's, taken in the world, is turned back first, so the
shot goes where the reticle is however the Warthog leans. Whatever
`vr.warthog_steering` is (with `vr.aim = "controller"`).

At a Warthog's chaingun (its gunner's seat), you stand behind the gun as
the Warthog carries you: the right controller aims it as it aims a weapon
(where it points, the reticle where its line meets the world; the turret
turns at most half a turn a second, as the game turns it), and the right
trigger fires. Squeeze the grips with your hands at the gun's handles
(within 30 cm) and your hands are drawn on them, turning and pitching with
the gun; let go and they are where your controllers are. No weapon of your
own is drawn. The ride is the driver's: the view turns with the Warthog,
not the turret (which swings before you), level, the vignette.

#### Flying a Banshee

In a Banshee's pilot seat, the ride is the Warthog's: the view turns with
the Banshee, the horizon level whatever it does (it banks as it turns, past
30 degrees, and pitches as it climbs and dives: the ship moves about you,
not the world), your eye held level in it (its tilt let in over 0.4 s), and
the comfort vignette, which counts its climbs and dives as it counts its
turns (the level view does not follow them, the world streaming past it up
or down). It steers where the right controller points, as before, now from
the Banshee's heading (pointing 30 degrees aside, it turns some 60 degrees a
second; up and down, it climbs and dives); the left stick throttles, the
triggers fire its guns. Its cockpit is the game's model (none of its own
yet). With `vr.aim = "controller"`.


#### Climbing into a vehicle (`vr.vehicle_climb`)

With the controller aiming, the Scorpion, the Warthog, the Ghost, the Banshee
and the Shade can be climbed with your hands, as in a climbing game: the
hands pull and the world follows them, which is felt as your own motion. X
still gets you in hands-free, into any vehicle; one without holds (the
Wraith, a dropship) is got into with X alone.

- Each vehicle's holds are where a Spartan would grab. As a hand comes
  within reach of one, the vehicle lights up (as the holsters' weapons do)
  and the controller ticks.
- Grip to take a hold (a firmer tick). While a hand holds, your view moves
  against the hand's motion, 1:1 in every direction: pull down and you rise,
  pull toward you and you move forward. Either hand, or both; hand over hand
  works. The weapon in your hand is not drawn while a hand holds. Let go of
  both and the view comes back to your body gently, at walking pace (from
  high on a vehicle, across and then down).
- Got in, your view glides on into the seat (no faster than 0.8 m/s), and
  turns to face the vehicle's front as it does (no faster than 45 degrees a
  second), with no blink.
- The Scorpion: each track guard's outer edge (at about 1.6 m), a rail
  along the middle of its top, a rail at the foot of the hull's side, the
  hull's top edge, and the rim of the hatch over the driver's cockpit. Take
  the rim and lower yourself (raise your hands): as you come down to the rim
  your view is drawn toward the middle of the opening, and 30 cm below the
  rim you are in the driver's seat, your view carried on into the cockpit
  and turned to face the display. Out: take the rim overhead from the seat
  and pull yourself up; 30 cm above it you are out.
- The Warthog's driver and passenger: the windscreen's corner post, the
  side's top edge and the seat's back, by each seat. Take one and pull
  yourself in: within 60 cm of the seat your view is drawn to it, and within
  25 cm you are in it. Out: take the post or the side's edge and push
  yourself up and over it; 35 cm from where you sat you are out.
- The Warthog's gunner: the tailgate's top edge and the bed's sides climb
  you up into the bed; both hands on the chaingun's handles, near where the
  gunner stands, and you are on the gun (your hands stay on its handles).
  Out: let go of the handles, take the bed's side and push yourself up and
  over it.
- The Ghost: its handlebars and the cowl's edges above them. Take them and
  pull yourself toward the saddle: within 60 cm your view is drawn into it,
  and within 25 cm you are on it, the handlebars yours to steer by. Out:
  with both hands on the handlebars, push off them (past 10 cm of slack,
  your view moves back as your hands push); 25 cm back you are off, still
  holding them, until you let go.
- The Banshee: its tail booms' tops, the hull's edges beside the cockpit,
  and the cockpit's sills. Come over the cockpit and lower yourself into it,
  as into the Scorpion's hatch; 12 cm above the sills you are in the pilot's
  seat. Out: take the sills and push yourself up; 35 cm above them you are
  out.
- The Shade: two handles at the back of its gun, and its seat's sides. Pull
  yourself up by them; both hands on the handles, near the seat, and you are
  on the gun. Out: take the seat's sides by your hips and push yourself up
  and off.
- Your view's climb is the view's alone, as your head moving in the room is:
  your body stays on the ground beside the vehicle (others see it standing)
  until you are in the seat, and your hands pull your view no farther than
  4 m from it. Only what X would do reaches the game, so it plays in a
  network game.

#### Driving a Scorpion (`vr.scorpion_view`)

The Scorpion's model is a closed hull, made for the game's camera following
it: its driver's head is in the hatch's lid, over an empty slot. So the
eye is put where it belongs, and what the model lacks is drawn about it, with
the game's own textures and lighting:

- `"feed"` (the default): you drive from a closed cockpit inside the hull,
  the world on a display all the way round you, as UNSC vehicles run on camera
  feeds. The cockpit is a frame of reference that stays still about you as
  the tank moves, a defence against motion sickness. Its walls are the
  Pelican's troop bay's gunmetal panels (the Scorpion's own in a map without
  the Pelican), and in it are a dash, the two steering levers, side consoles
  and a seat, your body seated in it (below, "Your body"), its legs under
  the dash in a footwell.
  - The display wraps all the way round you: the cockpit is round, and the
    display is the opening in its wall, from 20 degrees below your eyes to
    45 above, so you can turn your head and look out any way. The world in
    it is at its true size and depth in each eye, as through a window, with
    the feed's look over it: a faint blue tint, scan lines, its edges
    darkened, a frame of the HUD's blue. Ribs every 45 degrees (but ahead
    and behind) mark its panels, the cockpit's still frame with the floor,
    the dash and the levers. The front panel, from 45 degrees left to 45
    right, is the main one: along its bottom the zoom, the range to where
    you aim and the cannon's rounds. The others are the hull cameras, a
    little dimmer, labelled L HULL, R HULL and REAR. The reticle is where
    you aim, as always; the turret turns to it. The right stick's click
    opens the 2x and 4x window within the front panel (`vr.vehicle_zoom`).
  - On a holotable under the display, the tank itself: the Scorpion's own
    model a hand's length long, glowing in the HUD's blue, its turret turned
    as the real one is (at a glance, which way the gun points against the
    hull you sit in), tilted as the hull is from level.
  - Getting in and out is in the first person, with no break: as you climb
    in (the X button), your view rides the body through the game's own
    climb onto the tank and down into the driver's place, and the cockpit is
    there about you as you come down into it. The ride follows the body's
    head smoothed (the climb's bumps gone, no faster than 3 m/s: where the
    game slides the body to the climb's start, the view glides), never its
    head's turn: your own head keeps its pitch and roll. As you climb, the
    play space turns with you, eased and no faster than 45 degrees a
    second, so that you face the display as you sit. The edges of the view
    dim a little while it moves faster than walking (`vr.comfort_vignette`).
    The tank's armour is not drawn about you once you are within 15 cm of the
    cockpit, so you do not see through its plates as you pass, and from inside
    only the world is seen through the display, as a hull camera's. Seated,
    the display wakes: a grate of bars slides down over it, and the feed
    washes over it from the top down (0.4 s). Getting out, the display
    collapses dark as the body starts to climb, and the view rides it up and
    out and down beside the tank, to where you stand.
  - With `vr.seat_motion = "head"`, the view is where the game puts the
    driver's head, as in the other views.
- `"hatch"`: you stand in the turret's hatch, a cupola ring
  about you with its lid open, the eye above the turret on its axis, so that
  it does not swing as the turret turns under it. You see all about, over
  the hull; the turret aims where you aim.
- `"inside"`: you sit in the driver's compartment at the front of the hull,
  under the front plate: walls, the hatch above you, a seat, the steering
  levers either side of your hips, an instrument panel over your knees and
  a footwell under it for your legs, and vision blocks across the front, which
  you see out through.

In each, the view stays yours, level and turned by your head and the stick:
the Scorpion turns toward where you aim as you drive it, as it does under
the game's camera, so the hull turns under you, not the view with it. The
left stick throttles, and pushed sideways turns you smoothly (up to 90
degrees a second at a full push), and the aim with you, so the tank turns
after it, as the right stick does; it does not slide the tank sideways
(which it never did). A Warthog driven with `vr.warthog_steering = "look"`
is the same.


#### Flying a Banshee

The Banshee's canopy closes over your head as you fly, and its faces face
out, so from the seat you saw only its nose below you. Now you sit in a
cockpit: a sill at your shoulders, a console ahead with the Covenant's
glowing panels and two handles, and on the canopy a rail along each side, a
spine overhead, a bow ahead framing the view and a shell behind your head,
opening with the canopy as you get in and out. The view ahead and above
stays open, as through the canopy.

#### Your body (`display.first_person_legs`)

With LEGS on (Video Setup > FOV and Viewmodels, `display.first_person_legs`;
on by default),
looking down in the headset shows Master Chief's body under you: the
chest, the legs and the feet, but not his head nor his arms (your arms are
the VR mode's own, `vr.hands`, from shoulders over his). The body is where
yours is, not where the game's eye is:

- Its neck is under your head: at the top of your neck, about 10 cm behind
  and 10 cm below your eyes as your head is turned and tilted, so that it
  stays put as you nod and look down, and moves with you as you lean or
  step about the play space; its own neck 5 cm behind that, as the armour's
  chest is deeper than yours: standing, the front of its chest is about
  10 cm before your eyes (yours is about under them), not 15. It stands on
  the ground as the game has it.
- It faces your body's heading, the holsters' (above): where your head
  faces, once your head turns more than 40 degrees from it, and then
  slowly; not where the gun aims. Your arms' shoulders (`vr.shoulders`)
  face the same way, from the same neck.
- It stands upright and square over its hips, as you do: the game's body
  leans into its aim, its chest turned to the gun while its feet stay
  planted. Its legs walk, run and crouch as the game animates them.
- Its chest closes its waist. Looking straight
  down, the Chief's broad chest hides his feet below it; they show as they
  step forward, or looking less steeply.
- Its upper body leans back from your eyes, about its hips, as far as
  keeps what your eyes see of it out of the near edge of the view (about
  19 cm before them), which would cut into the armour of the chest and
  collar and show it hollow: looking ahead, or down at your belt, it stands
  upright; looking down over the chest, your eyes nod forward over it, and
  it leans back only as far as needed, about 20 degrees looking 60 degrees
  down and 35 looking 80 down (up to 50 crouched low, or with a pistol,
  whose stance holds the chest higher). Nor do your eyes see the opening of
  the collar (no head is drawn, and the top of the neck is a dark pit),
  which a chin would hide. It leans at once as far as needed, and comes
  upright again over a second. Its hips and legs, and the holsters and the
  pouch about them, stay where they are.

The body is the one everyone else sees, drawn differently for you alone:
hit boxes, markers and what others see are the game's.

In a vehicle's seat (`vr.vehicle_view = "first_person"`) your body is drawn
too, once you are in the seat (not while it climbs in or out; in the
Scorpion's feed cockpit, once the display has woken), as the game seats it:
in the Scorpion's driver seat leant back with its legs out ahead, in the
Warthog's seats, on the Ghost, lying along the Banshee, standing at the
Warthog's chaingun, on the Shade.

- Its neck is under your head as you recentred: 10 cm behind and below
  the seat's eye (or its cockpit's), and its own 5 cm behind that, as on
  foot. Its hips and legs stay in the seat; as your head moves, its upper
  body turns toward it about the hips (as far as 34 degrees, as a person
  seated leans and twists), and leans back clear of your eyes as on foot.
- No head; its arms are yours (`vr.hands`), from its shoulders to your
  controllers. In a seat where the game draws no first-person arms (the
  Scorpion's driver, the Banshee's pilot, the Shade's gunner), they are
  drawn there now, the hands where the controllers are, without a weapon,
  as on a Ghost's handlebars off them. With `vr.aim = "gamepad"` the body
  keeps the arms the game gives it.
- The Scorpion's cockpits were made for no body: its feed cockpit and its
  inside view are made around the Chief seated in them (the seat's pan
  under his hips and its back behind him, the floor under his feet, the dash
  or the panel over his knees, a footwell ahead for his legs, the levers
  either side of his hips). In the hatch (`"hatch"`) he stands, his legs
  hanging straight down into the turret, turned to your body's heading:
  from the eye his chest rises through the cupola's ring.
- Only this headset draws it so: the game's body in the seat, what others
  see (in the Scorpion, hidden in its hull), is as ever.

#### Crouching (`vr.physical_crouch`)

Crouch in the room and you crouch in the game; stand up and you stand.
Your head about 35 cm below your standing eyes (`vr.height = "standing"`:
`vr.player_height` above the floor), or 25 cm below where it was at the
recentring (seated), crouches; back up within 7 cm of that, you stand. The
game crouches as the left stick's click does, held while your head is down
(Halo's crouch is held, not toggled), and through its input and the
netcode as ever: your body is lower, and moves as a crouched player does
(at a full stick too, which would stand a crouch by the stick).

- The view follows your head alone: the game lowers its eye as it crouches
  (0.82 m for the Master Chief, at `vr.world_scale` 1), which is taken back
  out while the crouch is your head's. A crouch by the stick's click keeps
  the game's drop.
- Only on foot, not in a vehicle's seat nor in the menus; any `vr.aim`.

#### Cinematics seen from your own head

Some cinematics are seen from the player's own eyes, not from a movie
camera: the Pelicans' rides in (the openings of a50, b30, b40 and c10),
seated in the troop bay, and a30's lifepod once it has come down, where you
look about but cannot move yet. There your hands are your own
(`vr.hands`), the weapon in your right hand as the game has it in hand, the
left hand open or closing with its grip, as in play. They act on nothing:
the cinematic has the game's aim and none of the player's input, so the
trigger fires nothing, and the holsters, a grenade's throw and the scopes
wait until you have control. A cinematic seen from a movie camera elsewhere
keeps the game's view, with no hands floating in it.

- The hands are the first-person weapon's (its arms are the model): with no
  weapon in hand there are no hands, in a cinematic as in play.
- With `vr.aim = "controller"` (with `"head"` or `"gamepad"`, the game's
  arms as ever).
- The log says when each cinematic begins, whether from the player's head
  or a movie camera, and when it ends (`vr cinematic:`).

#### Dying (`vr.death_view`)

With `vr.death_view = "crt"` (the default), dying is your helmet's feed
switching, in the language of the smart-link's window:

- As you die, two frames of the shields' alarm (static, red), then the
  helmet's view collapses as a CRT switches off: to a bright line of the
  HUD's blue through the middle of your view, the line to a point, dark
  (about a quarter of a second).
- In the dark the view cuts to a death cam: a vantage fixed in the world
  about 3 m from your body, to its side (behind and to the side of where
  you faced, where the body is in sight and the vantage clear of walls:
  the 8 directions about the body are tried, then nearer), your eyes at
  standing height above the ground under the body, facing it. Your head
  looks about from there as ever. Its feed switches on (a point, a line,
  the whole view, a little interference settling) and shows as a feed: a
  faint blue tint, scan lines, its edges darkened.
- Turning (the right stick) moves the vantage 45 degrees about the body,
  in a quick cut (off and on); it is put again so if the body goes out of
  its sight or slides away.
- As the game brings you back (the checkpoint, or a multiplayer game's
  respawn), the feed switches off, the helmet's view switches on, and the
  HUD boots over a second: the shield meter charges from empty, the motion
  sensor comes up, the ammo counts up.

The other values keep the views before it. With `"face"`, when you die,
the view stays where your head was: you look about from there
as ever, and nothing else moves or turns it but a blink. Your body
falls before and under you (look down), drawn as the others see it, and the
world dims and reddens. Just before the game reverts to the last checkpoint
(three seconds after, in the campaign) or respawns you (in a multiplayer
game), it goes dark, and you come up out of the dark in your new place. The
flat game's camera instead pulls away from the body over three seconds,
turning to keep it in view: on b30, 10 to 14 m out and 7 to 12 m up, at up
to half a metre a frame, which in a headset carries the world off and
turns it about your head.

- The death begins with a dark beat: your eyes are within the falling body
  for a moment (its head is not drawn while it is at your eyes, and the
  view dims while any of it is within 25 to 55 cm of them), and the body
  falls away out of it.
- With `"face"` (the default), a body that lands out of sight (more than
  50 degrees from where you look and more than a metre away across the
  ground: a blast before you throws it back) turns the view to it in a
  blink, once, about a second after, when it has landed; your eye stays
  where it is. A body at your feet you see by looking down. `"still"`
  never turns the view.
- The visor goes with the HUD (the game shows the dead none), with a last
  red flare on its glass.
- Watching someone else (network co-op's spectating follows a teammate; a
  multiplayer game's camera turns to another player after 15 seconds), the
  view is put where the game's camera is, looking where it looks, once it
  has settled on them, in a blink, and held there; and put there again in a
  blink once the game's camera has moved 4 m from it.
- `"game"`: the game's camera, as the flat screen's, blinked into and out
  of.

Only the view changes: the game's camera (which the sounds are heard from),
the revert, the respawn and what the netcode sends are the game's.

#### Your head in a wall (`vr.head_in_wall`)

Your head moves in the room apart from your body in the game, which the
game moves and keeps off the walls (its eye stays some 0.6 m from them).
Lean or step into a wall, a rock or a pillar and your eyes would go into it,
and see through it: the level's far side, and what is behind. That is the
default (`"off"`): a view going black in play is worse than the peek. With
`"fade"` the view fades to black as your eyes go in, over the
last few centimetres, and comes back as you lean or step out (over a
quarter of a second). The HUD stays, saying to step back, and a scope shows
nothing meanwhile (it would see through the wall too).

- The game draws nothing nearer the eyes than 19 cm (its near plane): a
  wall closer than that before your eyes is cut away whole and shows what
  is behind it. So the view begins to fade where the wall before your eyes
  is 25 cm away and is black at 20 cm; your eyes in it, or through it (the
  line from the game's eye to yours crossing it), it is black whichever way
  you look.
- Leaning around a corner or out from behind a rock with your head in the
  open, crouching behind cover, and your head near a wall (farther than
  that) do not fade, nor does anything in a vehicle's seat (its own hull
  about you) or as you die.
- What counts is what blocks the game's line of sight: the level, scenery
  and machines (doors); not grates and fences (two-sided surfaces), the
  invisible walls at a level's edges, water, other people, nor vehicles,
  which drive past your head (and whose hulls are not their models).
- `"off"`: you see through it, as before.

Only the view changes: your body stays where the game has it.

#### With a gamepad (`vr.aim = "gamepad"`)

A gamepad (an Xbox controller, by Bluetooth or USB, or the headset's
controllers as its two halves) plays as on the flat screen, with the
profile's button layout, look sensitivity and acceleration, and the aim
assist: the left stick moves, the right stick turns and aims, and the
triggers, bumpers, buttons, d-pad, Start and Back are the game's. The
headset shows the world, and the head looks about from where the stick
points the view (`vr.gamepad_view`):

| | Does |
| --- | --- |
| Right stick | Turns and aims the player, as on the flat screen. With `vr.gamepad_view = "camera"` (the default) it is the camera, as on the Xbox: it turns and pitches the view smoothly, and you aim at the middle of the view. With `"level"` it turns the view smoothly but never pitches it: its pitch moves the weapon and the reticle, not the horizon. With `"snap"` the view's heading turns by `vr.snap_turn_angle` each time the aim is more than that from it (the aim sweeps across the view, which turns in steps), and its pitch moves only the weapon and the reticle. |
| Head | Looks about from the view the stick points, in 6 degrees of freedom, and never moves the aim: with the head straight the reticle is in the middle (with `"camera"`), and a glance looks elsewhere while the reticle stays where the aim is. |
| Back (View), held 1 s | Recentre: where the head looks becomes where the player aims |

`"camera"` is the most like the Xbox game, and the most likely to make you
sick: the stick turns and tilts the whole world while your head is still.
`"level"` keeps the horizon level, and `"snap"` turns it in steps, which
most people find the most comfortable.

The weapon is posed as on the flat screen from the player's eye looking
along the aim, so it stays before the body whichever way the head looks.
The reticle is in the world, where the aim meets it (as far as what it
aims at, in both eyes), as large as in the HUD.
The headset's controllers are an Xbox controller's halves here: their
sticks, buttons and triggers are a gamepad's (the right stick looks, never
snap-turns), where they point aims nothing, and a swing does not melee;
they rumble with the gamepad. Both grips held still recentre. In the headset
every gamepad is the first player's: Steam may list a gamepad of its own
(Steam Input's) besides the one in the hands, and all of them merge into
controller 1 (each stick pushed furthest wins). In a vehicle the view is
as `vr.vehicle_view` says, and the vehicle steers and aims where the stick
does.

#### Sound from your head (`vr.hrtf`)

You hear from where your head is, as you see from there: the world's
sounds are placed about your head as it is tracked, its place and its turn
(left and right, up and down, and its tilt), each frame, not about the
game's camera (the body's facing, which on the flat screen moves only at
the game's 30 ticks a second). Turn your head and a Hunter behind you comes
round to your side; lean and a sound beside you is nearer one ear. A sound
from the world moves smoothly from ear to ear as your head turns: each
sound's place is given to the mixer each frame, a few millimetres being
enough to move it (on the flat screen, 15 cm), and the mixer ramps it across
each 10 ms it mixes, with no step.

- From where: the game's eye at its tick (as on the flat screen: the
  sounds are where their objects are at the tick, and the player's own,
  carried along, stay put about the head), moved as the view's eye is from
  it (your head's crouch, a vehicle's seat, the death's held eye) and by
  your head's place in the room. Turned as your head is this frame (as it
  is located when the frame begins, before it is drawn).
- Muffled from there too: a sound's obstruction (the line of sight from
  the listener to it, which dulls a voice behind a wall) and its occlusion
  (the level's clusters between) are judged from your head, not the game's
  eye: lean round a corner or stand up over cover and you hear plainly what
  you now see. Not while your head is through a wall, a door or a crate
  (the line from the game's eye to it blocked), nor outside the level: from
  the game's eye, as on the flat screen.
- The sounds placed about the listener rather than in the world (a
  looping sound's details: a bird, a gust, at random about you) are about
  your body, not your head: they stay where they are as your head turns.
- The HRTF (`vr.hrtf`, the default): each sound reaches each ear as it
  would your head's, not panned between them: a little later at the far ear
  (up to 0.72 ms), duller there and brighter at the near ear, a tone of its
  own from below or above, and a sound behind duller (11 dB at 8 kHz, 30 dB
  at 16 kHz): the stereo game's HRTF, as recorded from an Xbox ("3D audio").
  Behind and before, above and below are best told apart by turning your
  head, which the listener now follows. `false`: panned left and right,
  as on the flat screen (from your head all the same).
- Only the first player's, in the headset; on the flat screen, and played
  flat (`vr.enabled = false`), the sound is the flat game's.
- `debug.vr_audio_log` logs, each frame, where the sounds were heard from
  against the head the frame was drawn from (and, each tick,
  `debug.vr_test_sound`'s obstruction and occlusion, and whether from the
  head); `debug.audio_log`, each sound
  in the world playing (where it is from your head, its gains, and the
  HRTF's delays and filters); `debug.audio_record` records the mix to a
  WAV file; `debug.vr_test_sound` plays a sound held in the world (below).

#### Dynamic lights (`display.dynamic_lights`)

With `display.dynamic_lights = "enhanced"` (Video Setup > Graphics >
Dynamic Lights, on the flat screen too), the lights of plasma bolts,
needles, muzzle flashes, grenades and explosions are drawn for each pixel:

- A bolt's light glides with it. The game places a light attached to an
  object at each tick, and the objects are drawn between ticks; each light
  is now drawn on its object's marker as drawn, in both modes. A plasma
  grenade thrown on a50, frame by frame at 72 Hz: its light moved 0.139
  world units each frame in flight, where the tick's position moved 0.333
  every third frame and stood still between (`debug.dynamic_lights_log`).
- Bolts and needles light what they pass. On the Xbox their lights are their
  lens flares' only (`weapons\plasma rifle\bolt`, `weapons\needler\needle
  flare`: not dynamic); enhanced, each lights by its tag's color and radius.
- The structure is lit for each pixel through its bump map, the models
  through their normals, and the first-person weapon and hands by the
  lights near them where they are, in your hand (the game lit them by your
  body's two nearest lights): your own muzzle flash, which is moved to the
  first-person weapon's muzzle, your grenade, the bolts passing.
- A light reaches the structure's clusters the game's own pass would light
  with it, and no others: those its sphere floods into through the portals
  from where it is drawn (`structure_clusters_in_sphere`). The grid's cells
  are boxes of the world, so a plasma bolt in the next corridor lit this
  one's walls through the wall between; now each pixel finds its cluster
  down the structure's 3D BSP, from its point a little off its surface, and
  takes only its cell's lights that reach that cluster (xgpu.h).
- A closed door shuts its portal to the lights, enhanced or classic (on the
  Xbox a door is an object and never closed it: a light just behind a closed
  door lit the near side's walls). Each door is paired with the portals its
  collision polygons cover, at rest at either end of its travel; while it
  rests where it covers them, a light's flood doesn't cross them, and the
  game's own passes and the objects' lights leave out the clusters a light
  reaches only through them (`port/linux/game/door_portals.c`). A moving
  door is open. The AI's sight of light is the game's, unchanged.
- No light is left out: each pixel takes the lights of its cell of the grid,
  as many as the game draws (128 a window). But an object is not lit by its
  own lights whose tag says so (dont light own object), as the game has it:
  a Covenant door's light (`levels\a50\devices\small door\small door
  light`, red while it is locked) sits inside the door, and lit all of it
  grey or red, with a dark spot where it is. The game gives each model's draw the lights it leaves out
  (`render.h`'s `RENDER_LIGHTING_OWN_LIGHT`, in c[-57], which no vertex
  program of the game's reads), and its pixels pass over them.
- A glow is drawn about each plasma bolt in flight (a projectile with no
  model: a needle's or a grenade's own body would hide its middle), sized
  and colored by its light, in both eyes at its depth (both eyes in one
  draw, the foveated insets too), fading as it nears what is behind it. In
  the VR mode's eyes it is the light the bolt scatters toward each eye
  from a haze about it, worked out along each eye's ray ("Effects with
  depth", below).
- Vulkan draws the lights, grid and shoulder, and the glows, from shaders
  written as SPIR-V, prepared with the map's other pipelines as it loads.
- The light is added in linear light under a soft shoulder: a light's core
  comes up bright and fades softly outward, never clipping to a flat
  disc. An explosion (its tag's radius 10 world units) is bright about it,
  not over everything it reaches.

Its cost, on spark (`HALO_GPU_STATS=1 HALO_VR_GPU_TIME=1`, 1728 x 1728 eyes,
foveated, a50 with the plasma rifle firing in bursts): the GPU's time a
frame 0.97 ms enhanced, 0.93 ms classic, over 70 s. A pixel's cost grows
with the lights that reach it, not with the frame's; the Steam Frame's GPU,
several times slower, is to be measured.

#### Effects with depth

In the eyes, the game's effects (smoke, dust, sparks, explosions, muzzle
flashes' sprites, contrails, rain and snow: everything drawn with its
effect shaders) are drawn with depth, always (there is no setting; the
flat screen draws them as the game does):

- They face the head. A sprite that faces the viewer faces the centre of
  the head and stays upright in the world, so it holds still as the head
  turns and rolls, and both eyes see the same card (the game draws the 3D
  view once, from the head's centre, into both eyes). Near straight above
  or below the head, it stays upright toward a fixed axis of the world,
  never the view's.
- They are soft. Each pixel of an effect fades as it nears the wall,
  floor or object behind it (the depth the scene was drawn with), over a
  distance in the world of half its sprite's radius, so an effect meets the
  world without a hard straight line.
- They are thick. Each effect bitmap's thickness is baked from its alpha
  as the map loads (its silhouette's distance to the edge in each sprite,
  made a sphere's profile, smoothed, thinner where the alpha is faint) and
  kept with the texture. A sprite at least 2 degrees wide on the screen is
  drawn with it as a bulge toward the eyes (half its radius high at its
  middle, so puffs look round, not like balloons): each eye's ray meets the
  bulge's front where that eye's texel is drawn, so the two eyes see
  different texels and the effect has depth inside it, and it fades into
  the world from that front. Smaller sprites (sparks, rain, distant puffs)
  stay flat cards.
- A plasma bolt's glow (`display.dynamic_lights = "enhanced"`) is the
  light the bolt scatters toward each eye from a haze about it, its
  density falling off as the card's glow does across it: closed along each
  eye's ray, from the eye to the scene's surface. Unhidden it is the card's
  glow; a wall through it hides the part behind the wall, in each eye.

port/linux/vulkan/README.md ("The VR mode's effects") says how they are
drawn and what they cost.

### VR Tutorial

In the headset, the main menu's first item, VR TUTORIAL, lists its
chapters (a finished one says DONE); choose any to play it. Nothing opens
by itself at the start. It plays a game of this computer alone, Team
Slayer with no end on your own Blood Gulch, beside the red base, with four
bots that the training orders about: three against you, one with you
(`game/basic_training.c`, the bots' orders in `game/bots.c`). Each chapter
teaches one thing in a minute or less and ends with a small challenge that
uses all of it so far; the HUD gives its words in the HUD's font, names a
button as the HUD's prompts do (the runtime's name of the input in your
hand), lights that part of the controller in your hand with a pulsing
ball of light and buzzes that hand. A step done gets a line and the
countdown's beep, a chapter the countdown's end, and the next chapter
starts by itself.

| # | Chapter | Learn | Ends with |
| --- | --- | --- | --- |
| 0 | Fit check | turning | the comfort settings, on a screen of their own: snap or smooth turning, the comfort vignette, seated or standing, your height |
| 1 | Boots on the ground | look, move | a run to three marked spots (waypoints), the clock running |
| 2 | Weapons hot | aim, fire, reload | three still targets down on one magazine (out of rounds first: again) |
| 3 | Loadout | the foregrip, switch | a sniper rifle and a pistol on the ground, picked up, and a hit on a target going side to side with each |
| 4 | Hands on | the grenade's throw, the melee (a bot standing close) | three bots behind a boulder, one peeking out: a grenade on two of them, then a blow on one |
| 5 | Eyes up | the scope | (to come: a sniper duel) |
| 6 | Mount up | vehicles | (to come: a bot drives the Warthog, you man its gun) |
| 7 | Live fire | all of it | one on one against a bot that fights back gently (first to two kills), then two on two with a bot on your side (first to five); the other side first: again |

On the HUD, under the step, the D-pad's right skips to the next chapter
and its left goes back one (past those still to come); the pause menu's
CHAPTERS (in place of END GAME) lists them all. A chapter jumped to sets
itself up as it would be had you played those before it: you at its place
with its weapons and grenades, the bots at their posts. LEAVE GAME ends the
training. The finished chapters are kept in `vr.training_finished`;
`debug.training` starts at a chapter (and a step of it) from the main menu.
It is only this computer's game: nothing is sent to another.

### Settings

In the headset, Settings' VR Setup (below About; only there while the
game plays in VR) sets most of these with the left d-pad: VR Controls
(the hands, the aim, the gamepad's view, two-handed aiming, the aim assist, the melee
swing, the holsters, the physical crouch, the scopes (smart-link, at the eye or off), reloading by hand, turning, the vehicles' view and the view as you die) and, from its last row, VR Display (the play position,
the eye height, the world's scale, the HUD's and the menus' distance and
size, the resolution and the refresh rate, and first the dominant hand and
the sticks) and, from its last row, its
visor page (the HUD on the visor or flat, its depth, its wrap along the
visor, its lag and glow, its look on the glass, its reaction to the world, the
helmet's rim and its depth, the glass's shade, the shields' effects and
the strength of their energy). OK writes them to
`config.toml`, and they apply at once, but those marked RESTART:
`vr.height`, `vr.resolution_scale` and `vr.refresh_rate`, which the
headset's session is opened with, apply from the next start.

| Setting | Default | Environment variable | Function |
| --- | --- | --- | --- |
| `vr.enabled` | `true` | `HALO_VR` | `false`: play flat. |
| `vr.resolution_scale` | `1.0` | `HALO_VR_RESOLUTION_SCALE` | The eyes' images, as a multiple of the size that the headset recommends (from `0.25` to `2`). |
| `vr.refresh_rate` | `90.0` | `HALO_VR_REFRESH_RATE` | The refresh rate to ask the runtime for. `0`: the runtime's. When the runtime refuses it or gives another, the log lists the rates the display has (`vr: the display's refresh rates: ...`). |
| `vr.aim` | `"controller"` | `HALO_VR_AIM` | `"controller"`: the right controller aims and holds the weapon. `"head"`: the head aims. `"gamepad"`: a gamepad aims and plays, as on the flat screen, and the head looks about freely (above, "With a gamepad"). |
| `vr.gamepad_view` | `"camera"` | `HALO_VR_GAMEPAD_VIEW` | With `vr.aim = "gamepad"`: `"camera"`, the stick turns and pitches the view as the flat screen's camera, the head's turn on top (the most like the Xbox game, and the most likely to make you sick); `"level"`, it turns the view smoothly, and its pitch moves only the reticle; `"snap"`, the view turns a step of `vr.snap_turn_angle` each time the aim is more than that from it, and its pitch moves only the reticle. |
| `vr.dominant_hand` | `"right"` | `HALO_VR_DOMINANT_HAND` | The hand that holds the weapon: `"right"`, or `"left"`: the weapon in the left controller, drawn mirrored with both hands, the left trigger firing, the right hand on the foregrip, at the magazines (at the right hip) and throwing, the holsters on the left, the haptics swapped with the hands (above, "Left-handed"). Not with `vr.aim = "gamepad"`. |
| `vr.swap_sticks` | `"auto"` | `HALO_VR_SWAP_STICKS` | `"yes"`: the right stick moves (its click crouches) and the left turns (its click zooms, pushed down it ejects the magazine); `"no"`: as they are; `"auto"`: swapped with `vr.dominant_hand = "left"`. Not with `vr.aim = "gamepad"`. |
| `vr.weapon_offset` | `"0.15, -0.22, 0.30"` | `HALO_VR_WEAPON_OFFSET` | With `vr.hands = "game"`: where the weapon's grip is from the eye that the game poses it for, in metres: right, up, forward. |
| `vr.depth` | `false` | `HALO_VR_DEPTH` | `true`: give the runtime the eyes' depth too (`XR_KHR_composition_layer_depth`), for its reprojection. SteamVR on the Steam Frame could not make a depth swapchain for the OpenGL session the VR build had before it drew with Vulkan. |
| `vr.foveation` | `"eye"` | `HALO_VR_FOVEATION` | Foveated rendering (below, "How it operates"): each eye's image at its full resolution in an inset where you look, and at less about it, which draws half of the eyes' pixels (at the default `vr.foveation_inset`). `"eye"`: the inset follows the eyes, where the runtime tracks them (`XR_EXT_eye_gaze_interaction`; else as `"fixed"`); `"fixed"`: it stays in the middle of each eye's view; `"off"`: all of each image at full resolution. Not in VR Display; from the next start. |
| `vr.foveation_inset` | `0.5` | `HALO_VR_FOVEATION_INSET` | With `vr.foveation`: how much of each eye's image across and up is the inset (from `0.3` to `0.8`), at the image's resolution; about it, the image is drawn at this much of it (`0.5`: half across and up). Smaller is faster. From the next start. |
| `vr.late_latch` | `true` | `HALO_VR_LATE_LATCH` | The late latch (below, "How it operates"): each frame is drawn from where the head and the weapon's controller are just before it goes to the headset, located again by the renderer's thread, not where they were as the game began the frame; the game's work is the frame's as it was. `false`: as located when the game began it. |
| `vr.melee_gesture` | `true` | `HALO_VR_MELEE_GESTURE` | A swing of the right controller melees, as B does: a hard one in any direction, or a softer one with the right grip held ("Meleeing with a swing"). |
| `vr.holsters` | `true` | `HALO_VR_HOLSTERS` | With `vr.aim = "controller"`: the weapon you carry but do not hold is on your body, and the right hand reaching there and gripping draws it (above, "Holsters"). Y switches weapons as ever. |
| `vr.physical_crouch` | `true` | `HALO_VR_PHYSICAL_CROUCH` | The head crouching crouches the player: about 0.35 m below the standing eyes (`vr.height = "standing"`), or 0.25 m below the recentred ones (seated), and standing within 0.07 m of that stands (above, "Crouching"). The left stick's click crouches as ever. |
| `vr.scopes` | `true` | `HALO_VR_SCOPES` | With `vr.aim = "controller"`: the zoom magnifies a view of its own, as `vr.scope_view` says (above, "Scopes"). `false`: the game's zoom (nothing is magnified in the headset), whatever `vr.scope_view` is. |
| `vr.scope_view` | `"smartlink"` | `HALO_VR_SCOPE_VIEW` | With `vr.scopes`: `"smartlink"`, the right stick's click zooms as the game does, wherever the weapon is, and a wide magnified window opens about the reticle, at its depth (above, "Smart-link"); `"eye"`, the sniper rifle's and the pistol's scopes magnify the view within their lens while raised to an eye, and lowered do not zoom (above, "At the eye"); `"off"`, as `vr.scopes = false`. |
| `vr.smartlink_size` | `60.0` | `HALO_VR_SMARTLINK_SIZE` | With `vr.scope_view = "smartlink"`: how wide the zoom's window is, in degrees of the view (30 to 100); it is 16:9. The sniper rifle's and the pistol's are the flat screen's zoomed view: this is the sniper rifle's scope's frame in it, the pistol's to its scale, the zoomed view about them as wide as the HUD (`vr.hud_size`) or a fifth wider than the sniper rifle's frame. |
| `vr.smartlink_place` | `"reticle"` | `HALO_VR_SMARTLINK_PLACE` | With `vr.scope_view = "smartlink"`: where the zoom's window is: `"reticle"`, about the reticle at its depth, where the weapon aims (it moves with your hand); `"visor"`, on your visor where the HUD is (it stays before your eyes, as the flat screen does, and the weapon aims what it shows). Not in VR Controls. |
| `vr.scope_gun` | `"hidden"` | `HALO_VR_SCOPE_GUN` | With `vr.scope_view = "smartlink"`: how the weapon in your hand shows where it crosses the zoom's window: `"hidden"`, the window over it (no barrel in the view); `"ghost"`, faintly through the window (a fifth); `"visible"`, in front of the window. Not in VR Controls. |
| `vr.vehicle_climb` | `true` | `HALO_VR_VEHICLE_CLIMB` | With `vr.aim = "controller"`: a vehicle with holds (the Scorpion, the Warthog, the Ghost, the Banshee, the Shade) is climbed with the hands: grip a hold and pull, the view moving against the hands; lowered into a hatch by its rim, pulled to a seat by its holds, or with both hands on a gun's handles, you are in the seat, and pulled or pushed out of it by its holds (the Ghost: pushed off its handlebars), out ("Climbing into a vehicle"). X works as ever. |
| `vr.vehicle_zoom` | `"2 4"` | `HALO_VR_VEHICLE_ZOOM` | With `vr.scope_view = "smartlink"`, in a vehicle's seat whose weapon you aim, seen from the seat: the magnifications the right stick's click steps through in the zoom's window, then none (up to 4, each more than 1; `""`: the click does nothing there, as before). A vehicle's weapon with zoom levels of its own (none in the game's maps) has those. Not in VR Controls. |
| `vr.recoil` | `1.0` | `HALO_VR_RECOIL` | With `vr.aim = "controller"`: how far the weapon in your hand kicks as it fires, each its own way, from `0` (none) to `1` (above, "The weapons' feel"). Drawn alone: the aim, the shots and the scopes' views stay where you point. Not in VR Controls. |
| `vr.weapon_haptics` | `1.0` | `HALO_VR_WEAPON_HAPTICS` | With `vr.aim = "controller"`: how strongly the controllers feel each weapon firing, each its own way, and the hits on you, in the hand on the side they came from, in place of the gamepad's rumble for them, from `0` (none) to `1` (above, "The weapons' feel"). Not in VR Controls. |
| `vr.vehicle_flip` | `"lift"` | `HALO_VR_VEHICLE_FLIP` | How an overturned vehicle the game offers to flip is flipped (above, "Flipping a vehicle"): `"lift"`, by both hands gripping it low beside it and lifting together, fast (X reloads there); `"button"`, by X, as ever; `"both"`, by either. With `vr.aim = "gamepad"`, by X. Not in VR Controls. |
| `vr.grab_world` | `true` | `HALO_VR_GRAB_WORLD` | With `vr.aim = "controller"`: the hands take hold of the world (above, "Picking up a weapon by hand", "Pressing a control by hand"): a weapon on the ground the game offers is taken by reaching down to it with the right hand and gripping; a control the game offers to activate is pressed by pushing either hand into it. `false`: X alone, which works either way. Not in VR Controls. |
| `vr.manual_reload` | `true` | `HALO_VR_MANUAL_RELOAD` | With `vr.aim = "controller"`: reload by hand (above, "Reloading by hand"): the left hand takes another magazine from the left hip (the one in the weapon ejecting itself, or the right stick pushed down ejects it) and pushes it in, loaded at once (as a network game's client, after the game's reload time); the shotgun's shells one at a time; an empty weapon does not reload itself. X reloads as ever. |
| `vr.grenade_throw` | `"gesture"` | `HALO_VR_GRENADE_THROW` | With `vr.aim = "controller"`: `"gesture"`, a grenade is thrown by throwing it with the left hand alone (above, "Throwing a grenade with the left hand"; on foot the left trigger throws nothing); `"both"`, with the left hand or the left trigger; `"button"`, with the left trigger alone. |
| `vr.aim_assist` | `1.0` | `HALO_VR_AIM_ASSIST` | With `vr.aim = "controller"`: the aim assist (above, "Aiming with the controller"): near an enemy the game's magnetism would be drawn to, the aim is slow to leave it, and zoomed, is drawn gently toward it; how strongly, from `0` (none) to `2`. Zoomed, it reaches as far as the zoom's and is as wide as unzoomed (the flat game narrows it by the zoom's magnification, as its whole view is magnified; in the headset only a window is). The bullets' own autoaim is the game's whatever this is. With the left hand on a long gun's foregrip, half as strong again. The aim never moves while your hand is still but for that zoomed pull: away from a target it comes back to your hand's line only as your hand turns (not on its own as a reload, a melee or a kill loses the target), and a long frame (a hitch) does not reset it. |
| `vr.two_handed` | `true` | `HALO_VR_TWO_HANDED` | With `vr.aim = "controller"`: a long gun (any but the pistols, the needler, the flag and the ball) is aimed along the line from the right hand to the left while the left grip holds it by the foregrip (pressed within 18 cm of the line ahead of the right hand). The aim turns to that line over 0.15 s, smoothed, and back when the grip is let go. |
| `vr.hands` | `"arms"` | `HALO_VR_HANDS` | With `vr.aim = "controller"`: each first-person hand where its controller is (the right holding the weapon, its index finger on the trigger as far as the trigger is pulled; the left open, closing as the grip is pulled, and on a long gun's foregrip while it holds it). `"arms"`: the arms reach the hands from the shoulders (`vr.shoulders`). `"floating"`: no arms above the wrists. `"game"`: the game's arms, posed from the weapon in the right hand. A hand whose controller is not tracked is not drawn, nor its arm. In a cinematic seen from the player's head the hands are the controllers' too, acting on nothing (above, "Cinematics seen from your own head"). |
| `vr.shoulders` | `"0.19, -0.20, -0.07"` | `HALO_VR_SHOULDERS` | With `vr.hands = "arms"`: where each shoulder is from the eyes, in metres: out to its side, up, forward, turned with the body (the holsters' heading: it faces where the head does, follows it past a 40 degree turn, and slowly). From the eyes as they would be with the head level and turned with the body: the shoulders hang from the neck, so a nod or a turn of the head does not move them. |
| `vr.vehicle_view` | `"first_person"` | `HALO_VR_VEHICLE_VIEW` | `"first_person"`: in a vehicle's seat, the view is from the seated player's head, level with the horizon. `"third_person"`: the game's camera following the vehicle. |
| `vr.warthog_steering` | `"wheel"` | `HALO_VR_WARTHOG_STEERING` | With `vr.aim = "controller"`, in a Warthog's driver seat: `"wheel"`, grip its wheel and turn it to steer, the view turning with the Warthog ("Driving a Warthog by its wheel"); `"look"`, it steers where the right controller points, the view turned by the stick. |
| `vr.ghost_steering` | `"handlebars"` | `HALO_VR_GHOST_STEERING` | With `vr.aim = "controller"`, in a Ghost's driver seat: `"handlebars"`, grip its handles and turn them to steer, the view turning with the Ghost ("Driving a Ghost by its handlebars"); `"look"`, it steers and aims where the right controller points, the view turned by the stick. |
| `vr.scorpion_view` | `"feed"` | `HALO_VR_SCORPION_VIEW` | With `vr.vehicle_view = "first_person"`, in a Scorpion's driver seat: `"feed"`, you ride the body's climb in (and out), in the first person, into a closed cockpit inside the hull and see the world on a display all the way round you (true to size; the zoom within its front), the tank's hologram on the dash; `"hatch"`, you stand in the turret's hatch, the eye above the turret on its axis, seeing all about over the hull; `"inside"`, you sit in the driver's compartment at the front of the hull, seeing out through its vision blocks ("Driving a Scorpion"). |
| `vr.comfort_vignette` | `true` | `HALO_VR_COMFORT_VIGNETTE` | The edges of the view dim a little while the view turns fast with a Ghost steered by its handlebars, or it speeds up or slows hard. |
| `vr.seat_motion` | `"still"` | `HALO_VR_SEAT_MOTION` | With `vr.vehicle_view = "first_person"`: `"still"`, you stay in the first person all the way in and out: the eye follows the body's head as it climbs in and out, smoothed (no faster than 3 m/s), and once seated stays put in the vehicle, riding with it but not with a turret's turning or flinches, with no cut to black; `"blink"`, the eye stays where you stood as the body climbs in, and in the seat as it climbs out, and blinks (darkens and lightens in a quarter second) where it moves between places; `"head"`, it follows the seated body's head as the game animates it. |
| `vr.death_view` | `"crt"` | `HALO_VR_DEATH_VIEW` | As you die: `"crt"`, the helmet's view switches off as a CRT does and cuts to a death cam, a feed from beside your body (the right stick moves it about the body), until the game brings you back and the HUD boots (above, "Dying"); `"face"`, the view stays where your head was, the world dimmed and reddened, your body falling before and under you, and turns to the body in a blink if it lands out of sight, until the game brings you back out of the dark (above, "Dying"); `"still"`, the same, never turned; `"game"`, the game's camera pulling away from the body. |
| `vr.head_in_wall` | `"off"` | `HALO_VR_HEAD_IN_WALL` | Your head leaned or stepped into a wall or a pillar, or through it: `"off"` (the default), you see through it, as a black view is worse; `"fade"`, the view fades to black as your eyes go in (where the wall before them comes within 25 cm, black at 20 cm, just short of the game's near plane; black once they are in it or past it) and back as they come out, the HUD saying to step back, a scope showing nothing; not in a vehicle's seat (above, "Your head in a wall"). |
| `vr.training_finished` | `""` | `HALO_VR_TRAINING_FINISHED` | The chapters of the VR Tutorial finished, by their numbers (`"0,1,2"`), each DONE on its list; the game writes it ("Basic training"). |
| `vr.turn` | `"snap"` | `HALO_VR_TURN` | `"snap"` or `"smooth"` (with `vr.aim = "gamepad"`, `vr.gamepad_view` instead). |
| `vr.snap_turn_angle` | `30.0` | `HALO_VR_SNAP_TURN_ANGLE` | Degrees of each snap turn. |
| `vr.smooth_turn_speed` | `150.0` | `HALO_VR_SMOOTH_TURN_SPEED` | Degrees each second of smooth turning. |
| `vr.height` | `"seated"` | `HALO_VR_HEIGHT` | `"seated"`: the head where it is at the recentring is the player's eye. `"standing"`: the head `vr.player_height` above the floor is. |
| `vr.player_height` | `1.65` | `HALO_VR_PLAYER_HEIGHT` | Standing, the height of your eyes, in metres. |
| `vr.world_scale` | `1.0` | `HALO_VR_WORLD_SCALE` | More than `1` makes the world look larger. |
| `vr.hud` | `"visor"` | `HALO_VR_HUD` | `"visor"`: the HUD on the helmet's visor (below, "The HUD on the visor"). `"flat"`: a flat screen in front of the eyes. |
| `vr.hud_distance`, `vr.hud_size` | `2.0`, `60.0` | `HALO_VR_HUD_DISTANCE`, `HALO_VR_HUD_SIZE` | The HUD's distance in front of the eyes (metres) and width (degrees of the view). On the visor, the radius of its curve and the angle that it spans. |
| `vr.hud_lag` | `0.03` | `HALO_VR_HUD_LAG` | With `vr.hud = "visor"`: how far the HUD trails the head's turns, as the time constant of its smoothing in seconds (up to `0.2`), never more than 1.5 degrees behind. `0`: the HUD turns with the head exactly. |
| `vr.hud_depth` | `1.0` | `HALO_VR_HUD_DEPTH` | With `vr.hud = "visor"`: how far apart in depth the HUD's parts are, times their own distances from the HUD's (the four below), from `0` (all at `vr.hud_distance`, one layer) to `2`. Never nearer than 1 m. |
| `vr.hud_depth_tracker`, `vr.hud_depth_status`, `vr.hud_depth_weapon`, `vr.hud_depth_world` | `-0.55`, `-0.35`, `-0.25`, `0.5` | `HALO_VR_HUD_DEPTH_TRACKER`, `HALO_VR_HUD_DEPTH_STATUS`, `HALO_VR_HUD_DEPTH_WEAPON`, `HALO_VR_HUD_DEPTH_WORLD` | The distances from the HUD's (metres, at `vr.hud_depth` 1; nearer less than 0) of the motion tracker; the shields and the health; the weapon, its ammunition and the grenades; and the waypoints off the screen, at its edge (those on it, the teammates' triangles and the players' names are drawn in the eyes, over what they mark: below, "How it operates"). At the defaults: 1.45, 1.65, 1.75 and 2.5 m, the rest of the HUD (the crosshair, the messages) 2 m. |
| `vr.hud_tracker_tilt` | `20.0` | `HALO_VR_HUD_TRACKER_TILT` | How far the motion tracker tilts back, in degrees (-45 to 45). |
| `vr.hud_wrap` | `1.0` | `HALO_VR_HUD_WRAP` | With `vr.hud = "visor"` and `vr.hud_depth` above `0`: the HUD's corners along the visor's curve, from `0` (where the game puts them, as before) to `2`. At `1` the weapon's panel (its ammunition and the grenades), the shields' and the motion tracker's turn out from the HUD's middle by 7 degrees across and 5 up or down, toward the edges of the view where a glance finds them, and bend as the visor's brow and chin do: falling away toward the sides above (rising, below), by a quarter of the square of their angle across (the shields' meter, from its inner end to its outer, about 3 degrees). The waypoints, the names and the HUD's middle stay where they are. |
| `vr.hud_glow` | `0.5` | `HALO_VR_HUD_GLOW` | With `vr.hud = "visor"`: the HUD's glow on the glass, from `0` (none) to `1`. |
| `vr.hud_glass` | `1.0` | `HALO_VR_HUD_GLASS` | With `vr.hud = "visor"`: the HUD as light on the visor's glass, from `0` (none: as before, an opaque screen) to `1`: it covers 40% less of the world behind it than its light (the world shows through it), takes a little of the glass's gold, blooms more widely about its glow in the gold, and the glass's other surface reflects it faintly, blurred, a little below. |
| `vr.hud_react` | `1.0` | `HALO_VR_HUD_REACT` | With `vr.hud = "visor"`: the HUD reacting to the world as a helmet's display would, from `0` (none, as before) to `1`. Before bright light (a sunlit beach behind the motion tracker) the glass darkens behind each element, softly about it, and the element brightens a little; in the dark it dims to 70%; both follow the light behind it over about a third of a second. With `vr.visor_effects`, a hit on the shields (or on the health, without them) disturbs its projection for a moment (bands of it shifted across by up to a quarter of a degree and dimmed, fading in about a tenth of a second), and its bloom pulses red with the low shields' warning. |
| `vr.helmet_rim` | `1.0` | `HALO_VR_HELMET_RIM` | With `vr.hud = "visor"`: the helmet's faceplate about the visor, from `0` (none) to `1`: its lip at the very edges of the view, in depth, the brow and the chin, never a frame. |
| `vr.helmet_rim_depth`, `vr.helmet_rim_reach` | `0.10`, `0.07` | `HALO_VR_HELMET_RIM_DEPTH`, `HALO_VR_HELMET_RIM_REACH` | How far before the eyes the rim's lip is (metres, `0.05` to `0.25`), and how far in from the edges of the view it begins (a fraction of them, `0` to `0.2`): at the defaults, about 2 degrees of each eye's view at its outer edge, its top and its bottom (the log says how much). |
| `vr.visor_frame` | `0.4` | `HALO_VR_VISOR_FRAME` | With `vr.hud = "visor"`: the glass: the helmet's shadow on it from the brow and the chin, faint at the sides, and its faint gold, from `0` (none) to `1`. |
| `vr.visor_effects` | `true` | `HALO_VR_VISOR_EFFECTS` | With `vr.hud = "visor"`: the shields on the glass: their energy across it (the armour's own, below, "The HUD on the visor") as they are hit and as they recharge, rising to their level and flashing as they are full; its rim pulses red while they are low or gone (or while the health is low without them), giving way to their energy as they recharge; the HUD flickers as they break, and comes up as you take control. |
| `vr.visor_energy` | `1.0` | `HALO_VR_VISOR_ENERGY` | With `vr.visor_effects`: how strong the shields' energy on the glass is, from `0` (none) to `2`. |
| `vr.menu_distance`, `vr.menu_width` | `2.5`, `2.6` | `HALO_VR_MENU_DISTANCE`, `HALO_VR_MENU_WIDTH` | The menus' distance and width, in metres. |
| `vr.hrtf` | `true` | `HALO_VR_HRTF` | Hear the world's sounds as your ears would, on headphones or the headset's speakers, from their direction about your head: the time and the shadow of your head between your ears, and the tones your ears give a sound from above, below and behind (a model of a head's HRTF, "Sound from your head"). `false`: panned left and right, as on the flat screen. |
| `debug.vr_force_render` | `false` | `HALO_VR_FORCE_RENDER` | Draw the frames while the runtime says not to (the headset not worn), to measure them. |
| `debug.vr_test_turn` | `0.0` | `HALO_VR_TEST_TURN` | Turn the player this many degrees a second, for automated tests without hands. |
| `debug.vr_test_jitter` | `0.0` | `HALO_VR_TEST_JITTER` | Move the head by up to this many millimetres (and turn it as many hundredths of a degree) at random each frame, as a worn headset moves: for automated tests of what flickers when the view barely moves. |
| `debug.vr_test_head` | `""` | `HALO_VR_TEST_HEAD` | Hold the head still and level where it is first located (a simulated headset's head wobbles), for automated tests: `"0"`, or `"<degrees> <seconds>"` turns it left and right by as many degrees over as many seconds, smoothly (a sine of the frames' display times); `"<degrees> <seconds> <pitch>"` also pitches it up by as many degrees (less than 0: down), as looking down at the hip's holster; `"<degrees> <seconds> <pitch> <roll>"` also rolls it by as many degrees to the right (the right ear down). |
| `debug.vr_test_hands` | `""` | `HALO_VR_TEST_HANDS` | Hold the controllers still, for automated tests without hands: `"lx ly lz lyaw lpitch lroll, rx ry rz ryaw rpitch rroll[, grip[, buttons[, trigger[, head[, frames[, move[, down[, nod[, forward[, right[, stick x[, stick y[, right grip]]]]]]]]]]]]]"`, the left and right hands in metres right, up and forward from the recentred head and degrees of yaw (left), pitch (up) and roll (right) (a hand 10 metres or more out is not tracked), the left grip's pull (0 to 1), the buttons pressed for the pose's first 20 frames (A 1, B 2, X 4, Y 8, the right stick's click (zoom) 2048, the right trigger 65536, the left 131072, the right grip 262144, the right stick pushed down 524288), the right trigger's pull (0 to 1; less than 0, the index finger off the trigger, as when its touch senses none: "The trigger finger"), the head turned (degrees left), the frames the pose lasts (`0`: 288), the frames the hands take to move to it from the pose before, a step a frame (`0`: none; a swing, as fast as its steps), the head lowered (metres, as a crouch; moved with the hands: below), nodded (degrees up, about the neck 8 cm behind and 15 cm below the eyes, as a person's lower neck: looking 60 degrees down, the eyes come 9 cm forward and 14 cm down) and moved in the room (metres forward and right, as a lean or a step from where the head was recentred), each with the hands, and the left stick (right and forward, -1 to 1: driving) and the right grip's pull (0 to 1: a vehicle's handlebars) through the pose. A pose shorter than 20 frames presses its buttons only as long. Up to 512 poses separated by `;` are taken in turn (a pose a frame, of 1 frame moved in 1, poses a path frame by frame: a swing's curve) (the log says from which frame). With the hands posed, a cross marks each controller's grip and a line where it points, and white lines the arms' bones. With `vr.dominant_hand = "left"` the poses are a left-hander's, mirrored: the right hand is the weapon's, held by the left controller where the mirror puts it (right and left, yaw and roll, the head's turn and its move across, all the other way), the left hand the right controller, and the trigger, the grips, the stick and the stick's clicks are those of the controllers and sticks that do what they name (the left trigger, the turn's stick's click on the left stick), so a test of the right hand plays as a left-hander's. Below, a grenade throw scripted. |
| `debug.vr_test_death` | `""` | `HALO_VR_TEST_DEATH` | Kill the first player, for automated tests of the view as they die: `"<seconds> [kill\|grenade\|watch]"`, that many seconds after they first aim (a level's clock does not start at 0), once a run, as the script's `unit_kill` does, by a frag grenade's blast half a metre before them (their shields and nearly all their health gone first: the body thrown back), or killed and then the dead camera turned to the nearest living biped, as network co-op's spectating turns it to a teammate. From a second before, the log says how far the view moved and turned each frame, how tinted, dimmed and dark it was, and where the body was from the eye (how far, across and up, in view or not), and each phase's sums (alive, dead, back) with how much of the motion was seen (between frames not in full darkness), and each blink; with `debug.screenshot_directory`, the eyes six times a second from the death to 1.5 s after the player is back (24 times in its first half second). With `debug.vr_test_head = "0"`, the motion the player did not make. |
| `debug.vr_test_grenades` | `""` | `HALO_VR_TEST_GRENADES` | Give the first VR player these grenades as they first aim, for tests of the grenade held in the hand: `"<frags> <plasma grenades>"`. |
| `debug.vr_test_finger` | `""` | `HALO_VR_TEST_FINGER` | The right index finger on the weapon's trigger instead of the weapon's own (`game/vr_hands.c`, `trigger_fingers`), for tests: `"<rest> <rest> <rest> <pull> <pull> <pull> [<travel> [<off> <off> <off>]]"`, its curl at each joint from the knuckle at rest, from the idle animation's (less than 0: straighter), and how much more at a full pull (radians), how far back the trigger goes (metres), and its curl off the trigger (the trigger's touch sensing no finger; a test pose's trigger less than 0). |
| `debug.vr_test_flip` | `""` | `HALO_VR_TEST_FLIP` | Overturn a vehicle before the first player, once a map, 3 s after the player first aims, the level's AI erased (once a second), for automated tests of the lift (`vr.vehicle_flip`): `"<name> [roof\|side\|upright] [<metres ahead>]"`, a part of the vehicle's tag name (`"warthog"`; b30 has the Warthog, b40 the Ghost and the Scorpion too), on its roof (by default) or its left side, or upright (to enter it), broadside, its middle as far ahead as puts it within reach (by default). The log says where, how it lies each second and whether the player is in it (`vr flip: test vehicle's up`), each offer, and each step of the lift (`vr: flip:`). |
| `debug.vr_test_grab` | `""` | `HALO_VR_TEST_GRAB` | Lay weapons on the ground before the first player, once a map, 3 s after the player first aims, the level's AI erased (once a second), for automated tests of the grab (`vr.grab_world`): `"weapon <name>[ @ <metres ahead> <metres right>][; weapon ...]"`, up to two, a part of each weapon's tag name (`"plasma rifle"`; b30 has the needler and the plasma pistol too), 0.5 m ahead and 0.15 m right by default, across the player's way. Or `"control [<n> [<metres>]]"`: the map's controls listed, and the player stood before the nth nearest they could use in this part of the map (the nearest by default; c10 starts beside a holo panel, a10 and b30's beach have none), facing it, 0.6 m from its face by default; as a network game's host, flat (`debug.network_test`, co-op), the last player is stood there, and their machine, with the same setting, turns them to it. The log says, as they change, where each is from the head, what the game offers, how near the right hand is, a control's state (on, off), and what the player carries (`vr grab:`), and each grip and press (`vr: grab:`). |
| `debug.vr_test_weapons` | `""` | `HALO_VR_TEST_WEAPONS` | Give the first player these weapons in place of their own, the first in hand, once a map, 2 s after the player first aims (a level's script gives its own as the player takes control), for automated tests of the scopes: `"<name>[, <name>]"`, parts of the weapons' tag names (`"sniper rifle, pistol"`; b30 has no sniper rifle, a50 has both). |
| `debug.vr_test_target` | `""` | `HALO_VR_TEST_TARGET` | Place a still biped before the first VR player, for automated tests of the aim: `"<metres ahead> [<metres right> [<name> [free\|head]]][; <vehicle>]"`, a biped whose tag's name has this in it (`"grunt"` if none), 3 s after they first aim on foot standing still (a level's drop moves them), on the ground; after a `;`, in a seat of a vehicle whose tag's name has that in it, placed there (`"c gun turret"`: the Shade, on b40, c10 and d20; `"ghost"`, `"banshee"`), or with the name `-`, the vehicle alone, empty; turned left or right as little as puts it in sight, with no mind of its own (the level's AI erased, so that only the player's shots hit it), and again 2 s after it dies. The right controller held by `debug.vr_test_hands` points at its middle (`head`: its head; `free`: where `debug.vr_test_hands` points it), and each hit on it is logged (`vr aim: test target`). |
| `debug.vr_test_shake` | `""` | `HALO_VR_TEST_SHAKE` | Shake the controllers as a hand does, for automated tests of the aim steadied while zoomed: `"<degrees> [<millimetres>]"`, the right controller turned at random by about this much (RMS: half a slow wander, smoothed noise below 1.5 Hz, half a 9 Hz tremor), both moved by this much. |
| `debug.vr_aim_log` | `false` | `HALO_VR_AIM_LOG` | Log the controller's aim once a tick: where its line meets the world (and what: the structure, or the object's tag), how far the game's aim was turned to meet it there from the game's eye, how far from that point the unit's aim passes, whether the reticle is red, and the aim assist's target's magnetism level and how many of 9 points of its body are in sight from the controller (with `debug.vr_test_target`, how far the target's middle is from both, and its head from the game's aim); with `debug.vr_test_hands`, each frame, the controller's direction and the aim's, steadied (`vr aim steady`). |
| `debug.vr_throw_log` | `false` | `HALO_VR_THROW_LOG` | Log each step of a grenade thrown with the left hand (`vr.grenade_throw`): the grip taken (or why it holds nothing), the swing (or why a fast hand was none), the release's speed, power and direction, and the game's throw: when it began, its animations held or moved on to their release, and the grenade's place and speed. |
| `debug.vr_audio_log` | `false` | `HALO_VR_AUDIO_LOG` | Log, each frame, where the sounds were heard from (the listener: its yaw, pitch, roll and place) against the head the frame was drawn from, and the game's camera, and each tick `debug.vr_test_sound`'s obstruction and occlusion and whether they were judged from the head ("Sound from your head"). |
| `debug.vr_test_sound` | `""` | `HALO_VR_TEST_SOUND` | Play a sound of the map's at a point held in the world, for automated tests of the listener: `"<text> <seconds>[ <distance> <degrees>]"`, the first sound whose tag name has the text in it, again every so many seconds, so many world units (2) from the player's eye, turned so many degrees left of the view's heading (0: ahead); placed again if the player is carried a tenth of a unit away (a level's ride in). |
| `debug.vr_melee_log` | `false` | `HALO_VR_MELEE_LOG` | Log the right hand's swings that did not melee (`vr.melee_gesture`) too: how fast and how far each went, and why it was none (too slow, a holster, a throw, a reload, the tracking jumping). Each melee by a swing is logged whatever this is. |
| `debug.vr_test_weapon` | `""` | `HALO_VR_TEST_WEAPON` | Put a weapon in the first player's hand, for automated tests of the reload by hand: `"<text> <seconds>"`, that many seconds into the level the player's weapons are taken and a new one is in hand, the first of the map's whose tag name has the text in it (`"shotgun 15"` on d20, `"rocket 15"` on b30). |
| `debug.vr_test_seat` | `""` | `HALO_VR_TEST_SEAT` | Get into a vehicle's seat and out again, for automated tests of the view in a seat: `"<label> <seconds> [<seconds seated>]"`, the first player gets into the seat whose label has this text in it (`"gunner"`, `"W-driver"`, `"GT-gunner"`: the Shade) that many seconds into the level, as the action button does, in a vehicle of the kind made before them three seconds earlier (one found in the level, else of a kind the map has a tag for: `"G-driver"` makes a Ghost on b30, whose Ghosts come later; standing at the seat's entrance from two seconds earlier), and out again after as many seconds seated (10 by default). From a second before, the log says how far the view moved and turned each frame (and its heading and roll, the vehicle's heading, pitch and roll, the comfort vignette and the frame's time: degrees, seconds), how dark a blink made it, and each phase's sums (on foot, entering, seated, exiting) with how much of the motion was seen (not in a blink's full darkness), and each blink: with `debug.vr_test_head = "0"`, the motion the player did not make. |
| `debug.vr_test_head_wall` | `""` | `HALO_VR_TEST_HEAD_WALL` | Put the first player's eye at `"<x> <y> <z>"` (world units) once they have been on foot 2 s, once a run, for automated tests of the head in a wall (`vr.head_in_wall`), turned to face a point given after it (`"<x> <y> <z> <x> <y>"`, for views from a known place): `debug.vr_test_hands` then leans the head into the world from a known place, and logs, as the head moves and the fade changes, where the game's eye is and where the view looks, how far the head is from it, how far past the world it is, how near the world is ahead (within the near plane and 6 cm), and how dark the view is to be and is; and once the unit's collision radius and the near plane. |
| `debug.vr_test_fov` | `""` | `HALO_VR_TEST_FOV` | Each eye's field of view instead of the runtime's, for automated tests of what the edges of a wide view show: `"<outward> <inward> <up> <down>[ <cant>]"`, in degrees from the eye's axis, each eye turned outward by `<cant>` degrees (as canted displays are; the game's 3D view assumes the eyes look the same way, so only the visor and the helmet's rim are right with it). |
| `debug.vr_test_gaze` | `""` | `HALO_VR_TEST_GAZE` | The eyes' gaze instead of the runtime's, for automated tests of the foveation (`vr.foveation = "eye"`): `"<right> <up>[ <seconds>]"`, in degrees from the head's forward; with `<seconds>`, it jumps to the opposite and back every so many seconds, as the eyes do. |
| `debug.vr_foveation_show` | `false` | `HALO_VR_FOVEATION_SHOW` | With `vr.foveation`: tint red what is drawn at the periphery's resolution (fully about the inset, partly in its blend), to see the inset. |
| `debug.vr_gpu_time` | `false` | `HALO_VR_GPU_TIME` | With `debug.gpu_stats`, log elapsed render GPU timelines from the first render commands after the runtime's frame wait through composition, read without waiting (every 300 frames, `vr: elapsed render GPU timeline per frame`). This includes GPU stalls and any gaps in command submission, not only GPU busy time (`tools/gpu_busy.py` reads that from the kernel). Unavailable when the graphics queue has no timestamp support. The guest reads it and hands it to the host's renderer with VR's start, so config.toml's works as well as the variable. |

`debug.test_input = "pad"` (`HALO_TEST_INPUT=pad`) puts the gamepad mode
through its paces without a gamepad: it turns, looks up and down, fires,
throws a grenade, holds Back (recentring) and walks, a few seconds each in
turn, and logs each.

A grenade thrown with the left hand, scripted (b30, whose first throw the
game allows about 45 s in at 72 Hz), the right hand holding the weapon
ahead (`R` here stands for `0.2 -0.3 0.4 0 0 0`), the head still
(`HALO_VR_TEST_HEAD=0`), with `HALO_VR_THROW_LOG=true`:

```
HALO_VR_TEST_HANDS="-0.25 -0.45 0.15 0 0 0, R, 0, 0, 0, 0, 3200, 0;
  -0.20 0.05 -0.10 0 30 0, R, 1, 0, 0, 0, 90, 36;
  -0.15 0.0 0.45 0 0 0, R, 1, 0, 0, 0, 8, 8;
  -0.12 -0.1 0.6 0 -20 0, R, 0, 0, 0, 0, 400, 6"
```

(on one line): the left hand low for 3200 frames, then taking a grenade
and drawn back beside the head over half a second, swung 0.55 m forward
in 8 frames (5 m/s) and let go of, which logs the swing, the game's throw
beginning, its animation moved on to the release, and the grenade thrown
from the hand.

A crouch scripted (seated, `R` and `L` the hands at their places, `R4` and
`L4` 0.4 m lower), with the head still:

```
HALO_VR_TEST_HANDS="L, R, 0, 0, 0, 0, 1200, 0, 0;
  L4, R4, 0, 0, 0, 0, 576, 72, 0.40;
  L, R, 0, 0, 0, 0, 576, 72, 0"
```

stands, crouches 0.4 m over 72 frames, holds it, and stands up again: the
log says when the crouch is on and off (`vr: crouch:`) and, once a tick
while the crouch or the head moves, how high the view is above the
player's feet: the game's eye, what of its drop is taken back out, and the
head's own (`vr crouch:`).

A reload by hand, scripted (b30, the assault rifle; `R` as above, the head
pitched down, `HALO_VR_TEST_HEAD="0 1 -35"`):

```
HALO_VR_TEST_HANDS="-0.25 -0.45 0.15 0 0 0, R, 0, 0, 0, 0, 1300, 0;
  -0.25 -0.45 0.15 0 0 0, R, 0, 65536, 1, 0, 60, 0;
  -0.25 -0.45 0.15 0 0 0, R, 0, 524288, 0, 0, 60, 0;
  -0.22 -0.62 0.06 0 0 0, R, 0, 0, 0, 0, 40, 15;
  -0.22 -0.62 0.06 0 0 0, R, 1, 0, 0, 0, 40, 0;
  0.10 -0.60 0.22 0 0 0, R, 1, 0, 0, 0, 100, 20;
  0.16 -0.43 0.27 0 0 0, R, 1, 0, 0, 0, 200, 12;
  -0.25 -0.45 0.15 0 0 0, R, 0, 0, 0, 0, 400, 20"
```

(on one line): the right trigger fires a burst, the right stick ejects,
the left hand goes to the left hip and takes a magazine, comes under the
rifle and pushes it home behind the grip. The log says each step (`vr:
reload:` and `vr reload:`): where the magazine goes, from the recentred
head as the hands are placed here, how far off it was pushed home, the tick
it was pushed home and the tick it was loaded (the same), with the rounds
loaded and carried before and after, and the tick of the first trigger pull
and shot after it. With `HALO_SCREENSHOT_DIR` (and no
`HALO_SCREENSHOT_EVERY`), the frames as it is loaded and every 12 frames for
half a second after are written (the HUD's count).

`debug.gpu_stats` also logs the VR frames' timing, and
`debug.screenshot_every` writes both eyes (`eyes*.bmp`), the HUD
(`hud*.bmp`) and both eyes with the layers over them, as the headset shows
them (`view*.bmp`), and while a scope's view is shown (raised, or smart-linked)
its image (`scope*.bmp`).

The GPU's time is best read from the kernel: the process's
`drm-engine-gpu` time in `/proc/<pid>/fdinfo`, which `tools/gpu_busy.py`
prints each second as the GPU's busy share and, with `--hz`, as milliseconds
a frame (run it on the headset over ssh while the game plays: it needs no
setting, and costs the game nothing). The figures below were
measured with the OpenGL renderer the VR build had before it drew with
Vulkan (on the Steam Frame, Mesa's Zink on Turnip). On the Steam Frame (b30's
first outdoor area, SteamVR holding 72 Hz with the headset idle, the GPU at
its 903 MHz) the game keeps the GPU busy about 8 ms a frame at
`vr.resolution_scale = 1.0` (1728x1728 eyes), about 13 ms at 1.25 (on the
edge of 72 Hz), and at 1.5 the runtime drops to 36 Hz. At 90 Hz (11.1 ms)
the default scale leaves about 3 ms, so there is no anti-aliasing:
supersampling costs as above, and multisampling the eye pass
(`GL_OVR_multiview_multisampled_render_to_texture`, which Zink offers) cost
15 ms a frame at 2 samples, and drew the multi-pass shaders wrongly.
So the eyes' alpha-tested surfaces (b30's foliage, a10's grates and
fences, decals with holes) are tested once a pixel, and crawl as the head
moves: multisampling's coverage of their samples by alpha ("Anti-aliasing"
in "What operates"; alpha to coverage) needs multisampled eyes.
Foveated (`vr.foveation`, the default; below), half of the eyes' pixels
are drawn. On a DGX Spark (b30's first area, the game frozen, the GPU's
time from the eye pass to the present by a timer query, the least of
300-frame spans: the GPU was shared) the eye pass went from 11.6 to 7.8 ms
a frame with 3456x3456 eyes, and from 5.6 to 4.7 ms with 1728x1728 eyes,
where NVIDIA's GPU spends less of its time on pixels than the Steam Frame's
does; making the eye images from the four layers cost 0.2 ms more there.

### How it operates

- The host opens the OpenXR session with the Vulkan device of its
  renderer (`XR_KHR_vulkan_enable2`; `host/host_vr.c`), which the runtime
  chooses; a runtime without that binding gets no session, which the host
  finds before the window opens (`host_vr_probe`; "SteamVR on a desktop
  PC", above). The swapchains' Vulkan images stay on the host; the guest
  gets the views and the controllers through `src/vr_host.h`, whose
  structures hold only 32-bit values.
- The game draws its 3D view once a frame, from the centre of the head,
  with a field of view that covers both eyes (`game/vr_render.c`): the
  culling and the game's work are those of one view. That view has the
  game's 480-line viewport, so the size of an object on the screen, which
  picks its model's detail level, its lighting's refresh and its shadow, is
  scaled to an eye's lines over the eye's field of view (about 3.6 times,
  at 1728 lines an eye). The renderer draws
  each draw into both eyes at once with Vulkan's multiview, into the eyes'
  image, an image of two layers, which is copied into the runtime's
  swapchain image as the frame ends (`vulkan/host_vulkan_vr.c`). Each vertex that the
  game projected through clip space moves to its eye by a 4x4 for each
  eye, which `game/vr_render.c` makes each time the game sets a projection
  (`rasterizer_set_frustum_z`). The eyes are beside the centre, looking
  the same way, so only x and y move: each eye's depth is exactly the
  centre's. (Made through the inverse of the centre's projection, the depth
  lost its precision, differently each frame: some frames all beyond about
  100 world units went past the far plane, the water's edge flickered on
  b30's horizon, and, depth-clamped, a10's Pillar of Autumn showed its far
  side over its near hull.) The screen's other render targets have a
  layer for each eye. Draws in screen space are the same in both eyes.
- The late latch (`vr.late_latch`, the default): the game locates the
  head as it begins to draw a frame, and the renderer's thread on the host
  plays the frame a few milliseconds later. As it begins the eye pass it
  locates the head and the controllers again, at the frame's display time
  (`host_vr_locate_late`), and moves what the frame draws by how far they
  have moved since (`host/host_vr_stream.c`): each eye's 4x4 for each
  projection (the world's with the head; the sky's, drawn about the eye,
  with its turn alone; the first-person weapon's and the hands' with the
  head and the weapon's controller), as the view would have been made from
  there, and the layers' poses submitted with the eyes. The game's work
  (its culling, a little wider for it, its aim, sounds and HUD) is the
  frame's as located; the picture is the newest. The left hand is in the
  same model as the right, so it moves with the weapon's controller too
  until the next frame. Not with `debug.vr_test_head` (its head is not the
  runtime's) nor the right hand with `debug.vr_test_hands`. With
  `debug.gpu_stats` the host logs the time from the poses' locating to the
  frame's submission, as the game located them and as latched.
- Foveated (`vr.foveation`, the default), the eye pass draws four views
  in the same draws (multiview with four views, where the device has them
  and fragment storage-buffer atomics; `vulkan/host_vulkan_vr.c`),
  each `vr.foveation_inset` of an eye's image across and up (864x864 of
  1728x1728 by default): for each eye the whole of it, at that fraction of
  its resolution, and an inset of it, at its full resolution, about where
  the eyes look. Each eye's vertices move to its two views as they moved to
  its one, the inset's magnified about its place, so the game's work and
  its draws are as before; half of the eyes' pixels are drawn (as many as
  one eye's), and the GPU drops what is outside an inset before it shades
  it. The screen's targets have four layers, each layer drawn as its view
  is, and sampled at the point that the layer has (where an inset does not
  reach, as at the edge of a blur, from the whole eye's layer). The present
  makes each eye's image from its two layers (`vr_fovea_composite`): the
  whole eye's magnified (bilinear), and over it the inset, on the image's
  own pixels (its place snaps to whole pixels, so that as it moves, nothing
  in it crawls), blended in over 15% of its side from its edges (none at
  the image's own edges), the blend's corners round and its ends smoothed,
  so that no edge shows where the detail changes; the eyes' tint, the
  helmet's rim and the visor's glass are drawn after, into the images, at
  their full resolution. The inset follows the gaze
  (`XR_EXT_eye_gaze_interaction`, in the head's space, projected into each
  eye's view as its image was drawn: both eyes' insets on the same place in
  the world), smoothed: after a saccade (a jump of 3 degrees or more) over
  12 ms, otherwise over 80 ms, so that the eyes' drift and the tracker's
  noise do not move it; lost (a blink), it stays 0.3 s, then returns to the
  middle over 0.5 s. Without eye tracking it is in the middle of each eye's
  view (where the lens's axis is). The visibility tests (lens flares) count
  the whole eyes' layers alone, as before, so a flare is as bright in the
  inset as out of it; the eyes' depth is not submitted (`vr.depth`) while
  foveated. Neither the GPU's fragment density maps nor OpenXR's own
  foveation (`XR_FB_foveation`, `XR_META_foveation_eye_tracked`, which
  Valve lists for the Frame) is used ([the Vulkan README](vulkan/README.md)):
  the views are what draws the periphery at less. The log says what the runtime offers
  (`vr: the runtime's extensions`), what the driver has (`vr: the driver's
  shading rate and foveation extensions`), the foveation (`vr: foveation
  by ...`), and when the eyes are first tracked (`vr: the eyes' gaze is
  tracked`).
- The HUD and the menus are drawn into a target of their own, which is
  copied each frame into a layer: in front of the head in a game, in
  front of the place of the last recentring in the menus. The HUD's camera
  has the field of view of the layer, so the waypoints are in the correct
  place.
- The HUD on the visor (`vr.hud = "visor"`, `src/vr_visor.c`) is curved
  about the eyes: the game's 640x480 HUD is laid out in angles, across
  and up, so that each element is as large and as square at the edges as
  in the middle, and all of it at one distance. Where the runtime has
  cylinder layers (`XR_KHR_composition_layer_cylinder`, as Monado does) it
  is on a cylinder about the head; else (SteamVR 2.18 on the Steam Frame)
  on a quad whose image the copy draws curved, which from the eyes looks
  the same, its edges only a little farther (the log says which).
  `HALO_VR_NO_CYLINDER=1` does without cylinders, to test that. What the
  HUD projects from the world (the waypoints, the names, the reticle where
  the head aims) goes through the same curve
  (`vr_render_hud_to_screen`). The HUD's orientation trails the head's
  (`vr.hud_lag`): smoothed toward it, without a spring, so that it never
  overshoots and is still while the head is, and held within 1.5 degrees;
  its camera looks where the layer does, so the waypoints stay on what they
  mark, and the reticle where the head aims. The HUD's parts have depths
  of their own (`vr.hud_depth`): its draws are grouped by the anchor the
  game places each element by (`hud_draw.c`; `hud.c` holds the waypoints
  at the HUD's edge, and the messages, to groups of their own), each
  group but the middle's drawn into a target of its own and shown on a
  quad of its own (four more layers, `VR_SWAPCHAIN_PANEL`), its region of
  the HUD curved in its image as the HUD is, at its own distance, placed
  with the HUD's layer: from the head, each element is where it was, only
  nearer or farther, and the waypoints stay on what they mark. The
  corners' panels follow the visor's curve (`vr.hud_wrap`): each is turned
  out from the HUD's middle toward its own corner, and its region bent
  (its angle up less by its bend times the square of its angle across, as
  the brow falls away), the panel's quad placed and sized for the turned
  and bent region and the copy undoing both for each pixel, so that its
  elements keep their sizes and only move and curve. Quads,
  which every runtime has; the stereo depth is the compositor's, and the
  HUD's pixels never enter the eyes' images, whose depth is the world's.
  It stays in the compositor's layers, not drawn on the glass in the eyes'
  images, though it looks to be on the glass (`vr.hud_wrap`, `vr.hud_glass`,
  `vr.hud_react`): a layer is sampled once, at its own resolution (its text
  and the motion tracker sharp), and reprojected on its own, where in the
  eyes' images it would be resampled at theirs, reprojected with the world.
  And its depth is a comfortable one: at the glass's 0.105 m the eyes would
  have to cross to about 34 degrees and could not focus there (the
  headset's lenses focus at about arm's length or more), so it is shown
  as a real helmet's display is collimated, far beyond the glass: from 1.45
  m (the motion tracker) to 2.5 m (the waypoints), where the eyes fuse it
  without effort and it never doubles. Its layers are no larger than they
  were, none of them near (SteamVR drew a line across a near, wide quad:
  below). The look on the glass is the copy's (`vr_copy_hud_image`): its
  alpha less than its light, the glass's gold in it and its bloom, its
  faint reflection (a blurred copy 18 of its pixels below, at a tenth of
  its light). Its reaction to the world reads the eyes' images as drawn:
  a map of the world's light, 64 by 52, in tangents from the middle of the
  head (`vr_light_map`, 16 samples of both eyes for each of its pixels,
  linear), into which each frame's light is blended over 0.35 s; the copy
  looks up the light behind each of its pixels and, where it is bright,
  adds cover (dark) about the elements and brightens them, and where it is
  dark dims them. On a DGX Spark the copy of the HUD and its panels went
  from 0.10 to 0.19 ms of the GPU's a frame with all three on.
  The visor's glass is 0.105 m before the head, on the head exactly
  (the helmet does not lag): the helmet's shadow on it from the brow and
  the chin, the glass a faint gold, and the shields on it, from the
  player's unit as the game has it. It is drawn into the eyes' images, as
  the rim is (`vr_draw_visor`, multiview), each pixel where that eye's
  ray meets the glass, blended linearly as the compositor would, not a
  layer of its own: as a quad layer that
  near and that wide (it reached 80 degrees from the head's forward), the
  Steam Frame showed a straight diagonal line across it, in a different
  place in each eye, which made it hard to look at; SteamVR draws such a
  quad wrongly. Its pattern never ends in an edge: it reaches past every
  corner of both eyes' views as the runtime gives them (`xrLocateViews`:
  their fields of view and their turns, on any headset), and fades to
  nothing beyond them. It is under the HUD's layers now (they are the
  compositor's, over the eyes' images), which it no longer shades. Their
  energy is the armour's own: the unit's modifier shader (the Chief's
  `characters\cyborg\shaders\shield hit`, a plasma), its two noise maps
  (`characters\elite\bitmaps\plasma shield noise`) moving through the
  glass at their scales, directions and periods, combined as its pixel
  shader combines them (`rasterizer_xbox_plasma_energy.c`), coloured amber
  facing and blue grazing as its colours are, and as bright as the game
  makes the armour glow (the unit's function the plasma's intensity comes
  from: the Chief's 'shield glow source', from the shields' recent damage).
  As the shields recharge, it fills the glass from below to their level,
  brightest at its front, and flashes as they are full (the Chief's
  collision model has no recharging effect of its own, and its depleted
  effect is particles: no flash of the screen's to move onto the glass).
  More at the glass's edges than in its middle. The red warning stays
  toward the rim; the HUD's flicker as the shields break is three dips in
  under half a second. The helmet's rim (`vr.helmet_rim`) is drawn into
  the eyes' images (`vr_draw_rim`, multiview), before the head as the
  faceplate is: the visor's opening, wide and low, its lip just in from the
  edges of each eye's own view, its bevel and frame curving back toward the
  face, only its brow and chin to see (the sides barely, the corners not at
  all), fading in smoothly from its lip and out again beyond the view,
  with no highlight along it (no line, no edge); each eye sees its own
  side, both the brow and the chin, in depth. It is sized by the runtime's fields of view,
  so it stays at their edges on any headset. Other effects on the glass
  (water, dirt, cracks, reflections) would be drawn with it
  (`vr_draw_visor`). The copy adds the HUD's glow, a soft ring of its own
  light about each element.
  `debug.screenshot_every` also writes what the headset shows
  (`view*.bmp`): the layers drawn over each eye's image as the compositor
  would place them. With `vr.aim = "controller"` or `"gamepad"` the reticle is not in
  the layer but in the eyes (`vr_render_crosshairs`): drawn at the end of
  the eye pass where the aim meets the world (a line-of-sight test, its
  distance smoothed), in each eye by a scale and offset from the middle of
  the screen where the game draws it, as large as in the layer, each eye
  in a draw of its own (`halo_vr_draw_eye`). In the layer, in front of the
  head, it was placed for the head's pose as the frame was drawn, which
  the compositor showed it with at the pose of the display while it moved
  the eyes' images to that: it swam against the world as the head moved,
  stepped by the layer's pixels, and at the layer's 2 metres the eyes saw
  it doubled against what it aimed at. So are the marks the HUD puts over
  the world (`vr_render_world_marks`): the triangles over the player's
  teammates, the players' names above their heads and the waypoints on the
  screen (the campaign's, a multiplayer game's flags, ball and hill), each
  drawn at the end of the eye pass in each eye over what it marks, at its
  depth, as large as in the layer; the game projects each and draws it as
  ever, and a screen correction for each mark moves it there in each eye
  (`vr_render_world_mark`), in a draw for each eye (drawn in both at once,
  the right eye's triangles lost their tops). In the layer (the world's
  panel, 2.5 m before the head at the defaults) a teammate's triangle
  flickered over them in a network game: at the layer's distance, the eyes
  saw it doubled against a teammate 15 m away (about a degree and a quarter
  apart), it trailed the head's turns with the layer and stepped by the
  HUD's pixels while the teammate moved smoothly, and the glass's
  reflection and the hits' bands (`vr.hud_glass`, `vr.hud_react`) touched
  it. A waypoint off the screen stays at the HUD's edge, in its layer; in a
  frame without the eyes all are in the layer, as before. The eye pass
  draws its text (the names, the waypoints' distances) laid out for the
  HUD's pixels (`halo_screen_pixel_scale`), as large as it is drawn there,
  so the letters are where the HUD has them.
- The runtime paces the game (`xrWaitFrame`). A frame ends when the next
  starts, because SteamVR's `xrEndFrame` waits for the GPU. The views are
  located again just before the frame's draws. The game's ticks are
  interpolated, as on the flat screen. The frame is begun before the game
  reads its clock, and the game's time moves on by the time between the
  frames' predicted displays, so that the frames are as evenly apart in
  the game as the headset shows them (read when the last frame's work
  ended, they were 9 to 19 ms apart at 72 Hz, and what moved fast
  juddered).
- The view does not shake. The game shakes and knocks a player's camera
  (firing, explosions, hits, a level's scripted quake:
  `player_effect_get_camera_effect_matrix`), and the eyes were placed from
  that camera: the view moved by up to a few centimetres that the head did
  not move, which sickens. In VR the effect is still taken (its timers run,
  and the gamepad's rumble with them) but does not move the camera
  (`main.c`, `set_window_camera_values`). The hits are felt in the
  controllers (below), and the screen's flashes are drawn.
- The player's facing follows the right controller (or the head). Thus
  the netcode sees a normal player's aim. The first-person weapon is
  posed from a camera behind the controller, and drawn in both eyes as
  the world is. With both hands on a long gun, the facing and the weapon
  follow the line between the hands instead: still only an aim for the
  netcode.
- The game fires from its own eye (`unit_adjust_projectile_ray`: the
  unit's camera) and judges its red reticle and its bullets' autoaim from
  there along the facing (`aim_assist.c`). Given the controller's
  direction alone, its line was the controller's moved to its eye,
  parallel, 30 to 50 cm away (the weapon held low and to the right; more as
  the head leans or walks in the room away from the eye): with the reticle
  on a grunt's middle the shot went over its head, saved only where the
  bullets' autoaim reached: with the hand 0.9 m from the eye, a grunt 6 m
  away was red 22 ticks of 664 and was killed twice in five bursts of the
  rifle; the sniper rifle, zoomed, never turned red on a grunt 15 m away.
  So the facing is the direction from the game's eye (as it fires from it:
  `director_camera_deterministic`, crouched or not, or a vehicle's camera,
  which aims the seat's weapon) to where the controller's line meets the
  world, the reticle's point (`game/vr_aim.c`): taken as the player's
  control aims, with the poses the aim is taken with, placed in the world
  from the eye the last frame was drawn from (no tick has passed since),
  and the line-of-sight test's distance, not the reticle's smoothed one.
  No nearer than 1.5 m along the line, nor nearer the eye along it than
  three times the eye's distance across it, so that the aim swings by 18
  degrees at most. Measured on b30 (`debug.vr_test_target`,
  `debug.vr_aim_log`), the rifle held 0.53 m from the eye, low and right:
  the unit's aim passed 50 cm from the reticle's point before, 0 to 1 cm
  after, on foot, crouched by the head (the eye 0.37 m away) and in the
  Warthog's gunner seat (its camera 8 m behind); the grunt with the hand
  0.9 m away red 542 ticks of 547 and killed five times, and the sniper
  rifle's reticle red on it while zoomed.
- The game's magnetism moves a gamepad's look (`player_control.c`), which
  the controller does not use: the aim assist is `vr.c`'s
  (`aim_assist_step`), after the aim is steadied. As the player's control
  aims, `vr_aim.c` asks the game for the target its magnetism would be
  drawn to from its eye along the aim (`player_aim_assist_target`,
  `aim_assist.c`: the weapon's magnetism angle and distance at its zoom,
  the same targets) and tells vr.c its magnetism level and its middle's
  direction from the controller. The part of the hand's turn that takes
  the aim away from the target (less as much of it as follows the target's
  own turn, and none of a turn toward it) is slowed by half, times
  the level and `vr.aim_assist` (by 0.8 at most); zoomed, the aim is drawn
  toward it at 1 degree a second times the same. The aim stays
  within 3 degrees of the hand's, and away from a target comes back to it
  over 0.3 s, no faster than 6 degrees a second plus half the hand's turn.
  Not the point the game's autoaim aims at: that point lies on the line
  from the game's eye, and seen from the hand it moves as the aim does,
  which drew the aim off the target. Nor the target's middle, as it was:
  of a Shade's gunner that is behind the turret's gun, and zoomed the aim
  was drawn down off the head onto the turret (the user's "locks on the
  turret instead of the grunt"). Now `vr_aim.c` tests the target's autoaim
  pill (its pelvis to its head) at 9 points for being in sight from the
  controller (nothing between but the target itself: not the vehicle it
  sits in, which the game's own test counts as clear for its gunner), and
  tells vr.c the part in sight; the aim is held to, and drawn to, its
  nearest point (so not slowed along the body, nor drawn along it), and
  the target's middle is only how it moves. None of it in sight, no target.
  The game's own choice of target was right: only ever a biped, a vehicle's
  occupant found within it, never the vehicle; its bullets' autoaim is left
  as it is. Measured with `debug.vr_test_target = "<metres> 0 grunt head;
  c gun turret"` (a grunt in a Shade's seat, the hand pointed at its head):
  on c10 with the pistol at 2x, the aim was drawn from the head to the
  middle (2.6 degrees, the view centred on the turret's gun) before, held
  within 0.2 degree of the head after (5 of the 9 points in sight); on b40
  with the sniper rifle at 8x, 1.95 degrees off the head (40 cm at 12 m)
  before, 0.04 to 0.36 after. An Elite on a Ghost: held on its head, all of
  it in sight; on a Banshee: none in sight, no target; an empty Ghost or
  Shade: no target. Measured on b30
  (`debug.vr_test_target = "8 0 grunt free"`), the hand sweeping across a
  grunt 8 m away at 8 degrees a second: the aim on it 313 frames where the
  hand was on it 216 (`vr.aim_assist = 2`: 550), never moving against the
  hand; on a50 with the sniper rifle zoomed, the hand held 0.6 degrees off a
  grunt's middle 15 m away, the aim drawn to 0.07 degrees of it at 2x and
  8x, and back with the hand as the zoom ended.
- With a gamepad (`vr.aim = "gamepad"`) the facing is the game's own, from
  the stick (`player_control.c`), and the netcode sees it as ever; the
  view before the head's turn and move is the facing's yaw and pitch
  (`vr.gamepad_view = "camera"`), its yaw alone (`"level"`) or its yaw in
  steps (`"snap"`), and the first-person weapon is posed from the player's eye along
  the facing (not the camera, which shakes as the weapon fires), the
  game's arms with it. The reticle is where the facing meets the world, as
  the controller's is where its line does.
- The first-person weapon and the arms are two models posed by one
  animation graph, whose nodes the game builds each frame
  (`first_person_weapon_build_node_matrices`); `game/vr_hands.c` poses
  them again. Each hand's middle (its wrist and knuckles) is at its
  controller's grip pose, turned with the controller's pointing pose as
  the weapon's idle animation has it turned from the camera. For the
  right hand the camera is placed so; once the nodes are built, all of
  them are moved together (a rigid move, nothing changing shape) until the
  weapon's root (`frame gun`, hanging from `frame r wriste`; the needler's
  `frame body`) is where the idle pose has it from that camera
  (`weapon_hold`), so that the game's animations, which move the whole
  weapon and both arms about the camera (firing, the plasma pistol's
  charged shot, the vent, a melee, a reload, drawing, the idle's sway and
  the walk's bob), keep only what they move within the weapon and the
  right hand on it, and the weapon stays in the controller (the effects at
  its markers with it), whatever `vr.hands` is; the left wrist
  (`frame l wriste`) and its fingers are put there in the idle pose's
  shape, the fingers curled about the knuckles' line as the grip is
  pulled, and blended onto the weapon's foregrip as the left hand takes
  it: onto the animation's hand while it stays within 12 cm of the idle
  pose's on the weapon, and onto the idle pose's from 24 cm
  (`support_hold`). The right index finger curls as the trigger is
  pulled, and the weapon's `frame trigger` (the pistol's) moves back. How
  far it curls at rest and pulled is each weapon's (`trigger_fingers`, by
  the first-person animation's tag name), from the idle animation's finger,
  fitted to the weapon's first-person model as the game poses it: the
  finger's mesh against the model's, touching the trigger (the pistol's, the assault rifle's drawn one,
  below) as it goes back, or lying where a trigger would be, never in the
  weapon. The idle animation's finger runs along the pistol's trigger into
  its frame, and wraps into the front of the Covenant weapons' grips; the
  needler's grip still meets the finger a little, whatever its curl. The
  rocket launcher's finger lies flat along the front of its grip, off its
  corner, with no room for a trigger.
- Some first-person models have no trigger (the assault rifle's, the
  sniper rifle's, the shotgun's, the flamethrower's): their animation's index finger hooks
  round an empty gap under the receiver, ahead of the grip. So one is
  drawn there (`game/vr_trigger.c`), modelled for each to sit in the crook
  of the finger (`game/vr_trigger_model.h`, made by
  `tools/vr_trigger_model.py`): the assault rifle's an MA5B's, the sniper
  rifle's slimmer, the shotgun's broad and short, inside its own guard,
  the flamethrower's stout, raked forward out of its handle's underside,
  each a curved blade of rounded section, its face crowned where the
  finger lies, broad where it hangs from the receiver and curling forward
  to its tip below the finger, out of a low housing on the receiver's
  underside (202 vertices and 312 triangles each). Each is found by its
  model's tag name as a map is loaded, made once a map as a model part's
  buffers and drawn just after its weapon's model with the weapon's own
  shader, from its gun node, as the model is drawn (its lighting, tint and
  camouflage), the blade's faces sampling a fitting part of the weapon's
  texture (the trigger the rifle's paints but no face of its model shows;
  the sniper rifle's and the shotgun's receiver's underside; a bar of the
  flamethrower's frame), the
  housing's the receiver's underside. The blade turns back about its top
  as the finger pulls, its face going back as far as the finger's weapon
  has its trigger go (`trigger_fingers`); the flamethrower's, its pin
  below the finger, slides back and up along it instead; the housing
  stays. Only for
  those models (by their tag names): the world's weapons and the third
  person have none.
- The vehicles' models were made for the game's camera following them: the
  Scorpion's is a closed hull, its driver's head in the hatch's lid over
  an empty slot. For a seat of a vehicle's model, and one of its views
  where the vehicle has a setting for it, a cabin (`game/vr_cabin.c`,
  `game/vr_cabin_model.h`, made by `tools/vr_cabin_model.py`) puts the eye
  where it belongs (vr_seat.c takes it, and blinks to another as the view
  changes) and draws about it what the model lacks: meshes made once a map
  as a model part's buffers, each drawn from a node of the model with one
  of its own shaders just after the model is drawn (`render_objects.c`),
  for the vehicle the first player is seated in alone, their texture
  coordinates stored as the model's are (divided by its base map scale).
  The Scorpion's: inside, a driver's compartment ahead of the slot, under
  the front plate, its vision blocks open (the hull's own faces about it
  face out and are not drawn from inside); the hatch, a cupola ring on the
  seat: the game turns a Scorpion toward its driver's facing (vehicles.c),
  so a view turned with the hull would chase its own turn.
- The weapon's kick (`game/vr_feel.c`): the game tells it of each shot of
- The weapons' feel (`game/vr_feel.c`): the game tells it of each shot of
  the first player's weapon in hand as the trigger fires
  (`weapon_trigger_fire`, which a network game's client runs for its own
  player's weapon too), and of the damage each local player takes as it
  shakes their view (`player_effect_start`, on a client as the host's
  damage is replayed). The kick is a critically damped spring each shot
  strikes (its peak the weapon's kick, after a fortieth to a twelfth of a
  second), moved on once a frame; the first-person weapon's camera
  (`vr_render_weapon_camera`) is turned up by it about the controller's
  grip and moved back, so the weapon and the hands posed from it kick
  together. A scope's view is placed from the camera unkicked
  (`vr_render_scope_view`). Each weapon's kick and pattern are by its tag's
  name: the firing's damage effects, which kick the flat screen's view and
  rumble its gamepad, do not say how hard a gun kicks (the camera's impulse
  is none but for the plasma pistol's charged shot, and the sniper rifle's
  rumble is lighter than the pistol's), nor does the projectiles' damage
  (the rocket's is in its blast). The damage effect of the player's own
  firing (that of the weapon in hand, from no one) and a hit with damage
  are not given to the gamepad's rumble (`rumble_player_impulse`); the
  shields breaking is seen as the unit's shields go down, the same unit
  from frame to frame. The patterns are played by `src/vr.c` a pulse at a
  time as each comes due, at the frame (OpenXR's haptics: each pulse
  replaces the one before).
  turret, the eye on the turret's axis. The Banshee's: its canopy closes
  over the pilot in flight and faces out, so only the nose was seen; a
  cockpit about the pilot, on the hull a sill, a console with the
  Covenant's glowing panels and two handles, and on the canopy's node
  (made closed as the game poses it in flight, put open as the model is)
  the rails, a spine, a bow framing the view ahead and a shell behind the
  head, the view ahead and above left open. The view stays the player's in
  its seat: the game turns a Scorpion toward its driver's facing
  (vehicles.c), so a view turned with the hull would chase its own turn.
- The game throws a grenade in an animation: the throw button starts the
  unit's throw animation, its third frame puts the grenade in the unit's
  left hand, and its key frame (the cyborg's with the assault rifle: frame
8, 0.27 s in) lets it go, from
  just before the eyes, along the aim, at the unit's grenade velocity (let
  go of sooner, as when a flinch cuts the throw short, more weakly). The
  first-person weapon plays a throw of its own beside it, which lowers the
  weapon. A grenade thrown with the left hand (`src/vr.c`,
  `game/vr_grenade.c`): the swing presses the left trigger, so that the
  game's own throw begins, through its input and the netcode as any throw
  does; while the hand holds on, the throw animation (and the first-person
  one, which marks no release of its own: the unit's frame) waits a frame
  before its release, and when the hand lets go sooner, goes on to it at
  once (the grenade put in the hand first if it is not there yet); the
  grenade is then moved to the hand and its velocity turned along the
  hand's throw, its speed the game's times the throw's power. With the
  hands the controllers', the first-person throw is not played: the left
  hand is the player's, and the weapon stays in the right. The game's
  grenade, in the hand of the player's body from the throw's third frame,
  is not drawn in first person (nor is the body), so the grenade in the
  left hand is drawn by `game/vr_grenade.c` after the first-person weapon:
  the selected type's projectile model at the controller's grip, from the
  grip taking it until the game throws it (let go of, where the hand let it
  go). The thrown one starts at the point last drawn, and its first tick is
  drawn from there (`render_interpolation_object_from`), not swept from the
  body's hand. The hand's
  velocity is measured over 35 ms of its poses (at their display times),
  and the release's is the fastest of the last 0.1 s, as the hand slows
  as it opens. While the hand throws, the player's facing turns along the
  throw, which the netcode sends: on a client, its own copy of the
  grenade is the one that deals damage (reported to the host), and the
  host's copy, which the other players see, flies the same way, but at
  the game's speed, let go of when the host's animation lets go of it.
- With arms, the shoulders are below and beside the eyes, turned with the
  body: the heading between the head's and the hands', followed past a
  40 degree turn of the head, and slowly (so that looking about does not
  swing them). Each arm is two bones, the model's (0.31 to 0.33 m each):
  the elbow is where they meet (the law of cosines), bent down, out and a
  little back, and each bone is turned from the idle pose's to lie along
  the arm, the forearm twisted with the hand. Out of reach, the shoulder
  comes forward up to 5 cm and the arm stretches the rest. With floating
  hands, the arms are scaled to almost nothing at the wrists.
- The physical crouch (`vr.physical_crouch`, `src/vr.c`): the head's
  height from the recentred eyes (with 7 cm of hysteresis) presses the
  left stick's click, the game's crouch, which the game holds only while it
  is pressed; with it, the crouch is held at a full stick too
  (`player_control.c`, which otherwise stands a player pushing the stick
  all the way). The game's eye drops by its crouch (`biped->biped.crouch`
  times the biped's standing camera height less its crouching one,
  `biped_get_sight_position`) over a few ticks; `game/vr_render.c` adds
  that back to the eye while the head is low (just out of a vehicle the
  player is still crouched from before it, a frame before the crouch is
  pressed again), the crouch blended between the last two ticks as the
  camera is, and keeps doing so until the game has stood the player up
  again (else standing up would drop the view by the crouch still left). A crouch by a hand, with the head up, keeps the
  game's drop. With `vr.aim = "gamepad"` the weapon, posed from the eye,
  comes down with the head's crouch, and the reticle stays where the aim
  from the game's eye meets the world.
- The flip of an overturned vehicle (`vr.vehicle_flip`, `src/vr.c`,
  `game/vr_flip.c`): the game offers it as the player's action result
  (`players.c`, `player_examine_nearby_vehicle`, each tick on every
  machine, so a network game's client knows its own offer), which outranks
  every other. `player_control.c` asks `vr_flip.c` as it reads the
  player's input: with a flip offered, the lift's press sets the action
  bit, as X does, so the game, and a client's host, flips it as for X;
  where only the lift flips, X's action bit becomes the reload bit (the
  reload the action falls back to where it does nothing else). `vr.c`
  tells the hands' lift from the controllers' poses, before the holsters,
  the reload, the foregrip, the throw and the recentring read the grips,
  which leave alone a grip the lift has. The prompt is the HUD's own state
  message, our text in place of the map's (`hud.c`).
- The grab of a weapon (`vr.grab_world`, `src/vr.c`, `game/vr_grab.c`):
  the game offers a weapon on the ground as the player's action result
  (`players.c`, `player_examine_nearby_item`, each tick on every machine),
  the nearest the body of those it would offer
  (`player_set_action_result`); there `vr_grab_offer` keeps the first
  player's offered weapons, and among them offers the one the right hand
  is nearest (within 35 cm of its reach) instead, but on a network game's
  client, whose host decides pick-ups. `player_control.c` asks
  `vr_grab.c` as it reads the player's input: the offered weapons go to
  `vr.c` as lines in the head's axes (`vr_render_world_place`), which
  tells the hand's reach (after the holsters, which keep a grip squeezed in
  them) and its grip; once the game offers the weapon gripped (a tick
  later at most), the swap bit is set for three ticks, as X held sets it,
  so the game, and a client's host, picks it up as for X
  (`player_handle_weapon_swap`). `render_objects.c` draws the weapon the
  hand is nearest lit up as the holsters' are (`vr_holster.c`,
  `vr_holster_highlight_object`).
- The press of a control (`vr.grab_world`, the same files): the game offers
  a device control only where the player's aim meets its bounding sphere
  (`player_examine_nearby_device`, which a network game's host runs for a
  client by the aim the client sends). `vr_grab.c` tells `vr.c` the
  controls the game would offer were the aim on them (in reach of the body,
  able to change, front-facing: the same tests), each as its face (its
  `front` marker, facing the player's side for one used from both sides)
  and a radius; `vr.c` presses one as either hand's fingers reach its face
  from before it. Until the game offers it (or 10 ticks), and for the two
  ticks of its action, `player_control.c` takes the facing from
  `vr_grab_facing`: from the eye to the control's middle, as the grenade's
  throw takes it (`vr_grenade_facing`), so the action bit goes with an aim
  on the control, in the same ticks, to the host as to the game here.
- In a vehicle's seat (`vr.vehicle_view = "first_person"`) the eye is in
  the seat, and the player's body is drawn from it as the game seats it
  (`game/first_person_legs.c`'s `first_person_legs_vr_seated`, from
  `vr_render_body_seat`), moved so that the top of its neck is where the
  real one is with the head as recentred (10 cm behind and below the seat's
  eye, `vr_render.c`'s `base_position`, the eye before the head's offset),
  its upper body turned about its hips toward the real neck (no farther
  than 0.6 radians), leant back clear of the eyes and its head folded away
  as on foot, and its arms folded away where the VR mode draws its own
  (`vr_render_handlebar_hands`: in a seat whose camera follows the vehicle,
  the hands alone with the body drawn); standing in a cabin that says so
  (`vr_cabin_model.h`'s `standing`: the Scorpion's hatch). The Scorpion's
  driver is not hidden by its seat's flags (`scorpion-driver`: driver,
  gunner, third-person camera, not invisible) but by its hull, the seat's
  pose sitting him under the hatch; the VR mode hid the player's own unit
  in every seat (`vr_render_hides_object`), and still does for the scope's
  pass and for what is attached to a feed cockpit's vehicle (the body is
  drawn there through `first_person_legs_wanted`). The game animates the
  seated body, none of it the player's own motion: getting in sweeps the
  head 2.7 to 3.4 m over most of a second, getting out 1.7 to 2.7 m, and a
  turret's seat swings about the turret's pivot as it aims (where the
  controller or head points), the Shade's eye 0.65 m from it, with flinches
  when hit. With `vr.seat_motion = "still"` the eye follows the head's
  path as the body climbs in (and out), smoothed in the vehicle's frame
  (`game/vr_seat.c`'s glide: a critically damped spring over 0.12 s, no
  faster than 3 m/s), then is held in the vehicle (its root node's frame,
  posed between ticks as it is drawn) where the head is once seated, until
  the body climbs out; what is left between where the eye was and where it
  belongs (the seat's eye, a cabin's, the first person's once out) closes
  over 0.12 s, no faster than 3 m/s, with no blink. With `"blink"` it is
  held where it was standing as the body climbs in, and blinks into the
  seat and out of it. It rides with the vehicle, but the gun
  swivels in front of it instead of the eye about the gun. With `"head"`
  the eye is the seated player's head marker. The view turns as on foot
  (the stick and the head, never the vehicle): the vehicle steers and aims
  where the controller (or head) points, and the horizon stays level
  whatever the vehicle does. But in a Ghost's driver seat steered by its
  handlebars (`vr.ghost_steering`, `game/vr_vehicle.c`): once the eye is in
  the seat (the body seated; the blink in at its darkest), the view's heading
  (the player's axes, `body_yaw`; eased to it over half a second or more, no
  faster than 45 degrees a second, but all at once in a blink's dark) is the
  Ghost's root node's, as the frame draws it
  between ticks, eased over 0.05 s (the ticks' steps in its turn rate
  smoothed out); the eye is the seat's held level in the Ghost (its place
  turned by the heading alone), its shift by the Ghost's tilt let in over
  0.3 s; the handles are its "left hand elite" and "right hand elite"
  markers (where the Chief's hands are too as the game animates him
  driving; the Ghost has none for him), given to `src/vr.c` in the
  player's axes, which takes each as the grip closes within 30 cm, and
  turns the bars into the driver's facing: the Ghost's heading at its last
  tick turned by the error at which the game's turn toward the facing
  (`update_alien_scout_physics`: the lesser of sqrt(2 a e) and e / 2 a tick,
  a = 0.2 degrees a tick squared) is the turn the bars ask for, so that the
  error holds as it turns. Its aim line, which the reticle and the aim from
  the game's eye follow (`vr_aim.c`), is from between the handles along
  that facing. The first-person model, which the game does not draw from
  a seat whose camera follows the vehicle (`first_person_weapons.c`), is
  drawn there without its weapon (the arms alone), each hand holding its
  handle placed on it as the controller would be, upright along the Ghost,
  its fingers closed. The comfort vignette (`vulkan/host_vulkan_vr.c`,
  with `halo_vr_vignette`'s strength) multiplies each eye's image by a dimming beyond 50
  degrees from that eye's own middle (30 at its strongest) over 22
  degrees, by 65% at most, eased in over 0.12 s and out over 0.4 s.
  The Warthog's driver seat is the same seat (`vehicle_seats` in
  `vr_vehicle.c`, `struct halo_vr_seat`), steered by its wheel: the handles
  are its "left hand wheel grip" and "right hand wheel grip" markers, on
  its "frame steering wheel" node, which the game's steering animation
  turns; the wheel's axis is the cross of its grips about that node, toward
  the driver; the wheel's turn is the hands' line's about it from where it
  was as both took hold, and a quarter of it, to the tag's lock (30
  degrees), is the facing's error from the Warthog's heading (with the sign
  of its `vehicle.speed`): `vehicle_update` turns the wheels to that error
  itself (`update_human_jeep_physics` steers the front pair by it and the
  rear the other way). Its tilt is let in over 0.5 s. Its passenger's seat
  is ridden so too (`HALO_VR_SEAT_RIDE`: no handles, the hands as on foot).
  The game takes the facing of a seat without the third-person camera bit
  (the passenger's) as turned with the vehicle's tilt
  (`player_aiming_vector_from_facing`): `vr_vehicle_facing` turns the VR
  mode's facing back by that turn's inverse first (`player_control.c`). Its
  gunner's seat is ridden so too (`HALO_VR_SEAT_TURRET`): its handles are
  the "gunner left hand" and "gunner right hand" markers, on the chaingun's
  "frame gun" node, the hands held as they are turned, and it aims as the
  controller does on foot (the game's turret follows the gunner's aim at
  most at its tag's half a turn a second). A Banshee's pilot's seat is ridden as a
  passenger's (no handles: the right controller steers it, as the facing
  the game turns it toward), its tilt let in over 0.4 s; it flies, so the
  vignette takes the turn of its forward, its pitch's too, as its turn.
- Where the eye would jump more than 0.1 m (into the seat once seated, back
  to the player's own eye once out, to the game's camera following the
  vehicle or, with `vr.death_view = "game"`, the dead's, and back), it
  blinks: the view darkens over 0.1 s with the eye held, moves in the dark,
  and lightens over 0.15 s. The darkness multiplies the eyes' images as
  they are presented, all of each, before the helmet's rim
  (`halo_vr_eye_tint`, `vr_draw_tint`; the HUD's layer stays lit): a
  screen flash in the eye pass, as it was, covers the game's viewport
  alone, which the eyes' images reach past at their outer edges (the left
  eye's outer 3% stayed lit on spark's simulated headset). The game's
  director cuts between its first-person camera and the one following a
  vehicle in the VR mode, rather than flying between them for a second
  (`camera_change_pause`), which swept the view some 6 m, from behind the
  player into their head, on getting out.
- As the player dies (`vr.death_view`, `game/vr_death.c`) the game's
  director turns to its dead camera (`dead_camera.c`), which the VR mode
  took as the eye, and its heading as the view's (the dead do not aim):
  from inside the body it pulls out over three seconds to 2 to 6 world
  units from it, in a direction picked at random, 27 to 63 degrees above
  it, looking at it. With `"face"` and `"still"` the eye is held instead
  where it was the frame before (`vr_seat.c`'s, in a vehicle's seat too),
  and the view's heading is the player's, as the stick turns it: the game's
  camera is the director's as ever (what is drawn about it), but not the
  view, nor the sounds' listener, which is the head in the view ("Sound
  from your head"). The dead body is not the player's unit any
  more, so the game draws it whatever the camera; while its head is within
  0.6 m of the eye it is drawn shrunk into its neck (`render_objects.c`,
  from 0.3 m), and while any of its nodes is within 0.55 m the view is
  dimmed (by 85% within 0.25 m), the dead body's armour seen from within it
  and lit by its shields' last flash. The tint (the view times 0.68, 0.34,
  0.30 over 1.2 s), the dimming, the blinks and the dark are one more
  multiple of the eyes' images, as the seat's blink is (`vr_death_draw`).
  The dark comes over the last 15 ticks before the game brings the player
  back: the revert's (`main.c`'s timer, 92 ticks after the players are all dead:
  `main_vr_revert_ticks_left`) or the multiplayer respawn's (the player's
  `respawn_timer`); where neither is known (a client of network co-op), the
  view goes dark as the player is back. Back, it is held dark 0.1 s and
  lifted over 0.3 s, in steps of at most a thirtieth of a second (the frame
  a checkpoint is loaded in is long), while the eye's jump to its new place
  blinks (`vr_seat.c`). A blink of the death's own (0.1 s down, 0.15 s up)
  turns the view to a body landed out of sight (`"face"`: once it is slower
  than 0.5 m/s, from 0.8 s after the death, at the latest 1.6 s), or puts
  the eye at the game's camera when it watches someone else (the dead
  camera's unit is not the player's body: `director_vr_dead_camera`), once
  it moves slower than 1 m/s from 0.5 s after it turned to them (at the
  latest 2.5 s), and again 4 m on, at most every 2 s; never as the dark
  before the player is back comes.
- The head in a wall (`vr.head_in_wall`, `game/vr_headwall.c`): each frame
  on foot (in the first-person view, alive, no cinematic), once the eyes
  are placed (`vr_render.c`), the line from the game's eye (before the
  head moves it: the unit's physics keeps it 0.2 world units, 0.61 m, from
  the walls) to the eyes' middle and 5 cm on (the eyes' sphere) is tested
  with `collision_test_vector`, as the game's line of sight is
  (`_collision_test_for_line_of_sight_flags`: front faces of the
  structure, scenery and machines, not two-sided nor invisible surfaces)
  but without vehicles, ignoring the player's unit; how far the sphere's
  front is past the hit fades the view to black over 5 cm (black with the
  eyes' middle at the surface, past which the tests from it find nothing,
  front faces only). And from the eyes' middle, five lines ahead (along
  the view and 15 degrees off it up, down, left and right) as far as the
  near plane (`rasterizer_near_clip_distance`, 0.0625 world units) and
  6 cm: the nearest depth along the view fades it over 5 cm, black 1 cm
  short of the near plane, where a wall facing the eyes is clipped whole
  (and a little before which the edges of the view, where a rock bulges
  nearer than it is at the middle, see through already). The
  darkness rises to that at most in 0.05 s and falls in 0.25 s; it is one
  more multiple of the eyes' images (`vr_headwall_draw`, after the
  death's), and from half dark the HUD's state message is ours
  (`hud.c`, outranking the game's) and the scope pass is skipped
  (`render.c`), so neither a raised scope nor the smart-link sees through.
  A wall beside the head clipped at the edge of the view (leaning around
  a corner) does not fade it.
- The sky is drawn about the camera at a thousandth of its size, a few
  metres away: its draws move to each eye as from the centre of the head,
  so that it is at infinity. Its draws are depth-clamped rather than
  clipped by the near and far planes (its far side is near the far plane,
  and the union view, moved by the head, clipped parts of it some frames).
  The rest of the eye pass is clipped as the flat screen is.
  What the game projects to the screen itself (lens flares,
  their visibility tests, the light volumes' sprites) is drawn in screen
  space and moved to each eye as its point moves, by a scale and offset.
  The sun's glow (`rasterizer_ray_of_buddha`), a blur of the screen about
  the sun, is not moved.
- A raised scope (`vr.scopes`, `game/vr_scope.c`) is drawn in a pass of
  its own before the eye pass (whose state, the clusters seen, the lights
  and the scene, is then the eyes'): the game's 3D view once more, from the
  scope's eyepiece along the aim, its field of view the angle the lens
  spans from the eye over the zoom's magnification, into the middle 480x480
  of the 640x480 screen at a scale of its own (480 lines are 480 pixels at
  `vr.resolution_scale` 1, more or fewer with it, 256 to 768), in the
  game's ordinary one-layer targets (no multiview, no eye transforms). It
  draws no first-person weapon, no lens flares (their visibility tests are
  the eyes'), no objects' shadows, no weather and no HUD. At the present
  the middle square is copied into the scope's swapchain image, upside
  down for OpenXR, round, darkening to black at its edge, with its reticle,
  and shown on a quad layer at the eyepiece (`VR_SWAPCHAIN_SCOPE`), facing
  back along the scope, over the eyes' images and under the HUD's layers,
  for the eye looking through it alone (`eyeVisibility`): the compositor
  reprojects it as it does the eyes'. Its pass's shaders, without
  multiview, are a driver's to make as they are first drawn with; the pass
  is drawn once, unseen, the first time a scope is in hand in a map, so
  that the first raise does not wait for most of them (on spark the first
  raise took 0.44 s without it, 0.22 s with). Where each scope's eyepiece
  is on its first-person model is a table in `vr_scope.c`. On spark (b30,
  the pistol raised, against the same run with `vr.scopes = false`) the
  pass costs about 0.5 to 1.3 ms of the GPU's time and 1.5 ms of the
  game's a frame; confirm it on a Steam Frame.
- The smart-link's view (`vr.scope_view = "smartlink"`, `vr_scope.c`) is
  that pass too, while the game is zoomed (the player's zoom level, which
  the game's own click and unzooms set): the weapon's sight's, from the
  right controller along the aim's line (`vr_render_scope_aim`), its field
  of view `vr.smartlink_size` over the zoom's magnification, up as the
  world's: its middle is on what the line meets, however far. From between
  the eyes toward that point, as it was, it swung by the eyes' parallax
  each time the line crossed an edge and the point jumped along it (a
  Shade 12 m away against hills 200 m behind: 2.4 degrees over a few
  frames, 19 in the view at 8x); along the line it turns only as the aim
  does (on b40's Shade, swept across at 8x: no more than the aim, in any
  frame).
  For the sniper rifle and the pistol it is the flat screen's zoomed view:
  the pass draws all the 640x480 screen (not its middle 480 alone), and
  over the view the weapon HUD's screen effect (the scope's mask:
  `interface.c`, `interface_draw_vr_scope_screen_effect`) and the weapon's
  zoomed HUD alone (`hud_weapon.c`, `hud_render_weapon_zoomed`: all its
  crosshairs, as the flat screen draws them zoomed, and the elements that
  follow the zoom; not moved to the controller's point as the HUD layer's
  crosshairs are), laid out in the window the game gave the camera (the
  HUD's safe area, as on the flat screen); the copy keeps a 4:3 window of
  its middle square, the HUD's size or more, its edge feathered, and the
  eyes' pass dims the world about it (`halo_vr_scope_shape`). Its
  `scope-view<frame>.bmp` screenshot is the pass's image as drawn.
  Its image (the same copy: the window, its sight and readout, its glow,
  and its animation, the image's middle rows) is not a layer: the host's
  renderer (`vulkan/host_vulkan_vr.c`) draws it into both eyes' images
  after the foveation's composite, where
  each eye's ray meets the window's quad (`halo_vr_scope_window`: through
  the reticle's point, at its smoothed distance, facing back along the line
  from between the eyes to it, up as the world's), so that each eye sees it about the reticle, at its depth, over
  the world and the weapon in hand and under the helmet's rim, the visor
  and the HUD's layer. Where the eyes' depth is nearer than 1.2 m (the
  first-person weapon and the hands; foveated, the periphery's depth),
  `vr.scope_gun` lets the weapon through (a fifth, or all of it). Its image
  is 1024 pixels square at `vr.resolution_scale = 1` (480 for the eye's
  lens). The HUD's zoomed view is not
  drawn in the HUD's layer while it shows (`hud_weapon.c`, `vr_scope_shown`), and its shaders
  are made ready as the eye's are, the first time a weapon that zooms is in
  hand in a map. On spark (a50's start, standing still, the pistol zoomed
  and unzoomed every 8 s in one run) its cost was within the noise of the
  GPU's time, about 0.1 ms in 1 (b30's fight varies far more from run to
  run); the pass is the eye's, as large, whose 0.5 to 1.3 ms on b30 is the
  better guide. Confirm it on a Steam Frame.
- Zoomed, the smart-link's view magnifies the hand's shake as much as the
  world (2 and 8 times). The aim is steadied while it shows (`vr.c`,
  `aim_steady`; the game tells vr.c the magnification, `vr_aim.c`): a
  one-euro filter of the aim's direction, its cutoff 2 Hz over the
  magnification less one (2 Hz at 2x, 0.29 Hz at 8x), a third lower with
  the left hand on the foregrip, plus 0.15 Hz for each degree a second the
  hand turns (its turn smoothed at 1.5 Hz, so that a tremor's back and
  forth cancels and a swing does not), eased in and out with the zoom. The
  reticle, the view and the game's aim follow it (`aim_forward`, the
  aim's line); the first-person weapon follows the hand. Each frame steps
  it once from the last frame's state: the poses located as the game aims
  and those located again for the draws are each steadied from it, the
  later replacing the earlier. Measured with `debug.vr_test_shake = "0.4
  1"` on a50 (the sniper rifle; a shake of 0.55 degrees RMS, half a 1.5 Hz
  wander, half a 9 Hz tremor): the aim's change from frame to frame was
  3.2 times less at 2x and 7.2 times less at 8x (0.05 degrees, 0.4 in the
  view), its sway 0.6 and 0.5 of the hand's; with both hands on the rifle
  (the line between them sways 0.2 degrees) 0.1 to 0.15 degree at 8x,
  about a degree in the view. A 10 degree swing in half a second at 8x
  lagged by 1.2 degrees at most and was within 0.1 degree of the hand
  0.25 s after it stopped; at 2x, 0.7 degrees and 0.06 s. How it feels in
  the hand is the Steam Frame's to say.
- The sounds' listener (`game/vr_render.c`, `vr_render_listener`): the game
  places each sound in its listener's view each frame (`sound_manager.c`,
  `update_channels`), the listener built from the game's camera at the
  tick (`refresh_listener`: `observer_get_camera`, not interpolated), and
  the mixer (`src/dsound_sdl.c`) pans each voice from the place it is
  given, its own listener at the origin. In the VR mode the first player's
  listener is the head: the tick's camera, moved by the view's eye's move
  from the game's eye in the last frame drawn and by the head's place, and
  turned by the head as located when the frame began (`halo_vr_head`,
  sound being placed before the frame is drawn) and by the view's heading
  (the camera's own as it is then, in a cinematic). The places are resent
  to the mixer as they move 6 mm (`sound_dsound_xbox.c`, 15 cm on the flat
  screen), and the mixer ramps each voice's gains over each mix (512
  frames). Measured on b30 with `debug.vr_test_head = "90 16"` and the
  controllers held still: the listener's yaw, pitch and roll were the
  drawn head's within 0.03 degree each frame (3,700 frames), and on foot its
  place too, while the game's camera did not turn; in the skipped ride in,
  whose frames are many ticks apart, the tick's listener led the
  interpolated view by up to 2.7 m, as the flat game's does.
- The HRTF (`vr.hrtf`, `src/dsound_sdl.c`, `hrtf_place`) was then Brown
  and Duda's structural model (now a table recorded from an Xbox, "3D
  audio"): for each mono 3D voice a high-shelf of the pinna's shadow
  behind, a peaking notch (RBJ's), a 64-frame delay line, and for each ear
  a delay read from it (Catmull-Rom) and a one-pole one-zero head shadow,
  all ramped over each mix. Measured as above, with a
  sound 3 m away level with the head (`debug.vr_test_sound`,
  `debug.audio_log`, `debug.audio_record`): 90 degrees to the left, the
  right ear 0.63 ms later, the high frequencies 5.7 dB up at the left ear
  and 13 to 20 dB down at the right; behind, 5.3 dB less above 2.5 kHz and
  the ears all but alike; 40 degrees above, the notch at 10 kHz (7.7 kHz
  level). In the recorded mix the level between the ears above 3 kHz
  followed the head's turn from -12 to +10 dB, smoothly. Panned
  (`vr.hrtf = false`), the same sound (within its minimum distance, 9 m,
  so drawn to the middle) was at most 7.7 dB louder in one ear, with no
  delay. The mixing took 4.1% of a core of a DGX Spark (2.5% panned, 2.2%
  on the flat screen): the Steam Frame's cores are to be measured.
- The visibility tests (the lens flares') are counted by the pixel shaders'
  atomic counters (in a storage buffer, where the device has fragment
  stores), not by queries: Vulkan counts a query in a multiview pass in as
  many slots as views, which Zink, the OpenGL the VR build drew with on the
  Steam Frame before Vulkan, did not allow for, and Turnip's writes past
  them faulted the GPU (and could lose the device).
- The first-person weapon's own lens flares (the plasma pistol's charge, a
  ball of light at its muzzle; the tips' glow; the plasma rifle's vents; a
  muzzle flash's) are not tested in the eyes: they are drawn wholly visible
  (`rasterizer_lights.c`). The weapon is drawn over the world, which hides
  neither it nor them, and over the weapon itself they are masked where
  they are drawn, as on the flat screen. Their test is of a point a
  centimetre or two across at the marker, which the flat screen's pose of
  the weapon keeps in the clear; held in the hand, the weapon covers it
  from many sides: aimed with the eye behind the pistol, its charge was a
  faint sliver at the muzzle (b30 on spark), and the tips' glow was gone.

## What operates

| Area | Status |
| --- | --- |
| Game code | All 466 C files of the game. The changes are in "Game source changes". |
| Graphics | Direct3D 8 on Vulkan 1.3, in the host, with SDL3's window. A front end (`src/d3d8_device.c`) keeps the Direct3D state and turns each draw into a description that any graphics API can draw (`src/xgpu_backend.h`: the pipeline's key, the textures and targets it binds, the draw's ranges, all plain data); the Vulkan backend (`vulkan/`) draws them in the host, building the pipeline for a key once and keeping it (on macOS and iOS the Metal backend). The port translates the NV2A vertex shaders and register combiners into a description of their operations (`src/xgpu_shader.h`), which `src/xgpu_spirv.c` writes as SPIR-V (and `src/xgpu_msl.c` as MSL, for Metal). It decodes all the Xbox texture formats. The vertex and index buffers come from a copy of the Xbox memory on the GPU. |
| High-res HUD | The HUD is drawn from high-res assets in `port/assets/hud`: Aerocatia's and Jessie's high-res HUD art from Halo PC Restored r220 (`port/assets/hud/NOTICE.md`), at its own 4x the size of the maps' bitmaps, cut and placed by `tools/hud_assets.py` (layout) where the Xbox maps' sheets have each sprite, each Xbox sprite from the restored sprite whose shape matches it best, aligned by its content (the meters from the release's sheets in the Xbox channel order). Where it has nothing larger than the map's bitmap (the motion sensor's blips and sweeper, the health meter's base) the texture is drawn from an SVG redraw at 8x; the sniper rifle's zoom labels (2x, 10x: the restored ones say 8x) are set in Cyborg Interface Gothic, the high-res text's font, emboldened to the maps' weight and fitted to their size, place and spacing (issue 756). The build embeds them in the executable. When the game uploads one of those bitmaps, `src/hud_hires.c` gives the high-res texture in its place, if the bitmap's pixels are those of the English maps: another language's maps keep their own, upscaled. The sheets with text (the message icons, the reticle's warnings) are drawn sprite by sprite, each checked on its own cell's texels, so that every language's maps draw the pictures from the art beside their own lettering. The classic style's controller buttons (`display.hud_button_style`) are the art's button stencils in the buttons' colours, their letters cut out as the Xbox's are. The game sizes and places the HUD from its tags as before. `display.high_res_hud = false` turns this off. |
| HD effects | Stock effects are drawn sharper: the Assault Rifle's first-person muzzle flash (`effects\particles\flash\bitmaps\flash h ar fp`), its two 256 x 256 A1R5G5B5 pages redrawn as 1024 x 1024 A8R8G8B8 ones with mip levels (5.3 MB a page, 11.2 MB in all), and the blood: the 13 splat and smear decal sheets (`effects\decals\blood splats\bitmaps\`, 128 x 128 DXT1) and the 5 particle sheets (`effects\particles\solid\bitmaps\blood burst`, `blood generic burst`, `blood h impact`, `blood elite impact burst`, 128 x 128 DXT3, and `blood engineer`, three 64 x 64 pages), each redrawn as 512 x 512 (or 256 x 256) A8R8G8B8 pages with mip levels (1.3 MB a sheet, 23.7 MB in all). The texture cache takes that much more of those a map draws. Nothing is shipped but numbers (`port/assets/effects/effects.json`): the game reads the stock bitmaps out of the player's own maps (each map once for all its effects: Putput for most, Damnation and d20 for the rest), redraws them with `tools/hd_muzzle_flash.py`'s and `tools/hd_blood.py`'s math in C (`src/hd_effects.c`, on up to 4 threads) once (about 3.5 s in all on a desktop, 2.1 s of it the blood's), as a step of its start under the loading screen ("HD effects"; or as a map loads, if one comes first), and keeps it in the data folder's `hd_effects`, made again only when its source CRC or the recipe's version changes (Settings' CLEAR CACHES clears it). It is drawn in the map's bitmap's place as a mod's bitmap is (`docs/mods.md`), only where the map's bitmap is the stock one (its pixels' CRC-32); a mod's bitmap of the same name is drawn instead. `display.hd_effects = false` draws the maps' own bitmaps. |
| High-res text | The menus' and HUD's text is drawn with Cyborg Interface Gothic, by fizzy (`port/assets/fonts`, SIL Open Font License; a character it lacks with Overpass, under the same licence), in place of the maps' bitmap fonts, which are Interstate. `src/text_hires.c` draws each glyph from its multi-channel signed distance field (Viktor Chlumsky's msdfgen translated to C: `port/third_party/msdfgen`), in an atlas that a placeholder bitmap of the game stands for: the shipped fonts' characters (ASCII, Latin-1 and Windows-1252's) baked into it with the build (`tools/msdf_atlas.py`, `port/assets/fonts/msdf_atlas.zlib`), any other made with the fonts' outlines (read with stb_truetype, `port/third_party/stb`) on the thread that draws the text, as the first string that has it is drawn, before any of the string is (a millisecond or two, once); the shader takes the median of the field's three channels and smooths its edge over a pixel of the screen, so the letters are sharp at any size (720p to 4K, VR) and nothing is made again when the display's size changes; each glyph's quad, advance and ink are the font's box for it rasterized at the resolution the game draws at, so the text is laid out as it was when it was rasterized (`tools/test_text_msdf.py`); a character neither font has is drawn as the font's missing glyph, and no string is drawn from its font tag's bitmaps for want of a glyph (issue 841). The console's text (and the debug text, in the same font tag) is drawn with Hack Bold (MIT and Bitstream Vera licenses), a monospaced font, in place of the maps' small bitmap font. The game lays the text out from its font tags as before: each font is as tall as its tag's capitals, and narrowed where the tag's letters are narrower than the Xbox maps' (the fonts of a Custom Edition `loc.map`), so that its letters do not run into each other. The tags' widths are whole units of the 480 lines, not the font's, so each run of text (a line up to a tab, an icon or a change of style) is set with the font's own advances (and its kerning, where it has any: Cyborg Interface Gothic has none), its letters all as much closer or further apart as makes the run's ink as wide as the tag's, on which it is laid (`source/rasterizer/rasterizer_text.c`, `hires_text_glyph_offset`): the font's spacing, evenly, and the text where the game puts it (issue 744). `tools/text_spacing.py` measures every string of the menus and the maps against both (`tools/test_text_spacing.py`, with the maps). The prompts' A, B, X and Y buttons ("Hold X to swap for") are drawn where the Xbox draws its sprites of them, the text going on past them as it does (issue 754). The menus' titles (the screens' headers and the main menu's items) are pictures of text in the maps, so they are drawn as the high-res HUD is: `tools/title_assets.py` sets each one again in OpenCE, Roger White's public-domain Newtown respaced to match the maps' commercial title typeface (`tools/title_font.py`), at 4x the bitmap's size over its own plate or glow, each letter placed where the map's letter is, in `port/assets/titles`. The postgame carnage report's title is set over a hand-made SVG redraw of its panel (`port/assets/titles/svg`) instead. The A, B, X and Y button icons beside the menus' key labels and in their text ("Press A to Join") are drawn from hand-made SVG redraws at 8x the size of the maps' bitmaps (`port/assets/buttons`, made by `tools/button_assets.py`), in the same sizes and places. `display.high_res_text = false` turns it off. |
| Dynamic lights | `display.dynamic_lights = "enhanced"` (`src/d3d8_device.c`, `game/dynamic_lights.c`; Vulkan's `src/xgpu_spirv.c`, `vulkan/xgpu_vulkan_stream.c`): the frame's lights are a uniform block, and a 32 x 32 x 16 grid about the camera, its cells growing with the distance (out to 128 world units each way), a 128-bit mask of the lights that reach each cell (an integer 3D texture), and past the cells a mask for each of the structure's clusters of the lights that reach it (those the light's sphere floods into through the portals) and the structure's 3D BSP, from which each pixel finds its cluster, so that a light does not light through a wall (`game/dynamic_lights.c`, `src/xgpu.h`). The structure's lightmap pass and the models' per-pixel lighting (`display.per_pixel_lighting`'s, which this turns on) add the lights of their cell for each pixel, in place of the game's pass over the structure for each light and its two lights for each model. The vertex shaders hand on the world position: a model program's skinned position before it is projected, a structure's vertex as it is. The glows are a camera-facing quad each, projected as the game's programs are, faded against the scene's depth, sampled with the target drawn into without it. With Vulkan the block and the cells are its draw set's, written in the stream's order, and the glows' shaders are the SPIR-V emitter's. Metal draws them alike (`src/xgpu_msl.c`, `port/macos/xgpu_metal_stream.m`): the block and the cells (in buffers: the cells' masks in the texture's order) are copied into the frame's upload ring as the stream sends them and bound for the draws after them, and the glows' functions are the MSL emitter's, the SPIR-V emitter's operation for operation. A view that finds more lights than the 128 lit (512 on the desktop builds and the Mac, 256 on the Steam Frame: `include/halo_port_capacity.h`) lights the 128 that show most, each scored by its brightness times its radius over its distance as it was drawn last frame, those wholly behind the camera last (`game/dynamic_lights.c`, `dynamic_lights_rank`), classic lights too. |
| Anti-aliasing | Off unless `display.anti_aliasing` is set (`src/d3d8_device.c`). FXAA (written in the port) and SMAA (`port/third_party/smaa`, MIT licensed, at its HIGH preset, compiled as GLSL) are passes over the 3D view of each window, after the lens flares and before the HUD and the menus (`render/render.c`). The Vulkan backend runs them, their GLSL (`tools/vulkan_post_shaders.py`) compiled to SPIR-V when the port is changed (`vulkan/xgpu_vulkan_post.c`), its pipelines made when the setting is chosen and as a map is prepared. The Metal backend runs them too, the same SPIR-V written as MSL by SPIRV-Cross (`port/macos/xgpu_metal_post.c`, `tools/metal_post_shaders.py`). Supersampling (`display.supersampling`) draws the render targets the size of the screen at up to two times the resolution in each direction, and the display blit scales the frame down after the HUD; the FXAA and SMAA passes and multisampling's resolve are the targets' own, at that resolution. A post pass belongs before the scaling down: it finds the edges as the rasterizer stepped them, in the pixels drawn, where after the scaling down they are already partly blended and the pass would only blur them; it also keeps to the 3D view, under the HUD, which is drawn at the larger resolution too. Multisampling draws the back buffer and its depth buffer into multisampled renderbuffers, and with them any target that is drawn together with one of them (a mirror's view, in the secondary target with the back buffer's depth buffer), so that the attachments of a framebuffer are all multisampled or none is. A target's pixels are resolved into its texture before something reads the texture (as a texture, or at the display blit). Visibility tests count samples, divided by the samples of a pixel. An alpha-tested surface (foliage, grates) covers the samples of a pixel in proportion to its alpha past the reference (the sample mask). |
| Sound | Xbox DirectSound on SDL3 audio (`src/dsound_sdl.c`): PCM and Xbox ADPCM, mixed at 48 kHz in stereo or 5.1, with volume, pitch, mix bins, distance, pan, occlusion and obstruction, and the Doppler shift of moving sounds (`audio.doppler`); in stereo, the world's sounds through an HRTF, as the Xbox's (`audio.spatial`, "3D audio"). There are no cones (no sound of the maps has one). On 5.1 the game gets the AC-3 speaker setting of the Xbox and sends its 2D sounds to the center and back speakers, 3D sounds play from the front and back pairs as the Xbox's did, and the reverb plays from the front and back pairs. The mix plays at the Xbox's level, half of the voices' sum (-6 dB), as recorded on an Xbox. The game sends nothing to the LFE channel. |
| Input | XInput on SDL3 (`src/xinput_sdl.c`): keyboard, mouse, gamepads with rumble, and the debug keyboard for the console. |
| Files | The Win32 file functions and the MSVC file functions on POSIX, with the translation of Xbox paths. |
| Threads | Threads, events, mutexes, critical sections, interlocked operations and alertable waits. |
| Memory | The port reserves the Xbox memory at `0x80000000`. Thus the game gets the fixed addresses that it expects. |
| Saved games | The Xbox `UDATA` layout, with SHA-1 signatures. |
| Networking | Winsock on BSD sockets. System link on a local network and on the internet. |
| Bink video | The Bink SDK's calls (`src/bink_movie.c`) over FFmpeg's Bink demuxer and decoders (`src/bink_ffmpeg.c`; FFmpeg 8.1.3, LGPL 2.1 or later, fetched by `configure.py`: `port/third_party/ffmpeg`), in the game, when `display.movies` is on: the frames into the linear texture `bink/bink_playback.c` draws, the audio as a DirectSound stream. Off (the default), or without the movie files, which OpenH1 does not ship, the game skips the movies. |

## How the port operates

### The compiler

The game's sources were written for the MSVC compiler. Each build compiles
them with clang and options that give MSVC's ABI and semantics:

- The Linux builds (as Android and macOS) compile the game into the guest
  image (`generate_guest_image` in `tools/android_build.py`): the
  architecture's target (`x86_64-linux-gnux32` or `arm64_32`,
  `tools/guest_arch.py`), with `GUEST_FLAGS` for every unit (`-fshort-wchar`:
  16-bit `wchar_t`; `-ffp-contract=off`: no fused multiply-add;
  `-femulated-tls`; `-nostdinc`, as the C library is the guest's musl) and
  `GUEST_CODE_FLAGS` for the game and the platform layer
  (`-fms-extensions`: the MSVC extensions; `-fcommon`: tentative
  definitions, as in C89; `-fno-strict-aliasing`, `-fwrapv` and
  `-fno-delete-null-pointer-checks`: no optimisations that assume the
  absence of what MSVC tolerates; `-fno-omit-frame-pointer`).
- The Windows build (`tools/windows_build.py`) compiles for
  `i686-pc-windows-msvc`, which gives MSVC's ABI itself: 16-bit `wchar_t`,
  MSVC's structure layout, `__declspec`, calling conventions and COMDAT
  inline functions ([port/windows/README.md](../windows/README.md)).
- The tests that compile parts of the engine natively in the game's 32-bit
  x86 ABI (the harness, `tools/harness`, and the tag validator's
  `map_validate`: `tools/x86_game_abi.py`) compile for `i686-linux-gnu`
  (`-m32`) with `-fshort-wchar`, `-malign-double` (8-byte alignment of
  64-bit members) and `-freg-struct-return` (small structures and unions
  returned in registers, as on Win32). Nothing built so ships.

The game sees only the ISO C of its C library (`__STRICT_ANSI__`). Thus
POSIX names, for example `random`, do not conflict with the names of the
game.

These files supply the MSVC functions that clang does not have:

| File | Contents |
| --- | --- |
| `include/halo_linux_prefix.h` | The first header of each file: the architecture macros of the SDK, MSVC `__inline`, SEH keywords, `__declspec(selectany)`. |
| `include/` | Headers that add MSVC names to the C runtime headers. |
| `port/include/xdk` | The Xbox SDK declarations. The compiler reads this folder after all the other folders. |
| `tools/linux_msvc_semantics.py` | Makes a header that declares each struct tag at file scope, as MSVC does (`build/msvc_semantics`, for every guest). It also makes the header inline functions weak, as the COMDAT functions of MSVC. `game/msvc_comdat.c` gives one external copy of each. |
| `include/halo_linux_winsock_names.h` | Gives new names to the Winsock functions of the SDK. Thus they do not link to the glibc functions with the same names. |
| `include/halo_linux_source_fixups.h` | Declares the port's functions that the game's sources call. |

### The platform layer (`src/`)

- The files `posix_*.c` use glibc, whose structures have the 64-bit
  host's layout: the host builds them (`tools/linux_guest_build.py`), and
  the guest calls them through import stubs that
  `tools/android_posix_stubs.py` makes from `src/posix.h`.
- The other files include the SDK declarations through `platform.h`. Thus
  the compiler examines each definition against the SDK prototype.
- `src/halo_linker_common.c` gives weak storage for some globals of the
  January link, and for `fast_ftol_C` and `main_crash`.
- `main/d3d_intimacy.cpp` reads a private structure of the Xbox Direct3D.
  The port does not build this file. `src/d3d8_device.c` gives
  `d3d_find_flipcount`.
- The GPU driver cannot open the kernel's `trace_marker`
  (`src/posix_trace_marker.c`, which the host links). SteamOS keeps kernel tracing on for its GPU
  performance captures (`gpu-trace.service`), and its Mesa then writes a
  marker for each traced driver function: on the Steam Frame, some 480,000
  writes a second, which took the game from the headset's 72 Hz to about
  50 frames a second. The Steam Deck runs the same service, but its Mesa
  (25.3) has no markers to write: there the refusal
  changes nothing (measured: the same frame times and power either way).
  `HALO_GPU_TRACE_MARKERS=1` lets the driver write them, to capture with
  gpuvis.

### The renderer

The game draws through the Xbox's Direct3D 8. The renderer has two halves,
so that each graphics API (Vulkan, Metal) needs a backend and no copy of
its own of what the Xbox's states mean:

| File | Contents |
| --- | --- |
| `src/d3d8_device.c` | The front end: the `D3DDevice_*` functions and the device's state. It finds the render targets by the Xbox surface's address and numbers them, keeps the vertex shaders and declarations, the visibility tests' slots, the screen's size and scale, the mirror's pages and the VR mode's passes. For each draw it fills a pipeline key, the dynamic state, the textures bound and the draw's range. |
| `src/xgpu_backend.h` | What passes between the halves. It holds no Xbox value and no graphics API's. Each call is plain data: targets are numbers, guest data is a guest address and a size, and the backend keeps no pointer into the front end's memory. A few calls are answered at once (a texture's description, whether a pipeline's shaders build, a visibility test's count, a screenshot's pixels); the header says how each could wait for the frame's end. So the calls of a frame go to the 64-bit host as one stream ("The renderer's command stream", under "64-bit ARM"). |
| `vulkan/` | The Vulkan backend, the Linux builds' and Android's, in the host: the command stream's backend ([its README](vulkan/README.md)). In the VR mode it holds the eyes' images and the HUD's, and composes the frame for OpenXR (`vulkan/host_vulkan_vr.c`). |
| `src/xgpu_shader.h` | The vertex programs and pixel shaders, decoded once: `src/nv2a_vsh.c` decodes the NV2A vertex microcode, `src/nv2a_psh.c` the texture stages and register combiners. |
| `src/xgpu_spirv.c` | Writes SPIR-V from the decoded programs, for Vulkan. |
| `src/xgpu_msl.c` | Writes MSL from the decoded programs, for Metal. |

The host caches the textures (`src/xbox_textures.c` keeps only the
high-res replacements' lookup and the Custom Edition channel orders), and
the high-res replacements (`src/hud_hires.c`, `src/text_hires.c`,
`src/menu_files.c`) are images (`src/xgpu_images.c`).

### Presenting during map loading

Map loading keeps the game thread's activation order. A loading epoch begins
before the blocking work and presents an animated panel whose resources belong
to the platform, rather than to the map being replaced. Its animation uses
monotonic presentation time; it does not advance game ticks or take random
seeds. Queued rendering is retired before tags or a structure's storage are
released.

A switch of structure inside a level (a load zone: `switch_bsp`, from the
level's scripts or a saved game's) is no map load and shows no loading
screen: the frames drawn before it are retired, and the game's last picture
stays up until the new structure's first is drawn, as on the Xbox
(`scenario/scenario.c`). Nor does it hitch, as the Xbox's did reading the
structure from its disc: every structure of a map is read and checked as the
map loads, under its loading screen, and kept in memory as it was read
(`game/structure_bsp_cache.c`, at most 128 MB; a campaign level's are some
tens of megabytes), with its culling's buckets
(`game/structure_culling.c`), and its materials' shaders and pipelines are
made with the first structure's (`display.prepare_shaders`), so that a
switch copies the structure back and reconnects the objects to it. The
objects' memory pool checks only the ends of its list in a release build
(`memory/memory_pool.c`), not every block at each allocation, so a switch
placing hundreds of scenery objects (b30's 674) takes 1 ms, not 4. And the
host is told of a switch from the frame it is asked for in
(`game/load_zone.c`, `xgpu_backend_frame_extra`), so that the frame it is
made in starts early enough for its refresh. On a Ryzen 9 5900X (Vulkan) a
switch takes 1.4 to 2.6 ms of the frame, where it took 20 to 30 ms, and 550
to 730 ms more the first time into each structure. The renderer's copies of
the old structure's pages (the vertices' mirror, `src/d3d8_device.c`) are
made the new one's as the switch ends (`d3d8_mirror_rewritten`), before the
frame's draws read them: found by the draws, each run of them was a copy of
its whole 4 MB segment in the frame (27 at a10's switch into its seventh
structure, 8 ms of the GPU's), and the pages copied over are let go of by
the write tracking in runs (`host_memory_watch.c`), not one fault each.
`debug.bsp_switch_test` times the switches.

The loading panel uses g0atbutt's redraw of the retail loading picture
(`port/assets/loading`). Its compressed pixels are embedded in every build,
decoded once at startup and copied into the presenter's own storage. The
shared compositor preserves the picture's colors and adds the mask and
feedback glow at 640 by 480. Each backend presents those same pixels. The
animation uses elapsed time so it keeps moving during a blocked load; its
sweep is not a percentage of work completed.

The shared renderer prepares distinct pipeline and texture combinations in
bounded batches. Vulkan and Metal prepare their pipelines without drawing the
unseen enumeration or uploading its transient geometry. The host render thread
services loading presentation between records and while waiting for pipeline
compilation. Metal uses its independent presentation callbacks.

Vulkan can queue up to 512 owned native pipeline descriptions ahead of one
compiler worker. The render thread owns the pipeline table and publishes
completed handles; preparation drains every request before reporting ready.
Ordinary drawing always waits for an actual pipeline handle.

OpenXR uses the same loading epoch and panel. It submits fresh predicted poses
in a world-anchored scene while loading and transfers frame ownership back to
gameplay when its first image is ready. Waiting for the runtime's next frame
does not stop the render thread from consuming preparation work. Backend
presentation details do not change the shared map loader or simulation order.

### Measuring map loading

For a separate visual diagnostic run, set `HALO_LOADING_CAPTURE_DIR` to an
existing private directory. The hosts read back their rendered
loading image twice per load: after its first frame and after half a second,
when the load lasts that long. Files are `loading-<epoch>-<serial>.ppm`.
These are GPU image readbacks; they stall rendering and must never be enabled
in timing runs. Leave the variable unset for normal operation. OpenXR captures
show the loading panel's pixels; runtime pose traces and the submitted quad's
space separately establish its placement. Convert retained evidence to PNG
and remove temporary captures after inspection.

`HALO_LOAD_TRACE=1` records the map's loading phases, file requests, renderer
preparation and presentation boundaries. Use the environment variable for a
guest build so both the game and host record their work. Thread CPU times
belong to the recorded owner; `-1` means that clock is unavailable. Nested
phase times overlap and must not be added. Detailed per-draw timing can
materially slow preparation, so compare normal runs too.
Vulkan's `pipeline_seconds` and published `driver_seconds` sum wall time inside
driver creation calls. That work overlaps enumeration; the sum is neither
thread CPU time nor additional loading latency. Worker `driver.begin/end`
records time the calls, while render-owner `request/published` records track
their lifetime in the preparation queue.

Each loading epoch's presentation summary includes `actual_boundaries`: the
gap from the preceding game picture to the first loading picture, the largest
gap between loading pictures, and the handoff to the first game picture.
Unproven boundaries are `null`. The conservative bracketing metric remains
separate: it can include the interval from the first to the second game frame.
Vulkan and OpenXR timestamps describe submission returns;
Metal uses drawable presentation times, including callbacks received after
the loading epoch ends. These timestamps do not all prove physical display.

On Linux, the loading runner starts each map directly, offline, in a private
directory. It retains logs and JSON evidence and removes its run folders.
For example:

```sh
python3 tools/load_benchmark.py --halo build/linux_x86_64/halo \
    --data assets --out /path/on/disk/load-results --maps bloodgulch a10 b30 \
    --os-cache cold warm --game-cache reused --shader-cache reused
```

The output directory must be new and on a disk filesystem, not tmpfs. Cold
runs evict only the requested map, `ui.map` and private decompressed cache
files, then verify that their pages are absent with `mincore`; warm runs
read them and verify residency. This describes the OS file cache separately
from reusable decompressed maps and shader cache files. Each run starts a
new process. Driver-internal caches may need separate auditing. `--all`
selects all 24 stock maps. Any exception, malformed trace or reported missed
pipeline preparation fails the run while keeping its evidence. `--keep-going`
continues later runs after a failed launch and still exits with failure;
cache-state verification failures always stop the measurement.

The default display is offscreen. `--video-driver x11` selects an explicitly
provided private virtual display for windowed checks. Vulkan present returns
and OpenXR submissions measure application progress, not a physical screen's
refreshes. Metal's callback also records the drawable's actual presentation
time. The first game-frame submission is not necessarily the first playable
frame: a skipped cinematic can immediately load another BSP. Presentation
gaps in the JSON cover the whole run; inspect the map's phase boundaries
when attributing them to loading.

### Determinism

The game's simulation, its ticks, is a function of the map, the game's
random seed and the players' input of each tick: the same game played
again with the same input leaves the same game state after every tick.
What the game takes from outside the input should be only presentation:
what is drawn between the ticks, what is heard, what the texture cache has
loaded. (At different frame rates a10 plays the same; Blood Gulch's
contrails, which a tick adds points to, still part by the frame rate.)

- Random numbers. The global seed (`random()`, the game's own) is set from
  the game's seed at a map's start and taken only in the ticks (and once
  at startup, for the periodic functions' tables). The
  local seed (`local_random()`, which picks the decals, the effects and
  the particles) is set from the game's seed at a map's start too, and is
  two: a taker in a tick takes the ticks' local seed, one between the
  ticks (the particles moved each frame, the camera's shake, the
  renderer, the menus) the frames' (`math/random_math.c`), so the ticks'
  moves only in the ticks and in their order, however many frames are
  drawn between them. What is only seen and is also made between the ticks
  takes the frames' in a tick too (`random_math_port_begin_cosmetic`): the
  contrails, and the decals, which an effect a particle makes as it strikes
  makes in a frame, and whose takes of the seed depended on what the frames
  left of them (the vertex cache's room, the locked decals). The sounds have a seed of their own
  (`sound/sound_manager.c`), and the debug allocator's fill another
  (`cseries/debug_memory.c`): the sound manager picks as the mixer plays,
  by the clock. A speaker's sound is the one exception: the game picks its
  permutation at its start, from a seed of the speakers'
  (`sound/game_sound.c`), as its mouth moves to it.
- Time. The ticks read only the game's time. The speakers' mouths move in
  the ticks, from the ticks since the sound began; the wind steps once a
  tick, and so does the scripted camera's time left, which the scripts'
  `camera_time` reads (the frames between move the camera on from where the
  tick left it: `camera/camera_scripting.c`).
- What the ticks keep. Not the sound manager's indices, which are the
  mixer's (a unit's speech, the first-person weapon's sound), nor the
  decals, which are the frames' (above). What the game
  fills on the stack and copies whole into the game state (a unit's speech
  item and its AI packet, a particle's data) is zeroed first, its padding
  too, or the bytes it leaves are whatever the stack held, which any change
  to the code moves. So is what a function gives back through a pointer
  on every return, not only on some: the AI's test of a friend's line of
  fire (`ai/actor_perception.c`), which left the caller's vector unset.
- The sound's clock. The sound manager times its sounds by the clock, and
  what it decides by it reaches the game state: the HUD's sounds' handles,
  the sound classes' fades, the looping sounds' states and the slots they
  free, which an object's next looping sound takes. With the frames' time
  fixed (`debug.frame_time`, `debug.fixed_step`) it is the frames' time
  instead, the mix keeps step with the frames with no device, and a sound's
  read is waited for (`game/frames_clock.c`), so that two runs of the same
  input hear the same.
- A new network game's seed is the clock's (`debug.random_seed` fixes it).
  A network test's lobby (`debug.network_test`) runs by the network's clock
  (its messages, its joins, the start), so it is not as many ticks each
  time; its frames and sounds leave the frames' allocations and the HUD's
  sounds' handles as they were, after a lobby of another length.

The determinism check is `debug.determinism_log`: a line a tick in a file
of its own, with a hash of the game state as the tick left it (of each of
its allocations too), the two seeds, every taker of a seed by its call
site (in the tick, between the ticks, on another thread), the clock's
readers in the tick, and a hash of each frame drawn. `debug.frame_time` gives each frame the same time, so
that two runs draw the same frames, and the scripted player
(`debug.test_input`, `bot:<seed>`) plays on the game's ticks. Two runs,
compared by `tools/determinism_compare.py`, first differ where something
besides the input reached the game; it names the takers (from the
executable's symbols, or the guest image's: `build/linux_arm64/halo_guest.elf`)
and the allocations, and `debug.determinism_dump` writes the game state at
a tick for the tool to compare byte by byte (by data array element, by
object), and that tick's first frame as a BMP. For example, a10 twice:

```sh
HALO_DETERMINISM_LOG=determinism.txt HALO_FRAME_TIME=0.0166667 HALO_TEST_INPUT=bot:3 \
    HALO_SKIP_CINEMATICS=1 HALO_EXIT_AFTER=120 ./halo     # with init.txt: map_name levels\a10\a10
python tools/determinism_compare.py a/determinism.txt b/determinism.txt \
    --symbols build/linux_arm64/halo_guest.elf
```

Reads of what was never written are found the same way. Two runs with
`debug.fresh_memory_fill` (`zero` in one, `pattern` in the other) fill
what the allocators give out uncleared; the stack's are found with two
builds whose guests' locals start as zero and as a pattern (clang's
`-ftrivial-auto-var-init`). The logs part where the fill reached the game.
With the fill, a data array is hashed by its datums in use; what is left
apart is padding never written (`scenario globals`, `director scripting`,
`unit globals`, `lights globals`, `object globals`, `structure decals`,
`breakable surface globals`, `sound classes`) and `decal vertices`' part
not yet used, for `--ignore`.

`--simulation` compares only what the ticks do, for two runs at different
frame rates: not the frames, the takers between the ticks, nor the
allocations that the frames move (the particles, the decals and their
vertices, the lights, the fog and the sound environment, the motion sensor, the
first-person weapon posed at the camera, the input as the frames take
it). With `walk:<seed>`, a scripted player that
never turns (a turn is the stick's rate over each frame's time, so it is
the same each tick only at one frame rate), a10 at 60 and at 90 frames a
second is the same game. Left out of the hash, as they mean nothing
between their uses: the objects' magic numbers (the collision tests'
marks, which the frames' tests leave too), their cached render states'
indices (the renderer's), and the free space after the objects' last
block. Left out too: the indices of an object's attachments that are the
frames' datums (a light, a looping sound, a contrail, a particle system;
an effect's is compared). The tick makes them with the object, but in
slots that the frames free, so a projectile's tracer was contrail 0 in one
run and 1 in another after lobbies of different lengths. `--game` compares each log from its last game's start, where the
tick count began again at 1: a network test's game after its lobby (above).

### Simulation rate

`game.sim_rate` (`game/sim_rate.c`, `game/sim_rate.h`) gives the game two
clocks. The game's time stays at 30 ticks a second, and everything a tick
does runs once a tick, as before: the AI's decisions (`ai_update`), the
scripts, cinematics, animations, timers, the game engine, saved games and
the network. Inside each tick, after the objects' update (`game/game.c`,
`game_tick_substep`), a fast phase runs 1, 2 or 4 sub-steps (30, 60 or 120),
where the player's movement and aim, the vehicle a player drives,
projectiles, thrown items, and the VR mode's throws and grabs move in
smaller steps. The AI's bipeds (an actor's or a swarm's) move their tick's
sub-steps in their own update, toward what the AI chose for the tick
(`units/bipeds.c`), and the fast phase puts each where its sub-step left
it, so projectiles and players meet it there. Other vehicles (the AI's,
empty ones) move once a tick.

- The clock (`game/game_time.c`) runs a sub-step each time a sub-step's
  time (1/60 or 1/120 of a second) has passed, not a whole tick at once, so
  a tick's sub-steps are spread over the frames that pass meanwhile. The
  tick's own work runs with its first sub-step, and the work that follows
  the fast phase with its last, so a tick runs in the order it always had.
  At 120 on a display of 120 Hz that is one sub-step a frame, and each
  sub-step takes the input that its frame read (`game/player_control.c`). A
  frame slower than a sub-step runs the sub-steps that are due, in order.
  At 30 a sub-step is the whole tick, as before.
- Between two sub-steps of a tick, the tick is open. The work of a frame
  that changes the game as a whole (a checkpoint saved, a saved game
  loaded or reverted to, a map changed or reset, a structure switched)
  waits until the tick has ended (`main/main.c`). The clock begins no new
  tick until then. If the clock has stopped (paused, the console), the open
  tick is run to its end at once. A game is saved only between two ticks.
- A frame is drawn between the last two ticks, as far into the next as the
  clock has run, including the open tick's sub-steps that have run
  (`game_time_get_tick_fraction`). `sim_substep_blend` gives the sub-step
  that the frame is in.

- The rate is taken at the start of each tick. It is the setting (60 by
  default) in a game of this machine alone (`sim_rate_follows_setting`): a
  game of its own connection (the campaign) or a split screen game (and so
  the bots' games), a network game of one machine that takes no other
  (`network_game_is_splitscreen_local`), whose sub-steps take each frame's
  input as the campaign's do (`game/player_control.c`). In a
  network game with other machines, every machine must step alike, so the
  rate is the one the game agreed on (`sim_rate_network`): 30 in a Legacy
  game (OpenCE's netcode), and the host's `network.sim_rate` in an OpenH1
  game (OpenH1's own, `game/network_standard.c`; NETCODE.md, "OpenH1 and
  Legacy games"). It is 30 in the playback of a saved film. Meanwhile
  (`sim_rate_locked`) Video Setup > Graphics' TICK RATE row is locked at
  that rate, and its OK leaves the setting as it was
  (`game/menu_functions.c`, `sim_rate_row_show`).
- Velocities and timers in the game state stay per tick. A sub-step takes
  its share with `sim_per_substep` (linear), `sim_per_substep_squared`
  (accelerations), `sim_decay_per_substep` (a factor each tick) and
  `sim_chance_per_substep`. At 30 each returns its argument exactly. At 60 and
  120 the linear and quadratic ones scale by a power of two, which is exact.
- Nothing of a sub-step outlives its tick, other than what a tick at 30
  leaves in the game state. A saved game (taken at the end of a tick) is the
  same at every rate and carries no rate: it loads at the rate the next tick
  takes, the player's setting or a network game's 30. A counter of ticks in a byte or a short (`airborne_ticks`,
  `elevator_ticks`, a held button) counts on the last sub-step only
  (`sim_substep_is_last`), so it does not overflow at 120.
- What changes for a player at 60 and 120 is timing, not the rules. The aim
  is taken at each sub-step, a shot leaves at the sub-step its trigger was
  pulled in, and it meets targets where they are at that sub-step. A player
  tracking a moving target can hit it more often, and so clears a wave
  sooner. A hit's damage, and what the AI and the scripts do, stay the same.
  In 343 Guilty Spark's control room after x50 (#1199), door D's 64
  infection forms took a scripted aimer about the same time to fall below
  20 at every rate (245, 251 and 228 ticks at 30, 60 and 120, the mean of
  three runs each; 668 and 646 ticks at 30 and 120 with the aim fixed). A
  form fell to one bullet (100 damage) or one form's burst (650) at every
  rate.
- A subsystem registers its work for a slot (`sim_substep_register`). The
  slots run in a fixed order each sub-step. The frames between the ticks
  can draw a sub-stepped object between its sub-steps' poses
  (`sim_substep_blend`). At 30, that is the tick's own fraction.
- The frames draw the micro lane on its sub-steps' path
  (`game/render_interpolation.c`, the last slot). After each sub-step the
  place of each object of the micro lane is kept, for the tick that the
  frames draw and the next tick, whose sub-steps run meanwhile. A frame in
  sub-step j of the drawn tick draws the object between its places after
  sub-step j - 1 (or the end of the tick before) and sub-step j. The pose,
  its rotations and what the object carries mix between the ticks as
  before, moved with the object. The first-person view on foot, and the
  first-person weapon with it, move in the same way. The frames are still
  one tick after the calculation. The tables are the frames' only: the
  simulation never reads them. Projectiles are drawn between their two
  newest sub-steps instead, a sub-step behind the newest (but in
  cinematics): from the frame after the sub-step one is made in (or let
  go of: the VR mode's grenade, from the hand), from half a tick of its
  motion back (or the hand) to where its head start put it over the tick
  it holds, then on its sub-steps. One deleted in a sub-step (it struck)
  is drawn through the frames of that sub-step, from where the sub-step
  before left it to where it was deleted. At 30 nothing is kept.
- A vehicle that a player drives also turns in the sub-steps, so its frame
  (the place and rotation of its root node) is kept after each sub-step too.
  A frame draws it between two of them: the place is linear, the rotation
  a normalised lerp the short way. Its nodes, and those of what it carries
  (riders, the gunner, a turret, the player in the seat), mix between the
  ticks in the vehicle's frame and go where that frame is. The view from a
  seat (first person or following, flat or VR) hangs on the vehicle at the
  unit's camera position, kept in the vehicle's frame at each tick. The
  view's snapshot is moved back to where the tick left that point, and the
  frames move it with that point onto the vehicle's path.
- The profiling build times the fast phase as `game_tick.substeps`.
- The determinism check writes the rate (`rate 60`) before the first tick.
  `tools/determinism_compare.py` compares two logs of different rates
  only with `--across-rates`. Make a run to compare against a build
  before the setting, or against master as the scorecard's gate does, at
  30 (`HALO_SIM_RATE=30`): the default is 60.

### Game source changes

Five files of the game have changes for clang. These changes do not change
the MSVC objects: a comparison of all 612 C objects showed no difference in
code or data.

| File | Change |
| --- | --- |
| `cseries/cseries.c` | The naked function `stristr` uses `[ebp+8]` and `[ebp+12]` for its parameters. |
| `bitmaps/bitmap_drawing.c` | `*((word *)p)++` is now `*(*(word **)&p)++`. |
| `rasterizer/xbox/rasterizer_xbox_hardware_bitmaps.c` | `&(T *)x` is now `(T **)&x`. |
| `hs/hs.c` | Local prototypes that did not agree with `ai_script.h` are removed. |
| `units/vehicles.c` | The local prototype of `unit_update_animation` uses the type of `units.h`. |

`math/real_math.h` had a copy of `plane2d_from_points` that did not agree
with the function in `effects/decals.c`. clang used the copy, and parts of
levels were not visible. The copy now agrees with the function.

Other changes:

| File | Change |
| --- | --- |
| `scenario/scenario.c` | The BSP connection tables have names, not MSVC offsets. |
| `rasterizer/xbox/rasterizer_xbox_environment_fog.c` | A local pointer gets its value from the file-scope array with the same name. |
| `game/player_control.c` | The mouse aims the player on controller 1 directly, its zoomed turn as `input.zoom_sensitivity` chooses (`view_fov.c`). The touch controls' swipe and gyroscope come since the frame's input are read again for the drawn view, as the input would turn the player by them (`player_control_touch_look_late`, `display.direct_camera`). |
| `sound/game_sound.c` | The game calculates the obstruction of each sound one time for each tick, not for each frame. In the VR mode, from the head the first player hears from, unless the line from the game's eye to it is blocked. |
| `sound/sound_manager.c` | A track of a looping sound that is gone stops, even in the millisecond it started (`refresh_sound`). The Xbox never drew three frames in one millisecond; the port can (the null renderer, no frame limit), and then read the deleted looping sound and crashed. |
| `cseries/cseries.c` | A release build carries on past a failed assertion and notes it in `debug.txt` (a place's 1st, 10th, 100th failure ...); each, in either build, is counted (`port/linux/game/assert_report.c`), and with `debug.fatal_asserts` a failed one ends the run. |
| `cseries/errors.c` | `debug.txt` stays open between lines. A line, or a run of up to four lines, that comes twice in a row is counted, not written again, until another line comes or the game ends (`last line repeated N times`, `last 2 lines repeated N times`). At 64 MB, `debug.txt` becomes `debug.old.txt` and a new `debug.txt` starts. |
| `networking/`, `game/`, `interface/`, `bungie_net/network/` and the pools of objects, effects and sounds | The system link limits and the memory for them. |
| `game/`, `objects/`, `units/`, `networking/` | The distributed netcode. Refer to `NETCODE.md`. |
| `units/units.c`, `objects/damage.c`, `game/game.c`, `game/game_time.c`, `saved games/game_state.c`, `render/render_objects.c`, `hs/hs.c` | The ragdolls' hooks (`display.ragdolls`, `game/ragdolls.c`, behind `HALO_PORT_RAGDOLLS`): a death and the blow before it noted, the ragdolls a tick on after each game tick, let go with a new map or a game state loaded, found in the clusters they lie in to be drawn, and the `ragdolls` console command. None changes the game's state. |
| `cache/cache_files.c` | When a map's tags load and unload, the port finds the bitmaps that the high-res HUD replaces (`game/hud_hires_tags.c`), adds the tags of the menus to the menus' map (`game/menu_tags.c`), and plays the mods' tags (`game/mods.c`). |
| `cache/cache_files_windows.c` | The cache of decompressed maps has up to 32 slots (`HALO_PORT_CACHED_MAP_FILES`; the Xbox's six of fixed sizes and kinds), any map in any slot, each the size of its map, within a budget of the disk (`game.map_cache_megabytes`, `src/map_cache.c`): a map is given up for room the least useful first (`cached_map_files_least_useful`), never the open map or the slot a copy is going to, and a slot is a map only once its copy is complete (its header is written last). A copy's decompression buffers are its own, not the texture cache's. The maps likely to be played next are copied ahead, in the background, when the game is not loading (`game/map_cache_prefill.c`). Each cache slot (`z:\cacheNNN.map`) remembers the size and modification time of the map file it was copied from, and when its map was last played, in `z:\cacheNNN.source` (`src/xbox_files.c`). A slot whose map file has been replaced since, by a modded map that keeps the header's checksum, another region's or a corrected one, is copied again, at the start or the next time the map is loaded. The Xbox's disc never changed, so the name and checksum in the header were enough. |
| `main/main.c`, `game/game.c`, `cache/cache_files_windows.c`, `networking/network_game_manager.c` | A map that cannot be loaded (a name typed wrong at the console or in `init.txt`, a map file missing, cut short or with damaged tags, a network game's map this computer cannot read) is refused once: the reason in `debug.txt`, a line of the console and, at the main menu, an error dialog; the game stays as it was (a map whose tags fail goes to the main menu, a network game is left). The Xbox took a missing map for a damaged disc and stopped for good (`display_error_damaged_media`, `main_loop_of_death`). `map_name` copies its map into the cache before it disposes of the game, as the main menu's map always was (`game_precache_new_map_refusable`); `tools/test_map_name.py`. |
| `cache/xbox_sound_cache.c`, `cache/xbox_texture_cache.c` | The samples of a mod's sound are copied from memory, and the pixels of a mod's bitmap read from its file and laid out for the hardware, at once (`game/mod_sounds.c`, `game/mod_bitmaps.c`); a mod's linear bitmap need not have rows of whole steps of the pitch. |
| `hs/hs.c` | The console's `mods_reload`, `mods_enable` and `mods_list`, which a client may run too. |
| `interface/ui_widget.c`, `interface/ui_widget_event_handler_functions.c`, `interface/ui_widget_game_data_input_functions.c` | The main menu is the PC version's from `port/assets/menus` (`display.menus`); the menus' widgets can call the port's functions (`game/menu_functions.c`) and send the PC version's custom activation event; the widgets' memory is 256 KB, not 16 KB; a spinner of the port's menus with more than two values stops at its ends instead of going round (`ui_widget_port_spinner_stops`: a count's most never steps on to none); the main menu and Multiplayer clear co-op's controllers, so that a gamepad going back to controller 1 is not a controller unplugged; the lobby's split screen players leave alone, and one who quits in game is not joined to the next game (`interface/player_ui.c`).; Create Game's OFFLINE hosts a game that takes no other machine, as the Xbox's split screen does (`ui_widget_port_host_local`); in split screen each player's screen is scaled to fit that player's view, centred in it, its dim across the whole view (`game/menu_view.c`); the port's own screens are laid out for the view's width up to 16:9 (their widgets' `wide`: `game/menu_tags.c`'s `ui_widget_port_wide_layout`), a picture widened by stretching its middle (`draw_bitmap_widened_in_rect`); after a game of this machine alone the host's map select and the lobby open in place of the Xbox's split screen Select Map and Select Teams (`game/menu_tags.c`'s `pc_menus_screen`). |
| `interface/player_ui.c` | Fast setup opens the pregame screen through the port's menus (the lobby), as `interface/ui_widget.c` does. Player 1's last used profile (`lastprof.txt`) is looked for once, not each time the menus and the party ask (each frame), which logged its absence again each time. |
| `game/game_engine.c`, `game/game_engine.h`, `game/game_engine_slayer.c`, `game/game.c`, `game/aim_assist.c`, `game/players.c`, `objects/damage.c`, `objects/objects.c`, `units/units.c`, `items/weapons.c`, `saved games/playlist_profile.c`, `saved games/saved_game_files.c` | OpenCE's gametypes (`game/game_modes.c`, "OpenCE gametypes"): the gametype's PC options carry a mode and Hardcore with their options; the built-in ones are written after the Xbox's default gametypes; Infection's and Gun Game's game engines are Slayer's with their rules; SWAT's headshots, Hardcore's motion sensor, aim assist and restore of the killer; Infection's zombies' skulls, grenades, powerups, seats and melee. |
| `game/game.c`, `game/game_engine.c`, `interface/hud.c`, `main/main.c`, `networking/network_server_manager.c` | The VR Tutorial (`game/basic_training.c`): its steps checked each tick after the game engine's, its parked bots kept from spawning and its player put at the chapter's place as they spawn, its spots among the nav points, its words on the HUD, its game started from the menus, and its bots' teams (`game/bots.c`'s `bots_team`). |
| `game/game.c` | Each tick takes its rate (`game.sim_rate`), and runs the fast phase's sub-steps after the objects' update (`game/sim_rate.c`; "Simulation rate"). |
| `game/game_time.c`, `main/main.c` | With `debug.fixed_step`, a game of one machine runs a step a frame (a tick, or a sub-step of `game.sim_rate`), each frame taking a step's time, so that it plays the same every time (`tools/stagekit`). |
| `game/game_time.c`, `items/projectiles.c`, `items/weapons.c`, `main/main.c` | `debug.trace` (`game/sim_trace.c`, `tools/scorecard`): a call after each simulation step, a call each where a projectile is made, strikes and detonates and a weapon fires, and one as each frame takes the first player's view, made only while the trace is on (`SIM_TRACE`). |
| `game/game_time.c`, `items/weapons.c`, `main/main.c`, `interface/ui_widget.c`, `game/player_rumble.c` | `debug.latency_log` (`game/latency_log.c`): a call around each simulation step, where a weapon fires, as each frame begins, is drawn and is handed on, where the menus take a press and where a rumble impulse is made, made only while the log is on (`LATENCY_LOG`); the controller's and the mouse's readings and the motors' writes call it from `src/xinput_sdl.c`. |
| `game/player_rumble.c`, `game/game.c`, `input/input_xbox.c` | The rumble is written at the end of each simulation step and when a vehicle's changes, on the game's thread, as the motors change and every 33 ms while they run, not 30 times a second by the vertical blank's thread a tick after the step; an impulse's time counts from the step that made it. With the profile's vibration off, the motors stop. |
| `interface/ui_widget.c` | A spinner's arrow is lit for 15 ticks of real time, not 15 frames. |
| `input/input_abstraction.c`, `game/player_control.c`, `game/players.c`, `game/player_queues_new.c`, `units/units.h` | The keyboard and mouse's actions (`src/xinput_sdl.c`, `include/halo_keyboard.h`) join controller 1's game controls; their reload key reloads on its own, and their action key only acts (a control flag of the port's, sent with the player's action, stops the reload the controller's X falls back to). |
| `saved games/player_profile.h`, `interface/player_ui.c` | A sixth button layout, the Master Chief Collection's Bumper Jumper (`profile.button_preset` 5), and a seventh, Fishsticks (6: zoom on the left trigger, melee on the right stick's button, grenade throw on the right bumper, crouch on B, grenade switch on the pad's left, which then does not move you), and an eighth, Recon (7: the standard buttons with action and reload on the right bumper, grenade switch on the left bumper, flashlight on X). A layout the build does not know (a later build's) gets the standard buttons, not none, which moved start and back and stopped the game. |
| `sound/sound_manager.c`, `interface/hud.c`, `game/game_engine.c` | The music's and the other sounds' volumes; the HUD's and the scoreboard's settings are read again when Settings changes them. |
| `rasterizer/xbox/rasterizer_xbox_shadows.c` | With larger shadow maps (`display.shadow_resolution`), the blur's taps stay half a texel apart, and more passes widen it to cover the same part of the map as on the Xbox. |
| `rasterizer/xbox/rasterizer_xbox_shadows.c`, `render/render_objects.c`, `rasterizer/rasterizer.h` | The shadow atlas: a frame's shadow casters (up to 9, with maps up to 512) are drawn into regions of an atlas first, the blur's passes run once over all of them (one quad a region, the guard bands between them black, as a map's border reads), the last into a map of each region's own, and then each object's receivers are drawn sampling its map. A frame's N shadows take 6 + N passes at 512 rather than 7N; they look the same. More casters, 1024 maps and the debugging options draw them one at a time as before. |
| `rasterizer/xbox/rasterizer_xbox_shadows.c` | Where a pass costs by the area it covers (a tile-based GPU: `HALO_VULKAN_CLEAR_ALONE`), each region's cell of the shadow atlas is emptied as its turn comes, and the rest of the atlas left as it was, which nothing samples. The pixels drawn are the same. |
| `rasterizer/xbox/rasterizer_xbox_shadows.c`, `structures/structure_render.c`, `render/render_objects.c` | Shadows of objects at rest are kept: a caster whose draws' every input (its projection, its nodes' matrices, each part's shader, map, triangles, vertices and texture transform) hashes the same as the frame before keeps its region of the atlas, not drawn nor blurred again, each region's cell emptied alone; each shadow's receivers (the level's surfaces in its volume) are found once for its place, and its draws after the first keep the state the first was prepared with. Nothing is kept from the map's preparation (whose draws never reach the atlas), a new map or an atlas made anew. The pictures are the same. `HALO_SHADOWS_REDRAWN=1` draws every shadow each frame as before, for comparisons; `debug.gpu_stats` logs the casters and receivers kept every 1200 frames. |
| `rasterizer/xbox/rasterizer_xbox_environment.c`, `rasterizer/xbox/rasterizer_xbox_shadows.c` | A dynamic light's and a shadow's draws over the level say what part of the view they can change (`port/linux/game/draw_bounds.c`: the light's radius, the shadow's volume, and how far past them the textures' borders are still sampled), and the front end scissors them to it where the pixels shaded are the cost (`HALO_VULKAN_DRAW_BOUNDS`). The same pixels are lit and shadowed. |
| `rasterizer/xbox/rasterizer_xbox_models.c`, `rasterizer/xbox/rasterizer_xbox_active_camouflage.c` | A model's bounding sphere is given to the front end while the model is drawn (`halo_model_bounds`): with the enhanced dynamic lights a model none of them reaches is given no point lights and drawn by the shader without the lights' loop, and with `HALO_VULKAN_CUTOUT_PREPASS=1` a large alpha-tested model's depth is drawn first (`HALO_VULKAN_DRAW_BOUNDS`). A camouflaged model has no sphere: its radius is 0, not what the stack held. |
| `rasterizer/rasterizer.c` | The 128 KB of vertices of the debug display of a model's vertices are static, not on the stack: the compiler inlines the function in `render_model`, and the Windows build probed the stack a page at a time for every model drawn. |
| `render/render.c` | The 3D view of each window is tone mapped (`display.hdr`) and antialiased (`display.anti_aliasing`) before the HUD is drawn. The projectiles' lights' glows are drawn after the transparent geometry (`display.dynamic_lights`). |
| `render/render.c` | `render_initialize` reads the structure culling tests from `display.structure_culling`. |
| `models/models.c` | A model's size, which chooses its level of detail and whether it is drawn, is scaled as `display.model_detail` says (`halo_model_detail_scale`, `src/d3d8_device.c`)., and each permutation draws the level `game/model_detail.c` chooses from the model's (stock: the model's). |
| `interface/hud.c` | In multiplayer, players' names are drawn above their heads (`display.player_names`, `display.player_name_scale`), and fade out while the scoreboard shows. |
| `game/game_engine.c` | A game that bots have left (`game/bots.c`: the host took them out, or asked for fewer) does not end when one team, or one player, is left alone, as the Xbox's did when the others quit: it goes on to its limits, for bots added back or players who join (`game_engine_should_end_game`). Nor does a Duel game while anyone is in it: the one left waits for the next opponent (`game/duel.c`). |
| `game/game_engine.c` | The carnage report and the full-screen scoreboard are laid out as Settings is: the report's one table of the players' statistics with the teams' totals, the result and the game's line; the scoreboard's rules, lit row and footer, and no ping column in a game of one computer. Both are as wide as the menus' wide layout: the report's panel and columns across the screen up to 16:9, the scoreboard's names wider. |
| `text/draw_string.c`, `interface/terminal.c`, `interface/virtual_keyboard.c` | Streamer mode's words are hidden in every string drawn or measured (`game/text_filter.c`), but in the console's line and the virtual keyboard's text being typed. |
| `rasterizer/rasterizer_text.c`, `text/draw_string.c` | Text is drawn from an atlas of the fonts' glyphs' distance fields, laid out at the resolution the game draws at (`src/text_hires.c`), each of a string's made before it is drawn. Text can be drawn scaled about a point (`rasterizer_text_set_scale`), as the players' names are. Each glyph's advance is centred on the font tag character's, so the layout is the same, and a glyph is cut at a text box only where the font tag's character visibly was. |
| `interface/first_person_weapons.c` | The first-person hands are drawn with the unit's shield modifier shader, as its body is (`display.viewmodel_shield`). |
| `interface/first_person_weapons.c` | The first-person weapon's and hands' node matrices are moved along the view's right, up and forward once they are posed and interpolated (`display.viewmodel_offset_x`, `_y`, `_z`; `game/view_fov.c`), but in the VR mode. |
| `main/main.c`, `interface/hud_draw.c`, `interface/first_person_weapons.c` | With `display.lowered_reticle`, the view is turned above the observer's aim as the window's camera is set, the weapon's reticle is drawn where the aim lands on the screen, and the first-person weapon is posed at the view turned back to the aim (`game/lowered_reticle.c`). |
| `interface/hud_weapon.c`, `interface/hud_draw.c`, `cache/cache_files.c` | With `display.headshot_indicator`, the stock pistol's and sniper rifle's reticle draws a dot when the shot would be a headshot, the sniper rifle's own dot left out of its picture; the map's weapons are fingerprinted as its tags load (`game/headshot_indicator.c`). |
| `interface/first_person_weapons.c` | With the player's own view drawn from the newest step (`display.direct_camera`), the gun's animations are sampled at the frame's time: the state and moving animations between their frame and the next, a state's blend in by its fraction, the sway's springs where their velocity has them (`game/render_interpolation.c`, `render_interpolation_first_person_phase`). |
| `render/render_objects.c`, `objects/objects.c` | In first person, your own body is drawn but its head and arms, and casts its shadow, with the poses `first_person_legs.c` makes (`display.first_person_legs`); the mesh `object_mesh.c` read is forgotten on a new map. |
| `objects/object_lights.c` | The local player's own flashlight in the first person on foot, where the first-person weapon does not carry it (none in hand, or zoomed), shines along the view drawn, from where the body has it (`game/render_interpolation.c`, `render_interpolation_view_flashlight`): on the head's marker it trailed the view drawn from the newest step and turned with the head's look, so its pool slid and jumped as the player turned. |
| `objects/object_lights.c` | Glows the port lights itself (`shield_glow.c`): dynamic lights attached to an object's node, colored and sized each frame by their maker, drawn with a light definition the map has. |
| `render/render_objects.c`, `interface/first_person_weapons.c`, `rasterizer/xbox/rasterizer_xbox_plasma_energy.c`, `items/projectiles.c` | An overshield as `overshield_effect.c` draws it (`display.overshield_effect`): in its own color, its intensity full, its energy slower, faded above the height it has risen to; a hit on it plays the projectile's effect for an Elite's energy shield in place of its own (only the effect: the projectile's response is its own). |
| `objects/object_lights.c`, `rasterizer/xbox/rasterizer_xbox_environment.c` | A light attached to an object is drawn where the object is drawn between ticks (its marker as drawn), not where the tick placed it: it no longer steps behind a bolt at 30 Hz (the light's own position, which the units' illumination reads, is kept). With `display.dynamic_lights = "enhanced"`, the frame's lights go to the renderer (`game/dynamic_lights.c`), a projectile's light that is only its lens flare's lights too, a muzzle flash's is moved to the first-person weapon, the structure's own pass for each light is left to the lightmap pass (but spotlights' and gelled lights'), which tells the renderer when it is drawn. |
| `render/render.h`, `objects/object_lights.c`, `render/render_objects.c`, `rasterizer/xbox/rasterizer_xbox.c` | An object's own lights that it is not lit by (its light tags' dont light own object) are kept in its lighting's pads (`RENDER_LIGHTING_OWN_LIGHT`), and with `display.dynamic_lights = "enhanced"` each model's draw hands them to the renderer (c[-57]), which leaves them out of the lights it lights the model with, as the game leaves them out of its two. |
| `render/render_objects.c`, `interface/first_person_weapons.c`, `rasterizer/xbox/rasterizer_xbox_plasma_energy.c` | A local player's shield plasma is drawn in the chosen armor color (`display.shield_color`, `shield_color.c`), on the body and on the first-person arms; in the VR build, the plasma over the weapon in its holster in its highlight's color, close to the weapon (`vr_holster.c`). |
| `objects/object_lights.c` | A light attached to an object is as bright, and of the colour, that the object's function and change colour are between ticks, and an effect's light (an explosion's, an impact's) fades at the frame's time, not a step a tick (`game/render_interpolation.c`); the light's own colour and radius, which the game reads, are the tick's. |
| `objects/object_lights.c` | An effect's light of no transition (the Scorpion's cannon's) is at its end as it is made, not faded by 0/0: its colour and reach were not a number, which the renderer's checks caught. |
| `rasterizer/rasterizer_lights.c` | A light whose place, direction, reach or colour is not a number (or infinite) is not drawn: it is refused, as a light past the window's room is, and said in the debug log. Each lens flare's visibility test is in a slot of its own, kept while the flare is tested, and its count is read only once it is of the flare's own test (the tests' numbers), divided by that test's pixels: the counts come back frames late, and the slot of the flare's index in the frame's list (the Xbox's, read the next frame) had another flare's count whenever the list changed, so flares went out and shone through walls. |
| `objects/objects.c`, `render/render_objects.c` | A projectile deleted in a tick is drawn through the frames after it (at 60 and 120, through the frames of the sub-step it was deleted in), on to where it was deleted (`game/render_interpolation.c`), with the lighting it was last drawn with. |
| `game/game_engine.c`, `game/game_engine_ctf.c`, `game/game_engine_oddball.c`, `game/game_engine_slayer.c` | A goal over an object (a flag, the ball, a carrier, a target) notes the object, and its marker is drawn over the object as drawn between ticks (`game_engine_get_goal_drawn_position`); the goal's own position is the tick's. |
| `interface/motion_sensor.c` | The motion sensor's newest blips are drawn from where their units and goals, and the player, are drawn between ticks (a copy of the drawing's own); the blips' history is the ticks'. |
| `render/render_sprite.c` | In the VR mode's eyes, sprites that face the viewer (smoke, explosions, sparks, glows) face the centre of the head and stay upright in the world, where they were parallel to the view's plane and rolled with the head (`vr_render_eye_pass`); near straight above or below the head, upright toward a fixed axis of the world. A build whose largest sprite is at least 2 degrees wide on the screen is marked to be drawn thick ("Effects with depth"). |
| `rasterizer/xbox/rasterizer_xbox_transparent_geometry.c` | In the VR mode's eyes, an effect shader's group is drawn soft against the scene's depth, and thick where its sprites are large (`halo_vr_effect_depth`), but the first-person weapon's and one drawn without depth. A z-sprite (a bullet impact's puff) is drawn soft, its fade measured from the puff's own depth, which is its depth test (`vulkan/README.md`, "The VR mode's effects"). |
| `rasterizer/xbox/rasterizer_xbox_text.c`, `rasterizer/rasterizer_text.c` | The characters of a string are one draw, not a draw each (and a second for the drop shadow). The batch is drawn early before a character is cached and before the high-res glyph atlas starts over (`src/text_hires.c`). |
| `rasterizer/xbox/rasterizer_xbox_decals.c` | Decals drawn one after another with the same blend function and bitmap are one draw, with each decal's color in its vertices, not a draw each: a long fight leaves hundreds in view. Within a run of decals whose blend functions commute (multiply, add, min, max, reverse subtract), they are drawn by bitmap, so more of them share a draw. |
| `rasterizer/xbox/rasterizer_xbox_widgets.c`, `objects/widgets/light_volumes.c` | A light volume's sprites (a plasma bolt's glow, a couple of hundred) are one draw. |
| `rasterizer/rasterizer.h` | A frame holds 2048 transparent geometry groups, not 384 (`include/halo_port_capacity.h`): a co-op game with many added enemies asked for more, and the Xbox's pool drew the frame without the rest. |
| `rasterizer/rasterizer_memory_pool.c`, `rasterizer/rasterizer_transparent_geometry.c`, `rasterizer/xbox/rasterizer_xbox_environment_fog.c`, `rasterizer/xbox/rasterizer_xbox_active_camouflage.c` | A map's first frame, which draws every model in one window (`game/render_enumerate.c`), releases the rasterizer's memory pool each time it draws and empties the transparent geometry's queue, and does so once half the pool is spent; the fog screen's node matrices, drawn at the window's end, are kept from the pool's other end. c10's characters, camouflaged, spent the pool, and a cloaked model whose animation it could not hold was drawn from a NULL one; it is now not drawn under its distortion, as one without node matrices is not. |
| `structures/structure_render.c` | The structure's visible surfaces are put in order by a radix sort, not `qsort_4byte`: the same order. |
| `cache/cache_files.c`, `networking/network_client_manager.c`, `networking/network_server_manager.c`, `networking/network_server_message_handler.c`, `main/main.c`, `interface/interface.c` | Map sharing (`game/map_share.c`): a client that does not have the game's Custom Edition map asks the host for it instead of leaving, is not given time to precache it until it has it, and adds its players to a game in progress only then; the host gives the game's map its own name and its version (its hash's start), takes the requests from any machine in the game, lobby too, and does not drop a machine that downloads; the transfers run each frame, and their progress is drawn over the screen. |
| `cutscene/cinematics.c` | A scenario's titles (some Custom Edition maps show their name for the whole game) are not drawn over a menu, as the letterbox is not: the screen's overlays are drawn after the players' menus. On a screen wider than the Xbox's 4:3, a title keeps its place against the letterbox's bars, which run across the whole width: the edge its text is justified to stays as far from the bars' end as on the Xbox (the chapter titles, right-justified, at the bottom bar's right end), a centred one in the middle; its size, as the bars', follows the 480 lines. |
| `tag_files/tag_groups.h` | `TAG_BLOCK_GET_ELEMENT` returns an element in the block without a call, and calls `tag_block_get_element_with_size` for anything else. |
| `game/players.c`, `game/player_queues_new.c`, `networking/network_server_manager.c` | Bots (`game/bots.c`, `bots.count`): the lobby of a game this machine hosts (any gametype but Race) takes the bot players, each the one player of a machine of its own that no real machine is (joining machines are numbered below them), and every tick their actions come from `game/bots.c` instead of their empty queues, into the update the host relays (`update_server_take_bot_action`). A network game's bots make room for the players who join (`bots.make_room`), told the other machines by the game's own messages; the advertisement and the listing count the players apart from them. |
| `input/input_xbox.c`, `physics/collision_usage.c` | The clock is read only for a button held, and for collision tests only when their times are shown (a read of the clock was slow in a browser, for the web port). |
| `math/random_math.c`, `game/game.c`, `game/game_time.c` | The local seed is set from the game's at a map's start, and is two: the ticks' and the frames' ("Determinism"). The seeds' takers and the game state's allocations go to the determinism check (`game/determinism_log.c`). |
| `cseries/debug_memory.c` | The debug allocator fills a new allocation from a seed of its own, not the game's local seed. |
| `networking/network_game_globals.c` | A new network game's seed takes the clock's too, as the local seed is the last map's; `debug.random_seed` sets it. |
| `render/render.c`, `rasterizer/xbox/rasterizer_xbox_decals.c` | The frames are counted from the map's start, as the game state's caches stamp them: the menus' and the loading's frames, as many as the loading took, made two runs of one game differ. |
| `scenario/scenario.c` | A location's last field is set, not left as the stack had it. The wind steps once a tick, at the tick's end, not by the frames' time. |
| `scenario/scenario.c`, `cache/cache_files.c` | A load zone shows no loading screen and does not hitch: as a scenario loads, every structure BSP of it is read and checked, and kept as read (`game/structure_bsp_cache.c`) with its culling's buckets (`game/structure_culling.c`); a switch to one copies it back instead of reading and checking it again. |
| `models/models.c`, `structures/structures.c`, `scenario/scenario.c` | Each marker name looked up in a model (`model_find_marker`) and the clusters each sphere reaches (`structure_clusters_in_sphere`) are kept with the game's own answer, out of the game state, so the objects' effects and moving lights neither search nor walk the portals again each tick; a map's load and unload, and a BSP's switch, forget them. |
| `memory/memory_pool.c`, `main/main.c` | A release build checks the memory pool's first and last blocks, and a block's neighbours, instead of walking every block at each allocation and lookup (the checked build still walks them); a load zone's switch tells the host its frame's extra time (`game/load_zone.c`). |
| `sound/sound_manager.c`, `sound/sound_definitions.c` | The sounds' random choices take a seed of their own. The speakers' mouths are not moved from the mixer's place in the sound. |
| `sound/game_sound.c`, `units/unit_dialogue.c` | The speakers' mouths move in the ticks, from the permutation the game picks at the speech's start and the ticks since. A unit does not keep the sound manager's index of its speech, and a scripted sound's time ends when it is stopped, whether or not the mixer played it. |
| `main/main.c` | Each frame can run a set time (`debug.frame_time`). |
| `effects/decals.c` | A decal is made whether or not the texture cache has its bitmap yet (the bitmap is asked for; drawing the decal loads it), and its randomness takes the frames' local seed, in a tick too ("Determinism"). |
| `interface/first_person_weapons.c` | The first-person weapon's sound's index is kept beside the game state; the weapon's state holds the sound's definition. |
| `cseries/cseries_windows.c` | The clock's readers in a tick go to the determinism check. |
| `main/main.c`, `interface/hud.c`, `interface/hud_unit.c`, `interface/hud_draw.c`, `game/game_engine.c` | The text chat of network games (`game/network_chat.c`): its keys are read each frame, and the debug keys are not while a line is typed; each view's HUD draws its lines, above the motion sensor, whose place the HUD notes (the left of the last picture drawn); the scoreboard's menu has Mute voice, chat and pings, and the host's Mute for everyone. |
| `networking/network_server_message_handler.c`, `game/game_engine.c` | A dedicated server's admins in the game (`game/network_admin.c`): the host takes their games' key proofs and requests over their streams in the lobby too; the scoreboard's menu offers an admin the server's Kick, Ban and Move to the other team. |

The x86 inline assembly of the game is replaced by C. Thus the compiler
can optimize that code for each processor:

| File | Assembly | Replacement |
| --- | --- | --- |
| `cseries/cseries.h` | x87 `fistp` (`fast_ftol`) | `__builtin_rint` |
| `bitmaps/bitmaps_inlines.h` | x87 conversions | C conversions |
| `math/matrix_math.c` | SSE `matrix4x3_multiply` | a C loop |
| `effects/decals.c` | an x87 conversion | a C conversion |
| `cseries/profile.c` | `rdtsc` | `QueryPerformanceCounter` |
| `cseries/cseries.c` | naked `stristr` | a C `stristr` |
| `cseries/stack_walk_windows.c` | a read of EBP | `__builtin_frame_address` |
| `interface/hud_draw.c` | a read of `[ebp+4]` | `__builtin_return_address(1)` |
| `bink/bink_playback.c` | `int 3` | `__builtin_trap` |

The x87 control and status words (`_control87`, `_statusfp`, `_clearfp` in
`src/msvc_crt.c`) use `fenv.h`. On AArch64 (Android, Linux arm64), they use
the FPCR and FPSR; on x86-64, MXCSR and the x87 control word.

Some of the game's declarations have their definitions' types, which the
web port's WebAssembly needed (it checks each call's type); they stay.
