// The GamePad as a player: it joins the game's own room on Jackbox's server as a phone on jackbox.tv does, and what the
// game shows that phone becomes pages for the GamePad's screen (drawn by ui.c, run by gamepad.c).
//
// Quiplash 3 so far, the Party Starter's and Party Pack 7's (the two talk to phones in different ways).
//
// Nothing in player.c is Wii U code (it talks through plat_sock_*, rw_core.h), so a PC can run it against a stand-in
// server.
#pragma once
#include <stdint.h>

#define PLAYER_NAME_LEN 12  // letters (jackbox.tv's limit)
#define PLAYER_FIELDS 3     // answer lines (the final round's prompts want three)
#define PLAYER_TEXT 256     // bytes of one line (UTF-8), its 0 included
#define PLAYER_CHOICES 8
#define PLAYER_AVATARS 24

typedef enum {
    PLAYER_OFF,
    PLAYER_NAME,  // typing the name to join with
    PLAYER_BUSY,  // joining: message says so
    PLAYER_LOBBY, // picking a character; the first player starts the game
    PLAYER_WRITE, // a prompt to answer
    PLAYER_VOTE,  // answers to choose from
    PLAYER_WAIT,  // nothing to do but read message
    PLAYER_END,   // the game is over: play again?
    PLAYER_GONE   // not in the room (any more): message says why
} PlayerPage;

// The controls of its pages, as player_press takes them.
enum {
    PLAYER_KEY = 400,    // + the key (player_key)
    PLAYER_FIELD = 450,  // + the answer line to type in
    PLAYER_QUIP = 460,   // hands in an answer of the game's own
    PLAYER_PICK = 470,   // + the character
    PLAYER_CHOICE = 500, // + the answer to vote for
    PLAYER_BUTTON = 510, // + the page's button
    PLAYER_MENU = 520,   // the GamePad's other pages (gamepad.c's)
    PLAYER_IDS = 521
};

// What a line of message is, as its first letter.
#define PLAYER_LINE '\1'
#define PLAYER_HEADER '\2'
#define PLAYER_ANSWER '\3'

typedef struct {
    PlayerPage page;
    char name[40];    // the player's
    char avatar[24];  // the player's character, or ""
    char message[1500];
    char note[160];   // small print: who is being waited for, or what went wrong
    int bad;          // it's the latter
    int offline;      // the connection was lost and is being made again
    // Writing (and the name).
    char heading[64]; // "Prompt 1 of 2"
    char prompt[700];
    int fields, field, max_len;
    char text[PLAYER_FIELDS][PLAYER_TEXT];
    int sent;         // handed in, or voted: the game's next word is awaited
    int quip;         // the game has an answer to spare
    int shift, symbols;
    // Voting (its prompt is prompt).
    int choices, chosen; // (chosen: -1 before the vote)
    char choice[PLAYER_CHOICES][400];
    // The lobby.
    int avatars;
    char avatar_name[PLAYER_AVATARS][24];
    uint8_t avatar_free[PLAYER_AVATARS];
    // The buttons below (the lobby, the end, not in a room).
    int buttons;
    char button[3][40];
} PlayerView;

// 1 if the GamePad can play this game (its folder's name in lower case, e.g. "quiplash3").
int player_plays(const char* game);
// Asks for a name (this one to start with) to join the room with.
void player_open(const char* room, const char* name);
// The game's room now ("": none), for joining again.
void player_room(const char* room);
// Every frame: the connection, and what came over it.
void player_frame(void);
// A control was pressed (PLAYER_*, all but PLAYER_MENU).
void player_press(int id);
// Leaves the room and takes the pages away.
void player_stop(void);
const PlayerView* player_view(void);
// Counts up whenever the game wants something new from the player.
uint32_t player_turn(void);
// The name joined with, "" before that.
const char* player_joined_as(void);

// The on-screen keyboard: PLAYER_KEYS keys in 4 rows of 20 half keys.
#define PLAYER_KEYS 36
typedef struct {
    uint8_t row, x, w; // (x and w in half keys)
    uint8_t c;         // what it types now, or PLAYER_K_*; 0: nothing
} PlayerKey;
enum { PLAYER_K_SHIFT = 1, PLAYER_K_BACK, PLAYER_K_SYMBOLS, PLAYER_K_OK };
PlayerKey player_key(const PlayerView* v, int i);
// What pressing OK does now ("Join", "Next", "Submit").
const char* player_ok_label(const PlayerView* v);
