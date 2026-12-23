#pragma once
#include <stdint.h>
#include "player.h"

#define UI_W 1280
#define UI_H 720

typedef struct {
    char path[256];  // WASI path, e.g. "/wiiu/apps/flashplayeremu/swf/game.swf"
    char title[64];  // shown name
    int version;     // SWF version, 0 if unknown
    uint32_t size;   // bytes
    uint8_t* thumb;  // UI_THUMB_W x UI_THUMB_H RGBA8 picture of the game, or NULL
    // A folder tile instead of a game: title is the folder's name, count its games, sub the pictures of
    // the first four (NULL where none).
    int folder;
    int count;
    const uint8_t* sub[4];
} UiGame;

// Game pictures are captured from the game itself (main_wiiu.c) at twice this size, then halved.
#define UI_THUMB_W 200
#define UI_THUMB_H 150

// Fills title/version/size from the file (sd path = "fs:/vol/external01" + path).
void ui_game_info(UiGame* g, const char* sd_root);

// Draws the game picker into an RGBA8 UI_W x UI_H canvas.
// t: seconds since the picker opened; level: music loudness 0..1;
// launch: 0, or 0..1 through the "starting a game" animation.
void ui_draw_picker(uint8_t* canvas, const UiGame* games, int n, int sel, float t, float level, float launch);

// "Taking game pictures" screen shown while main_wiiu.c captures them.
void ui_draw_progress(uint8_t* canvas, int done, int total, const char* name, float t);

// Shown while a game starts: big files take many seconds to unpack before anything can be drawn.
void ui_draw_loading(uint8_t* canvas, const char* name);

// Art around a game that doesn't fill the 16:9 screen; (sx, sy, sw, sh) is the game's stage rect.
void ui_draw_border(uint8_t* canvas, int sx, int sy, int sw, int sh);

// Settings panel drawn over the picker: n rows of label + value (value "" for actions), sel highlighted.
#define UI_SETTINGS_MAX 8
// How the menus look.
enum { UI_THEME_CLASSIC, UI_THEME_FLASH, UI_THEME_HALLOWEEN, UI_THEME_COUNT };
void ui_set_theme(int theme);
// The mouse arrow (RGBA8; its tip is the top left corner).
#define UI_CURSOR_W 24
#define UI_CURSOR_H 32
void ui_cursor_pixels(uint8_t* rgba);
// The on-screen keyboard in games, in the theme's colours: a tab on the far left opens it. Both are drawn into a
// UI_W x UI_H canvas (the keyboard at its top left, the tab at UI_OSK_TAB_CANVAS_Y) and shown as pictures over the game.
#define UI_OSK_W 768
#define UI_OSK_H 240
#define UI_OSK_X 256
#define UI_OSK_Y 472
#define UI_OSK_TAB_W 44
#define UI_OSK_TAB_H 52
#define UI_OSK_TAB_X 0
#define UI_OSK_TAB_Y 664
#define UI_OSK_TAB_CANVAS_Y 300
#define UI_OSK_KEYS 49
void ui_draw_osk(uint8_t* canvas, const uint8_t* held);
void ui_draw_osk_tab(uint8_t* canvas, int open);
int ui_osk_key_at(int x, int y);   // key under a screen position, or -1
uint32_t ui_osk_code(int key);     // what the key sends; 0: closes the keyboard
void ui_draw_settings(uint8_t* canvas, const char* const* labels, const char* const* values, int n, int sel, float t);
// Settings row under a touch, or -1.
int ui_settings_row_at(int n, int x, int y);
// Credits page drawn over the picker.
void ui_draw_credits(uint8_t* canvas, float t);
// The SETTINGS button on the picker's tab row was touched.
int ui_settings_button_at(int x, int y);

// The canvas areas changed by the last ui_draw_* call, as x, y, w, h (one full-screen rect when
// everything changed); returns how many. Only those need uploading.
int ui_take_dirty(int (*rects)[4], int max);
// The screen texture was drawn over by something else (a game): the next frame uploads everything.
void ui_forget_screen(void);

// Games are tiles in a grid UI_COLS wide (left/right move by 1, up/down by UI_COLS), UI_ROWS on screen.
#define UI_COLS 4
#define UI_ROWS 2

// Tile under a GamePad touch (1280x720 coordinates), or -1.
int ui_tile_at(int n, int x, int y);
// The tile whose picture's middle is under (x, y) (dropping a game there makes a folder), or -1.
int ui_tile_middle_at(int n, int x, int y);
// Where a game dropped at (x, y) goes in the list of n (0..n; before the tile under it, or after it when
// on its right half), or -1 off the grid.
int ui_insert_at(int n, int x, int y);

