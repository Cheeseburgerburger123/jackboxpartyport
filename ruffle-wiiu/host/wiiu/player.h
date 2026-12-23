// The GamePad as a player: it joins the game's own room on Jackbox's server as a phone on jackbox.tv does, and what the
// game shows that phone becomes pages for the GamePad's screen (drawn by ui.c, run by gamepad.c).
//
// Quiplash 3 so far, the Party Starter's and Party Pack 7's (the two talk to phones in different ways), and the Party
// Starter's Tee K.O.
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
#define PLAYER_PENS 9    // colours to draw in
#define PLAYER_WIDTHS 3  // widths to draw with
#define PLAYER_PAPERS 8  // colours to draw on

typedef enum {
    PLAYER_OFF,
    PLAYER_NAME,  // typing the name to join with
    PLAYER_BUSY,  // joining: message says so
    PLAYER_LOBBY, // picking a character; the first player starts the game
    PLAYER_WRITE, // a prompt to answer
    PLAYER_VOTE,  // answers to choose from
    PLAYER_WAIT,  // nothing to do but read message
    PLAYER_END,   // the game is over: play again?
    PLAYER_GONE,  // not in the room (any more): message says why
    PLAYER_DRAW,  // something to draw
    PLAYER_SHIRT  // a drawing and a slogan to put together on a T-shirt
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
    PLAYER_IDEA = 521,   // asks the game for an idea
    PLAYER_QUOTE = 522,  // the lobby's: what to say after winning (and back from there)
    PLAYER_PEN = 530,    // + the colour to draw in
    PLAYER_WIDTH = 540,  // + how wide
    PLAYER_PAPER = 545,  // + the colour to draw on
    PLAYER_UNDO = 555,   // takes the last line away
    PLAYER_SUBMIT = 556, // hands in the drawing, or the T-shirt
    PLAYER_TURN = 560,   // + 0, 1: the drawing before this one, the next; + 2, 3: the slogan
    PLAYER_CANVAS = 565, // where the drawing goes (player_pen)
    PLAYER_IDS = 566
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
    char hint[32];    // what an empty line says
    int fields, field, max_len;
    char text[PLAYER_FIELDS][PLAYER_TEXT];
    int sent;         // handed in, or voted: the game's next word is awaited
    int quip;         // the game has an answer to spare
    int idea;         // the game has ideas to give (for drawings too)
    int quoting;      // it's the victory quote that's being typed
    int shift, symbols;
    // Voting (its prompt is prompt).
    int choices, chosen; // (chosen: -1 before the vote)
    char choice[PLAYER_CHOICES][400];
    // T-shirts: the ones to vote for, or (PLAYER_SHIRT) the one being put together: shirt[0], choice[0] being its slogan.
    int shirts;
    struct {
        int drawing;  // (doodle.h; -1: not here yet)
        uint32_t rgb;
    } shirt[PLAYER_CHOICES];
    int drawings, drawing_at, slogans, slogan_at; // which of how many
    // Drawing (an idea for it is prompt).
    int canvas;       // the drawing (doodle.h)
    int pen, width, paper; // the ones chosen of player_pens, player_widths, player_papers
    const uint32_t* line;  // the line being drawn: its points as the drawing keeps them, how many, and which line it is
    int line_n;
    uint32_t line_id;
    // The lobby.
    int avatars;
    char avatar_name[PLAYER_AVATARS][24];
    uint8_t avatar_free[PLAYER_AVATARS];
    int quote;        // a victory quote can be given (2: it was)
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
// The pen is on the canvas at (x, y), in the drawing's units, or (not down) it was lifted.
void player_pen(int down, float x, float y);
extern const uint32_t player_pens[PLAYER_PENS], player_papers[PLAYER_PAPERS];
extern const float player_widths[PLAYER_WIDTHS]; // (in the drawing's units)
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
