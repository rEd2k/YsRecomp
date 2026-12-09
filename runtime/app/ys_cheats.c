/* Cheats written into the game's RAM: see ys_cheats.h */
#include "app/ys_cheats.h"

#include <stdlib.h>
#include <string.h>

#include "app/redraw.h"    /* redraw_tiles_x/y */
#include "app/ys_engine.h" /* YS_ACTORS, YsList */
#include "pce/pce.h"

#define RAM(p, a) ((p)->ram[(a) - 0x2000])
/* The same address on the console bus (RAM is bank $F8-$FB, pce.h): pce_bus_write also counts the write on
 * the RAM page (ram_gen), which invalidates the recompiled code's stored signatures (recomp_sig.h). */
#define RAM_BUS(a) ((uint32_t)(PCE_RAM_BANK * PCE_BANK_SIZE) + ((a) - 0x2000))

#define HP 0x2C43
#define HP_MAX 0x2C48
#define MP 0x2C44       /* Ys II: magic points; Ys I: the high byte of H.P (max 0 there, see keep_magic) */
#define MP_MAX 0x2C49   /* Ys II: maximum magic points; Ys I: the high byte of max H.P */
#define GOLD 0x2C41
#define EXP 0x2ABB /* 3 bytes, little endian */

static void ram_write(Pce *pce, uint16_t addr, uint8_t value)
{
    pce_bus_write(pce, RAM_BUS(addr), value);
}

/* Writes a map cell and records it in the VDC scanline log exactly as a CPU VRAM write would (PCERecomp's
 * log_write): the smooth-motion redraw rebuilds intermediate images from that log, so changing vram[] alone makes
 * the map and Adol shimmer while walking. The log structures are public in pce/vdc.h; keeping this here means a
 * YsRecomp fork builds against upstream PCERecomp, with no second fork needed for this one helper. */
static void mine_vram_write(Pce *pce, uint16_t addr, uint16_t value)
{
    Vdc *v = &pce->vdc;
    VdcLineLog *log;
    if (addr >= VDC_VRAM_SIZE)
        return;
    v->vram[addr] = value;
    log = v->line_log;
    if (log && log->closed) {
        if (!log->next) {
            log->next = (VdcLineLog *)calloc(1, sizeof(VdcLineLog));
            if (log->next)
                log->next->last_row = -1;
        }
        log = log->next;
    }
    if (!log || log->last_row < 0)
        return;
    if (log->write_count == VDC_LOG_WRITES) {
        log->overflow = 1;
        return;
    }
    VdcLogWrite *w = &log->writes[log->write_count++];
    w->addr = addr;
    w->value = value;
    w->row = (int16_t)(log->last_row + 1);
}

void ys_cheats_read(const Pce *pce, int game_running, YsCheatValues *v)
{
    v->valid = game_running ? 1 : 0;
    v->gold = RAM(pce, GOLD) | RAM(pce, GOLD + 1) << 8;
    v->exp = RAM(pce, EXP) | RAM(pce, EXP + 1) << 8 | RAM(pce, EXP + 2) << 16;
    if (v->gold > YS_CHEAT_GOLD_MAX)
        v->gold = YS_CHEAT_GOLD_MAX;
    if (v->exp > YS_CHEAT_EXP_MAX)
        v->exp = YS_CHEAT_EXP_MAX;
}

void ys_cheats_keep_health(Pce *pce)
{
    uint8_t hp = RAM(pce, HP), max = RAM(pce, HP_MAX);
    if (hp != 0 && hp < max) /* 0: dead (the game's own death, which this cheat does not undo) */
        ram_write(pce, HP, max);
}

void ys_cheats_keep_magic(Pce *pce)
{
    uint8_t mp = RAM(pce, MP), max = RAM(pce, MP_MAX);
    /* max 0 = no magic yet, and Ys I (where these are the high bytes of H.P): nothing to do. Unlike H.P, M.P 0 is
     * not a death: a spell that used the last point is refilled. */
    if (max != 0 && mp < max)
        ram_write(pce, MP, max);
}