// Inside a folder: its name heads the page, with "back" and "rename" buttons (NULL: the main list).
void ui_set_folder(const char* name);
int ui_back_button_at(int x, int y);   // (the rename button is where the settings one is)
// Dragging a tile: `index` is the dragged tile (drawn under the finger at x, y, its place left empty),
// `target` a tile highlighted as a folder drop (or -1), `insert` where it would go (or -1),
// `on_back` the back button highlighted. index -1: not dragging.
void ui_set_drag(int index, int x, int y, int target, int insert, int on_back);
// The first row of tiles on screen; scrolls the grid of n tiles (dragging near its top / bottom).
int ui_top_row(void);
void ui_set_top_row(int row, int n);
// Row of games to scroll to for a touch on the scroll bar (shown when the games don't fit), or -1.
// first: the touch just started (a drag that began on the bar keeps scrolling while held).
int ui_scroll_at(int n, int x, int y, int first);

// The GamePad's own screen in Jackbox games (gamepad.c): drawn into a transparent w x h canvas (straight alpha) that
// goes over a background video. Missing settings (value -1) aren't shown.
#define UI_PAD_VOLS 4
#define UI_PAD_SWITCHES 5
typedef struct {
    int mirror;                 // the GamePad shows the game: only the small button that brings this screen back
    int settings;               // the settings page is open (else the main page: the room, Settings, controller)
    const uint8_t* logo;        // RGBA8 (straight alpha), or NULL: the title in letters
    int logo_w, logo_h;
    const char* title;
    const char* vol_label[UI_PAD_VOLS];
    int vol[UI_PAD_VOLS];       // 0..10, or -1
    const char* sw_label[UI_PAD_SWITCHES];
    int sw[UI_PAD_SWITCHES];    // 0 / 1, or -1
    int pressed;                // the control under the finger (UI_PAD_*), or -1
    const char* toast;          // a message box over the rest, or NULL
    // Once the game has made its room (on the main page): its code, hidden behind a tap while the game's own
    // "Hide room code" is on, and a QR code (size x size, 1 = dark).
    const char* room;
    int room_hidden;
    int room_revealed;          // the hidden code is shown for a while (a tap): with a "Don't auto hide" box
    int room_keep;              // that box is ticked
    int can_start;              // "Start Game with Controller" is on, in the lobby: a Start button (A)
    const char* controller;     // the label of the button that makes the GamePad a player
    int tv_settings;            // the game is in its lobby: "Show settings on TV instead" works (Tab)
    const uint8_t* qr;
    int qr_size;
} UiPad;
// The GamePad screen's lettering: a TrueType / OpenType font file's bytes (kept by the caller), or NULL for the
// menu's own.
void ui_set_pad_font(const unsigned char* ttf);
// The game's fonts by kind (the TTF/OTF data must stay valid while set; NULL = none): the main text, the big text
// (the title and the room code) and the buttons' labels. A kind without its own font uses the main text's.
enum { UI_PAD_FONT_TEXT, UI_PAD_FONT_BIG, UI_PAD_FONT_BUTTON, UI_PAD_FONTS };
void ui_set_pad_font_kind(int kind, const unsigned char* ttf);
// Controls: volume k's minus is UI_PAD_VOL + 2k, its plus UI_PAD_VOL + 2k + 1; switch k is UI_PAD_SW + k.
#define UI_PAD_VOL 100
#define UI_PAD_SW 200
#define UI_PAD_CONTROLLER 300
#define UI_PAD_SHOW_GAME 301
#define UI_PAD_MENU 302
#define UI_PAD_ROOM 303 // (the hidden room code: tap to show it)
#define UI_PAD_SETTINGS 304
#define UI_PAD_TV_SETTINGS 305
#define UI_PAD_BACK 306
#define UI_PAD_START 308
#define UI_PAD_KEEP 307 // ("Don't auto hide" under a shown room code)
void ui_draw_gamepad(uint8_t* canvas, int w, int h, const UiPad* p);
int ui_gamepad_hit(const UiPad* p, int w, int h, int x, int y); // the control at (x, y), or -1

// The GamePad as a player (player.h): its pages, on the same kind of canvas. Typing only draws the keys and the line
// that changed, drawing what the pen added, a press what's pressed. Returns -1 if everything was drawn anew, else how
// many places changed (into `changed`, at most UI_CHANGED; what's see-through in them is premultiplied already). fresh:
// the canvas held something else.
#define UI_CHANGED 8
typedef struct { int x, y, w, h; } UiRect;
int ui_draw_player(uint8_t* canvas, int w, int h, const PlayerView* v, int pressed, int fresh, UiRect* changed);
int ui_player_hit(const PlayerView* v, int w, int h, int x, int y); // the control at (x, y) (PLAYER_*), or -1
// Where a point of the screen is on the page's drawing, in its units (also beside it). 0: there's none.
int ui_player_pen(const PlayerView* v, int w, int h, float x, float y, float* ux, float* uy);
