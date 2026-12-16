/*
LOADING_SCREEN.H

The loading screen (the Xbox's: a light sweeping over the main menu's ring,
or the bundled picture, its trail glowing, the monks' chant under it) for a
wait of the port's own, such as the menus' pictures being prepared
(port/linux/src/sdl_platform.c). The presenter draws it on its own clock
while the game's thread works, as it does while a map loads.

	halo_loading_screen_begin(TRUE);
	for (each step of the work)
		halo_loading_screen_progress(done / total, "Preparing menu pictures");
	halo_loading_screen_progress(1.0f, NULL);   (it fades out over half a second)
	halo_loading_screen_end();

Nothing is drawn without a window, or while a map load has the screen.
*/

#ifndef LOADING_SCREEN_H
#define LOADING_SCREEN_H

/* Shows the loading screen. follow_progress: the sweep crosses once as the
progress goes from 0 to 1, as the Xbox's did (its position the progress
smoothed, with its slow wobble, its trail fading over the last tenth), and
the chant swells with it; else the sweep loops every four seconds, as a map
load's does. The main menu's ring is drawn if the main menu is up, else
the bundled picture. */
void halo_loading_screen_begin(int follow_progress);

/* The wait's progress, 0 to 1 (the screen fades out once it reaches 1),
and a line under the words (NULL or "": none; it stays until changed). */
void halo_loading_screen_progress(float progress, char const *caption);

/* Advances a map load's progress bar (0 to 1, monotonic; ignored outside an
active map load) and flushes the progress update to the presenter so the blue
ring sweep tracks real loading stages rather than looping continuously. */
void halo_loading_map_progress(float progress);

/* Gives the screen back: the next picture the game draws is shown. */
void halo_loading_screen_end(void);
/* the pieces of the line the host shows while a map's preparation compiles
shaders ("PREPARING SHADERS n OF m"), lettered and sent to it as the map's
preparation begins (d3d8_device.c) */
void halo_loading_glyphs_send(void);

/* Pumps OS/compositor events (SDL_PumpEvents) at most every 50 ms on the
window's UI thread during long CPU-side loading/preparation loops so Wayland,
X11, Windows, and macOS never pop up an "unresponsive application" dialog. */
void halo_loading_pump_events(void);

#endif