void ys_cheats_keep_gold(Pce *pce)
{
    if (RAM(pce, GOLD) != 0xFF || RAM(pce, GOLD + 1) != 0xFF) {
        ram_write(pce, GOLD, 0xFF);
        ram_write(pce, GOLD + 1, 0xFF);
    }
}

void ys_cheats_set_gold(Pce *pce, int gold)
{
    if (gold < 0)
        gold = 0;
    if (gold > YS_CHEAT_GOLD_MAX)
        gold = YS_CHEAT_GOLD_MAX;
    ram_write(pce, GOLD, (uint8_t)(gold & 0xFF));
    ram_write(pce, GOLD + 1, (uint8_t)(gold >> 8));
}

void ys_cheats_set_exp(Pce *pce, int exp)
{
    if (exp < 0)
        exp = 0;
    if (exp > YS_CHEAT_EXP_MAX)
        exp = YS_CHEAT_EXP_MAX;
    ram_write(pce, EXP, (uint8_t)(exp & 0xFF));
    ram_write(pce, EXP + 1, (uint8_t)(exp >> 8 & 0xFF));
    ram_write(pce, EXP + 2, (uint8_t)(exp >> 16));
}

/* ---- Reveal mines (see ys_cheats.h) ---- */
#define MINE_CELLS 0x1000 /* the map's cells (64 x 64, the largest map size) */
static struct {
    uint8_t hid[YS_ACTORS]; /* the light actor we hid: its flags as they were (0 = not ours) */
    int cells_on;           /* the whole map is being lit (the mine's light actor is there) */
    int window;             /* one of the game's windows is open: its cells are not the map's */
    int was_dark;           /* the screen went black (a fade, a room switch) and has not come back yet */
    int wrote;              /* map cells the game wrote since the last frame (a room load writes hundreds) */
    long frame;             /* counts the frames, for the per-frame caches */
    int lx, ly;             /* the light actor's position (dots), as the game reads it for the lit rectangle */
    uint16_t dark[MINE_CELLS];   /* what the game wrote at the cell while it was in the dark */
    uint8_t dark_ok[MINE_CELLS];
    uint8_t ours[MINE_CELLS];    /* the cell holds a value we wrote (so turning off can put the dark back) */
    uint16_t twin[0x10000];      /* dark value -> the lit value the game used for it (0xFFFF = not known) */
    uint16_t twin_back[0x10000]; /* and the other way, for putting the dark back */
    uint8_t lcount[0x800][16]; /* how many lit cells the game wrote of each tile in each palette (the majority wins) */
    uint8_t glyph[0x800];      /* a tile the game draws in a window (palette 15): text, never a map cell */
} g_mine;

/* The mine's darkness is the background map itself: the game draws the floor around Adol with palette 0 (lit) and
 * everything else with palette 14 (black), the same tile number; it redraws those cells as he walks. So the cheapest
 * way to light the whole room -- and the one that keeps the game's own logic happy -- is to take the palette 14 out of
 * every cell, exactly as the game does around Adol: the tile stays, the palette becomes 0. That also makes every
 * walker mask a silhouette built from the real map (the game draws a full black mask only over palette 14/15 cells),
 * so Adol and the enemies both go behind doorways, roofs and overhangs, and no mask has to be hidden.
 * A few things are not just a palette: the water is drawn with its own dark tile (brown) and the game writes the blue
 * one when Adol comes near. Those pairs are learnt from the game itself -- the value it wrote at a cell in the dark and
 * the one it wrote there once the cell was inside the light -- and then applied to every cell with the dark value. */
/* The learnt pairs start as "not known" (0xFFFF): a static array starts at 0, which is a real value */
static void mine_twin_init(void)
{
    static int done;
    if (done)
        return;
    memset(g_mine.twin, 0xFF, sizeof(g_mine.twin));
    memset(g_mine.twin_back, 0xFF, sizeof(g_mine.twin_back));
    done = 1;
}


