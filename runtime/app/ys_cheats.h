/*
 * Cheats of the options menu (Cheats page): infinite health, infinite gold and the gold/EXP values, written into
 * the game's RAM. Off by default (the recorded sessions and their image tests are the console's, not ours).
 *
 * Addresses (docs/ys_notes.md, "Player numbers" and "Enemies: HP, EXP and GOLD"; the same in Ys I and Ys II):
 *   $2C43 H.P (8 bits; the panel's H.P and the bar)   $2C48 max H.P (8 bits)
 *   $2C44 M.P (8 bits, Ys II)                         $2C49 max M.P (8 bits, Ys II)
 *   $2C41 GOLD (16 bits)                             $2ABB-$2ABD EXP (24 bits, $2ABD the high byte)
 * The game keeps the panel (text and bars) as it drew it and only redraws it when it changes something itself
 * (a hit, a gain, a purchase, the game's own windows): a value written here shows up on the panel on the next
 * redraw, as with any other RAM edit.
 *
 * Infinite health writes max H.P over H.P as soon as the game lowers it, not once per frame: the hit routine
 * ($82:706F in Ys I, $82:702C in Ys II) stores the wounded H.P and the panel bar is redrawn right after from
 * what it stored, so a per-frame write would leave the bar short until the next hit. Writing max H.P (and not
 * 65535) keeps the bar exactly full and follows the level-ups; H.P 0 (a death) is left alone, so the game's
 * own death still happens. On the save screen, which passes each save's H.P through $2C43 for a few frames,
 * the digits then show max H.P (cosmetic, only with the cheat on).
 *
 * The gold and EXP values edited on the page are absolute, not a step: the editor (app/menu.c) writes them
 * here when they change. While infinite gold is on, GOLD is forced to 65535 on every instruction (same reason
 * as H.P: the panel reads it right after a purchase).
 *
 * Ram writes go through pce_bus_write, which also changes the run counter of the RAM page (pce.h, ram_gen):
 * the recompiled code checks the bytes of the RAM programs it runs against the ones it was compiled from
 * (recomp_sig.h) and would otherwise keep a signature that no longer matches.
 */
#ifndef PCE_APP_YS_CHEATS_H
#define PCE_APP_YS_CHEATS_H
#include <stdint.h>

struct Pce;
struct YsList;

/* Gold, 16 bits ($2C41-$2C42): the game itself clamps every gain to it ($82:7097 in Ys I, $82:7160 in Ys II) */
#define YS_CHEAT_GOLD_MAX 65535
#define YS_CHEAT_GOLD_DIGITS 5
/* EXP: the game's own ceiling is $01869F (99999), the clamp of its gain routine ($82:7055 in Ys II, the same
 * code in Ys I; docs/ys_notes.md: "24-bit EXP up to 99999"), not the 24 bits of the field. */
#define YS_CHEAT_EXP_MAX 99999
#define YS_CHEAT_EXP_DIGITS 5

/* What the Cheats page shows: the game's values, read once per published frame (main.c, under frame_lock) */
typedef struct YsCheatValues {
    int valid; /* the game is running (there is something to edit) */
    int gold;  /* $2C41: 0-65535 */
    int exp;   /* $2ABB: 0-99999 */
} YsCheatValues;

/* The options in effect on the console (main.c keeps them in an SDL_AtomicInt) */
#define YS_CHEAT_HEALTH 1
#define YS_CHEAT_GOLD 2
#define YS_CHEAT_MINES 4
#define YS_CHEAT_MAGIC 8

/* The current gold and EXP; game_running = 0 outside a game (the title screen, the launcher) */
void ys_cheats_read(const struct Pce *pce, int game_running, YsCheatValues *v);

/* Infinite health: max H.P over a wounded H.P (called after every instruction while the cheat is on) */
void ys_cheats_keep_health(struct Pce *pce);
/* Infinite gold: 65535 (called after every instruction while the cheat is on) */
void ys_cheats_keep_gold(struct Pce *pce);
/* Infinite magic (Ys II): max M.P over a spent M.P, the same way as health -- it follows the level and never goes
 * over it. In Ys I $2C44/$2C49 are the high bytes of H.P and max H.P, so nothing is written while max M.P is 0
 * (which is also the case before Adol has any magic). */
void ys_cheats_keep_magic(struct Pce *pce);

/* The whole room lit: the mine's darkness is the background map's palette (the floor around Adol in palette 0, the
 * rest in palette 14, same tile number), so every palette-14 cell of the map gets palette 0 -- exactly what the game
 * itself does around Adol. Then every walker mask is a silhouette of the real tile, so Adol and the enemies both go
 * behind doorways, roofs and overhangs, and no mask needs hiding.
 * ys_cheats_mine_cells: once per frame, on = 1 while the option is on, window = 1 while one of the game's own
 * windows is open (g_ys_wins): nothing is learnt from it or painted over it then -- a window draws its letters into
 * the same tile map. It only acts while the mine's light actor (state $60) exists, so no other area is touched. Off (on = 0) after it was on: palette 14 goes back on the cells
 * outside the light's own rectangle, so the room looks right at once instead of staying lit until Adol walks.
 * ys_cheats_mine_cell: the VRAM write hook (main.c), so the cells the game writes *inside* the frame are lit before
 * its mask builder reads them. 1 = the write was changed. */
void ys_cheats_mine_cells(struct Pce *pce, int on, int window);
int ys_cheats_mine_cell(struct Pce *pce, uint16_t addr);
/* Hides the actor that draws the black circle around Adol (state $60) with bit 3 of its flags (the game's own
 * "hidden"); the masks are the game's. Called once per frame; the hiding itself runs per instruction
 * (ys_cheats_keep_circle_hidden). on = 0 puts the actor back. */
void ys_cheats_hide_mine_circle(struct Pce *pce, int on);
/* Per instruction: hides the light actor while the cheat is on; nothing else. */
void ys_cheats_keep_circle_hidden(struct Pce *pce);
/* How many actors we have hidden right now (test/debug). */
int ys_cheats_circle_hidden(void);

/* The values of the page, clamped to the maximum and written into the game */
void ys_cheats_set_gold(struct Pce *pce, int gold);
void ys_cheats_set_exp(struct Pce *pce, int exp);

#endif
