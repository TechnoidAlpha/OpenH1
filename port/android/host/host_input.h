/*
HOST_INPUT.H

The keys and mouse buttons held, as each layer says (host_sdl_input_state,
host_sdl.c; the guest's sdl_platform.c: input_held_take, whose
INPUT_SOURCE_* these are): a bit each.
*/

#ifndef HALO_HOST_INPUT_H
#define HALO_HOST_INPUT_H

#include <stdint.h>

/* SDL's own state (SDL_GetKeyboardState, SDL_GetMouseState), made from its
events */
#define HOST_INPUT_SDL 1
/* macOS: the HID system's (CGEventSourceKeyState,
kCGEventSourceStateHIDSystemState): host_keys.c */
#define HOST_INPUT_HID 2
/* macOS: the session's, with the events programs post
(kCGEventSourceStateCombinedSessionState): host_keys.c */
#define HOST_INPUT_SESSION 4
/* the X server's (XQueryKeymap, XQueryPointer): host_keys.c */
#define HOST_INPUT_X11 8
/* Windows's (GetAsyncKeyState): port/windows/host/host_keys_win.c */
#define HOST_INPUT_WINDOWS 16

/* the system's state of the keys and mouse buttons (host_keys.c,
host_keys_win.c): keys[scancode] (for count scancodes) and
buttons[button] (SDL's numbers, for button_count) get the bit of each
system's layer that holds them; returns the layers read for the keys (bits
0-7) and for the buttons (8-15), and the buttons they can say anything of
(16-23: bit 0 the left, SDL_BUTTON_MASK's) */
unsigned int host_keys_read(uint8_t *keys, int count, uint8_t *buttons, int button_count);

#endif