static int bat_words(const Pce *pce)
{
    int reg = (pce->vdc.reg[9] >> 4) & 7;
    int n = redraw_tiles_x(reg) * redraw_tiles_y(reg);
    /* The map is the 64 x 32 cell ring (512 x 256 dots, YsList.cam_x/cam_y, ys_engine.h). The mode register can say
     * 64 x 64, but the rest of the video memory is tile patterns: writing there corrupts the tiles themselves, which
     * stays on screen afterwards (the rows of "S"s and the mess around the light circle at a save load). */
    if (n > 64 * 32)
        n = 64 * 32;
    return n > 0 && n <= VDC_VRAM_SIZE ? n : 0;
}

/* 1 = the screen is black or fading there (the game's own fade: every colour of the lit palette is 0). A doorway
 * transition and a room load both go through it, and the cells drawn during it are a mixture of the old room and the
 * new one -- painting them is what left the corruption around the doorways. */
static int screen_dark(const Pce *pce)
{
    const uint16_t *c = &pce->vce.color[0];
    for (int i = 1; i < 16; i++)
        if (c[i])
            return 0;
    return 1;
}

/* 1 = this map cell is inside the light's rectangle (the game's own, $72DA: +$40/-$30 dots in X, +$38/-$38 in Y
 * around the light actor) */
static int cell_in_light(const Pce *pce, uint16_t addr)
{
    int tx = redraw_tiles_x((pce->vdc.reg[9] >> 4) & 7);
    if (tx <= 0)
        return 0;
    int dx = (addr % tx) * 8 - g_mine.lx, dy = (addr / tx) * 8 - g_mine.ly;
    return dx >= -48 && dx < 64 && dy >= -56 && dy < 56;
}

/* The palette the game uses for a tile in the lit map: the one seen in most of its lit cells (a tile can appear with
 * two of them -- the water's edge uses the water palette where it is water and the floor's where it is floor). */
static int tile_palette(int tile)
{
    int best = -1, best_n = 0;
    for (int p = 0; p < 14; p++) {
        int n = g_mine.lcount[tile & 0x7FF][p];
        if (n > best_n) {
            best_n = n;
            best = p;
        }
    }
    return best;
}

static void tile_palette_note(int tile, int pal)
{
    uint8_t *c = &g_mine.lcount[tile & 0x7FF][pal & 15];
    if (*c < 255)
        (*c)++;
}


/* The palette for a tile nothing is known about: the one of the nearest known tiles *in tile order*, when the two
 * sides agree (the tiles of one thing are contiguous: the water's palette 1, the floor's 0, the rock's own). This is
 * decided once per tile and cached, because doing it per cell (looking at the cells around each one) cost enough time
 * to make the game feel laggy with the cheat on. */
static int tile_want(int tile)
{
    static int cache[0x800];
    static int cached = 0;
    int pal = tile_palette(tile), below = 0, above = 0, d;
    static long frame;
    if (cached != g_mine.frame + 1) { /* one frame's cache: -2 = not worked out yet */
        for (int t = 0; t < 0x800; t++)
            cache[t] = -2;
        cached = (int)(g_mine.frame + 1);
    }
    if (cache[tile] != -2)
        return cache[tile];
    if (pal >= 0)
        return cache[tile] = pal;
    for (d = 1; d <= 32 && !below; d++)
        if (tile - d >= 0 && tile_palette(tile - d) >= 0)
            below = d;
    for (d = 1; d <= 32 && !above; d++)
        if (tile + d <= 0x7FF && tile_palette(tile + d) >= 0)
            above = d;
    if (below && above && tile_palette(tile - below) == tile_palette(tile + above))
        return cache[tile] = tile_palette(tile - below);
    return cache[tile] = 0; /* nothing known: the plain lit palette (a dark hole would be worse) */
}

