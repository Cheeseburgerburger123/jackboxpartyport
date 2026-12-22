#pragma once
#include <stdint.h>
#include <vpad/input.h>

// The GamePad's own screen while a Jackbox game runs: the game's art (a background video and a logo) under
// buttons for the game's own settings. Other games (no Jackbox settings) keep showing the game on the GamePad.
// What it shows for each game: see gamepad.c.

// After the game has started (swf_path: its WASI path; title: its name).
void gamepad_start(const char* swf_path, const char* title);
// Each frame, before the game is given the touch. vs: the GamePad's n readings since the last frame, newest first
// (NULL: none, or the system keyboard has them); logic_ms: the game's recent logic time per frame. Returns 1 when the
// touch is the GamePad screen's (the game mustn't get it).
int gamepad_frame(const VPADStatus* vs, int n, float logic_ms);
// 1 while the GamePad is a player (player.h) with its page showing: every reading counts, as a quick tap on its
// keyboard can begin and end between two frames. Else one a frame will do.
int gamepad_every_touch(void);
// 1 once the game turned out to be a Jackbox one (its controls: A Enter, B Escape, the left stick as the d-pad).
int gamepad_jackbox(void);
// 1 while the GamePad shows the game itself (its touches go to the game).
int gamepad_mirror(void);
// Before the game is stopped: frees the screen's pictures and its video.
void gamepad_stop(void);

// From video_h264.c.
int gfx_h264_decode_ex(uint32_t id, uint32_t tex, const uint8_t* data, uint32_t len, int half);
uint32_t gfx_h264_game_tex(uint32_t max_ms, uint32_t* serial);