/* What a dark value should be lit as: the game's own value when a dark->lit pair was seen at that cell, else the
 * palette the game uses for its tile (seen lit anywhere), else the one the cells around it use. Only palette-14 values
 * are dark (palette 15 is a window, palettes 0..13 are already lit), so nothing else is ever rewritten. */
static int lit_of(uint16_t value, uint16_t *lit)
{
    int tile = value & 0x7FF, want;
    if (g_mine.twin[value] != 0xFFFF) {
        *lit = g_mine.twin[value];
        return *lit != value;
    }
    if ((value >> 12) != 14)
        return 0;
    /* The mine's own art starts at tile $340; below that is the game's window, menu, panel and font art ($1F0-$1F7
     * are the window frames -- painting those left white box outlines all over the room after using a menu). */
    if (tile < 0x300 || g_mine.glyph[tile])
        return 0;
    want = tile_want(tile);
    *lit = (uint16_t)(want << 12 | tile);
    return *lit != value;
}

int ys_cheats_mine_cell(Pce *pce, uint16_t addr)
{
    mine_twin_init();
    if (!g_mine.cells_on || g_mine.window || addr >= MINE_CELLS || addr >= bat_words(pce))
        return 0; /* a window draws its own cells in the map: never paint or learn from them, not even mid-frame */
    if (screen_dark(pce))
        return 0; /* a fade or a room switch: the cells are not the room's final ones */
    uint16_t value = pce->vdc.vram[addr], lit = 0;
    g_mine.wrote++;
    if ((value >> 12) != 14) {
        /* The game has just lit a cell: what it wrote is the lit value for every cell like it, and its tile's
         * palette for the ones that are still dark. */
        if ((value >> 12) == 15)
            g_mine.glyph[value & 0x7FF] = 1;
        if ((value >> 12) < 14 && (value & 0x7FF) >= 0x300) { /* the room's own art, lit: a sample worth learning */
            tile_palette_note(value, value >> 12);
            uint16_t dark = g_mine.dark[addr];
            /* Only a change of palette, never of tile: the game draws the lit version of the water with the same
             * tile in palette 13, so a pair like $E3D6 -> $13D6 is the same art lit. A pair that changes the tile is
             * a different feature of the map -- the staircase to the next depth writes stair tiles over the rock
             * when the light reaches it ($E384 -> $1341) -- and painting every cell of that dark value with it put
             * staircases all over the rock. Those cells stay dark until the game lights them itself. */
            if (g_mine.dark_ok[addr] && dark != value && (dark & 0x7FF) == (value & 0x7FF) &&
                g_mine.twin[dark] == 0xFFFF && g_mine.twin[value] == 0xFFFF && g_mine.twin_back[value] == 0xFFFF) {
                g_mine.twin[dark] = value;
                g_mine.twin_back[value] = dark;
            }
        }
        g_mine.dark_ok[addr] = 0;
        g_mine.ours[addr] = 0; /* the game's own value: not ours to take back */
        return 0;
    }
    g_mine.dark[addr] = value;
    g_mine.dark_ok[addr] = 1;
    if (!lit_of(value, &lit))
        return 0;
    /* As a CPU write, so the scanline log (which the smooth-motion redraw rebuilds every intermediate image from)
     * sees the same cell as the screen: changing the array alone made Adol and the map shimmer while walking. */
    mine_vram_write(pce, addr, lit);
    g_mine.ours[addr] = 1;
    return 1;
}

void ys_cheats_mine_cells(Pce *pce, int on, int window)
{
    mine_twin_init();
    g_mine.frame++;
    /* The light actor: it holds Adol's position and the game keeps the lit floor inside a rectangle around it. */
    int light = 0, lx = 0, ly = 0;
    for (int a = 0; a < YS_ACTORS; a++)
        if ((RAM(pce, 0x2F38 + a) & 0x20) && RAM(pce, 0x2EB6 + a) == 0x60) {
            light = 1;
            lx = (int16_t)(RAM(pce, 0x2F78 + a) | RAM(pce, 0x2FB8 + a) << 8);
            ly = (int16_t)(RAM(pce, 0x2FF8 + a) | RAM(pce, 0x3038 + a) << 8);
            break;
        }
    g_mine.lx = lx;
    g_mine.ly = ly;
    g_mine.window = window;
    if (g_mine.wrote > 200) {
        /* The whole room has been drawn again (a load, a room change): what we knew belongs to the room before --
         * its per-tile palettes and the values we had recorded for the off-restore. Keeping them painted a new room
         * with an old room's values (the odd squares and letters that appeared after a while). */
        memset(g_mine.lcount, 0, sizeof(g_mine.lcount));
        memset(g_mine.ours, 0, sizeof(g_mine.ours));
        memset(g_mine.dark_ok, 0, sizeof(g_mine.dark_ok));
    }
    g_mine.wrote = 0;
    if (!on) {
        /* Off: the dark comes back at once, so the room looks right without being walked over: only the cells we
         * changed, and only outside the light's own rectangle, get the exact value the game had written there. */
        if (g_mine.cells_on) {
            int n = bat_words(pce);
            for (int i = 0; i < n; i++) {
                /* Every cell we painted goes back to the value the game had there -- also the ones near Adol: what
                 * the game lit itself is not ours (the hook cleared ours[] when it wrote those), so the circle stays
                 * lit and only the rectangle we used to leave behind disappears. */
                if (!g_mine.ours[i])
                    continue;
                uint16_t value = pce->vdc.vram[i];
                if ((value >> 12) == 15) /* a window: the game's */
                    continue;
                mine_vram_write(pce, (uint16_t)i,
                                g_mine.dark_ok[i] ? g_mine.dark[i] : (uint16_t)(value | 0xE000));
                g_mine.ours[i] = 0;
            }
        }
        g_mine.cells_on = 0;
        return;
    }
    /* On: first read what the game itself shows lit (a room that has just been loaded teaches its tiles before
     * anything is painted), then light the dark cells -- and correct the ones we painted before their tile was
     * known. The game's own lit cells are never touched. */
    g_mine.cells_on = light;
    if (!light)
        return;
    /* One of the game's windows (a message box, the inventory, a shop) draws its own tiles into the same map: while
     * one is open, neither learn from it nor paint over it, or its letters end up scattered in the room. */
    if (screen_dark(pce)) {
        /* A fade or a room switch: the map is about to be (or is being) replaced. Forget what the room before taught
         * us -- its palette per tile and the values we had recorded for the off-restore -- and leave this frame to
         * the game. Coming *out* of a doorway, the screen is already partially bright while the map is still a
         * mixture of the two rooms: painting there with the old room's palettes is what corrupted the boss door. */
        /* A room is being replaced, and what was learnt belongs to the room before: tile $3C0 is the blue brick of
         * the boss room in palette 3 and the magenta rock of the mine in palette 0. Keeping the learnt pairs painted
         * the mine's rock in the boss room's palette -- the green patches that only appeared after leaving that room. */
        g_mine.was_dark = 1;
        memset(g_mine.lcount, 0, sizeof(g_mine.lcount));
        memset(g_mine.ours, 0, sizeof(g_mine.ours));
        memset(g_mine.dark_ok, 0, sizeof(g_mine.dark_ok));
        memset(g_mine.twin, 0xFF, sizeof(g_mine.twin));
        memset(g_mine.twin_back, 0xFF, sizeof(g_mine.twin_back));
        return;
    }
    if (g_mine.was_dark) { /* the new room is on screen: start from nothing, the first pass learns from it */
        g_mine.was_dark = 0;
        memset(g_mine.lcount, 0, sizeof(g_mine.lcount));
        memset(g_mine.ours, 0, sizeof(g_mine.ours));
        memset(g_mine.dark_ok, 0, sizeof(g_mine.dark_ok));
        memset(g_mine.twin, 0xFF, sizeof(g_mine.twin));
        memset(g_mine.twin_back, 0xFF, sizeof(g_mine.twin_back));
    }
    if (window)
        return;
    int n = bat_words(pce);
    for (int i = 0; i < n; i++) {
        uint16_t value = pce->vdc.vram[i];
        if ((value >> 12) == 15)
            g_mine.glyph[value & 0x7FF] = 1;
        else if (!g_mine.ours[i] && (value >> 12) < 14 && (value & 0x7FF) >= 0x300)
            tile_palette_note(value, value >> 12);
    }
    for (int i = 0; i < n; i++) {
        uint16_t value = pce->vdc.vram[i], lit = 0, src;
        if ((value >> 12) == 14) {
            src = value;
        } else if (g_mine.ours[i] && g_mine.dark_ok[i]) {
            src = g_mine.dark[i]; /* ours: re-check what we painted, in case its tile's palette was learnt since */
        } else {
            continue; /* the game's own cell */
        }
        if (!lit_of(src, &lit) || lit == value)
            continue;
        if ((value >> 12) == 14) {
            g_mine.dark[i] = value;
            g_mine.dark_ok[i] = 1;
        }
        mine_vram_write(pce, (uint16_t)i, lit);
        g_mine.ours[i] = 1;
    }
}

void ys_cheats_hide_mine_circle(Pce *pce, int on)
{
    /* Off: put back every actor we hid. On: the work is done per instruction (ys_cheats_keep_circle_hidden), because
     * the game reuses the light actor and places it *inside* the frame. */
    if (on)
        return;
    for (int a = 0; a < YS_ACTORS; a++)
        if (g_mine.hid[a]) {
            uint8_t flags = RAM(pce, 0x2F38 + a);
            ram_write(pce, (uint16_t)(0x2F38 + a), (uint8_t)((flags & ~0x08) | (g_mine.hid[a] & 0x08)));
            g_mine.hid[a] = 0;
        }
}

int ys_cheats_circle_hidden(void)
{
    int n = 0;
    for (int a = 0; a < YS_ACTORS; a++)
        if (g_mine.hid[a])
            n++;
    return n;
}

void ys_cheats_keep_circle_hidden(Pce *pce)
{
    /* Hides the light actor only: the 12 black sprites that draw the circle around Adol (state $60). The masks are the
     * game's -- with the whole map lit they are silhouettes of the real tiles, so they cover whoever walks under a
     * doorway or an overhang and nobody else.
     * What was hidden is remembered in hid[] (the flags as the game had them) instead of being read back from memory:
     * reading our own write back made the circle flicker. */
    for (int a = 0; a < YS_ACTORS; a++) {
        uint8_t flags = RAM(pce, 0x2F38 + a), was = g_mine.hid[a], state = RAM(pce, 0x2EB6 + a);
        /* The light is the actor in state $60 with bit 5 of its flags: hiding it sets bit 3, not bit 5, so it is
         * still recognised after our own write (matching the exact flags $A3 instead is what made it flicker once).
         * When the game reuses the slot for something else (the boss room's door actor is in the same slot after a
         * room change) the state is not $60 any more and the flags go back: the slot is the game's again. */
        int light = state == 0x60 && (flags & 0x20);
        if (!light) {
            if (!was)
                continue;
            if ((flags & 0x08) != (was & 0x08)) /* it is another thing now: give the game its flags back */
                ram_write(pce, (uint16_t)(0x2F38 + a), (uint8_t)((flags & ~0x08) | (was & 0x08)));
            g_mine.hid[a] = 0;
            continue;
        }
        if (!(flags & 0x08)) {
            ram_write(pce, (uint16_t)(0x2F38 + a), (uint8_t)(flags | 0x08));
            g_mine.hid[a] = 0xA3;
        }
    }
}
