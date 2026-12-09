/* Ys panel read from VRAM: see ys_panel.h */
#include "app/ys_panel.h"

#include <string.h>

#include "app/ys_scroll.h"
#include "pce/pce.h"

/* The map line shown on the panel's 1st line (the lower frame starts at YS_SCROLL_LOW_ROW) and where its cells
 * are in the background map (the 32/64-cell ring of the tilemap). 0 = the panel is not on whole map cells. */
static int panel_bat(const struct Pce *pce, int *bw, int *bh, int *line, int *col0)
{
    const uint8_t *ram = pce->ram;
    int bxr = (ram[0x020E] | ram[0x020F] << 8) & 0x3FF, byr = (ram[0x0212] | ram[0x0213] << 8) & 0x1FF;
    int mwr = pce->vdc.reg[9];
    static const int k_bat_w[4] = { 32, 64, 128, 128 };
    *bw = k_bat_w[(mwr >> 4) & 3];
    *bh = mwr & 0x40 ? 64 : 32;
    *line = byr + 1 + (YS_PANEL_Y - YS_SCROLL_LOW_ROW);
    *col0 = bxr / 8;
    return !((*line & 7) || (bxr & 7));
}

/* The inner color of a full bar tile (506, 507), in palette p: as it comes out in the image */
static uint32_t bar_tile_rgb(const struct Pce *pce, int pal, int tile)
{
    const uint16_t *t = &pce->vdc.vram[(tile * 16) & (VDC_VRAM_SIZE - 1)];
    uint16_t a = t[4], b = t[4 + 8];
    int c = (a >> 7 & 1) | (a >> 15 & 1) << 1 | (b >> 7 & 1) << 2 | (b >> 15 & 1) << 3;
    return vce_rgb(pce->vce.color[(pal << 4 | c) & 0x1FF]);
}

void ys_panel_read(const struct Pce *pce, YsPanel *p)
{
    memset(p, 0, sizeof(*p));
    const uint8_t *ram = pce->ram; /* $2000- */
    p->next_level = (uint32_t)ram[0x2C4A - 0x2000] | (uint32_t)ram[0x2C4B - 0x2000] << 8 | (uint32_t)ram[0x2C4C - 0x2000] << 16;
    p->hp_max = ram[0x2C48 - 0x2000];
    int bw, bh, line, col0;
    if (!panel_bat(pce, &bw, &bh, &line, &col0))
        return;
    for (int r = 0; r < YS_PANEL_ROWS; r++)
        for (int c = 0; c < YS_PANEL_COLS; c++) {
            uint16_t e = pce->vdc.vram[((line / 8 + r) % bh) * bw + (col0 + c) % bw];
            p->cell[r][c] = e;
            const uint16_t *t = &pce->vdc.vram[(YS_TILE(e) * 16) & (VDC_VRAM_SIZE - 1)];
            for (int y = 0; y < 8; y++) {
                uint16_t a = t[y], b = t[y + 8];
                for (int x = 0; x < 8; x++) {
                    int bit = 7 - x;
                    p->pix[r * 8 + y][c * 8 + x] = (uint8_t)((a >> bit & 1) | (a >> (bit + 8) & 1) << 1 |
                                                             (b >> bit & 1) << 2 | (b >> (bit + 8) & 1) << 3);
                }
            }
        }
    int bar_pal = YS_PAL(p->cell[2][YS_BAR_FIRST_COL]);
    p->bar_yellow = bar_tile_rgb(pce, bar_pal, YS_TILE_BAR_YELLOW);
    p->bar_red = bar_tile_rgb(pce, bar_pal, YS_TILE_BAR_RED);
    p->valid = 1;
}

int ys_panel_lit(const YsPanel *p, int x, int y)
{
    x -= YS_PANEL_X;
    y -= YS_PANEL_Y;
    return p && p->valid && x >= 0 && y >= 0 && x < YS_PANEL_W && y < YS_PANEL_H && p->pix[y][x];
}

/* 0 = empty cell, 1 = label letter, 2 = digit or "/" (cell c of the text line) */
static int text_kind(const YsPanel *p, int c)
{
    int t = YS_TILE(p->cell[0][c]);
    return t >= YS_TILE_LABEL_FIRST && t <= YS_TILE_LABEL_LAST ? 1 : t >= YS_TILE_DIGIT_FIRST && t <= YS_TILE_DIGIT_LAST ? 2 : 0;
}

int ys_panel_write_values(struct Pce *pce)
{
    YsPanel p;
    ys_panel_read(pce, &p);
    if (!p.valid)
        return 0;
    int bw, bh, line, col0;
    if (!panel_bat(pce, &bw, &bh, &line, &col0))
        return 0;
    const uint8_t *ram = pce->ram;
    int gold = ram[0x2C41 - 0x2000] | ram[0x2C42 - 0x2000] << 8;
    int exp = ram[0x2ABB - 0x2000] | ram[0x2ABC - 0x2000] << 8 | ram[0x2ABD - 0x2000] << 16;
    int changed = 0;
    for (int c = 0; c < YS_PANEL_COLS;) {
        if (text_kind(&p, c) != 1) {
            c++;
            continue;
        }
        int end = c; /* the run of letters of this label (H.P, M.P, EXP, GOLD) */
        while (end + 1 < YS_PANEL_COLS && text_kind(&p, end + 1) == 1)
            end++;
        int kind = YS_TILE(p.cell[0][c]), first = end + 1, last = YS_PANEL_COLS - 1;
        for (int k = first; k < YS_PANEL_COLS; k++) /* the cells up to the next label */
            if (text_kind(&p, k) == 1) {
                last = k - 1;
                break;
            }
        while (first <= last && text_kind(&p, first) == 0) /* the blank the layout leaves after the label */
            first++;
        int value = kind == YS_TILE_G ? gold : kind == YS_TILE_E ? exp : -1;
        if (value >= 0 && last >= first) {
            int stop = last; /* Ys I shows "current/next" EXP: only the current one */
            for (int k = first; k <= last; k++)
                if (YS_TILE(p.cell[0][k]) == YS_TILE_SLASH) {
                    stop = k - 1;
                    break;
                }
            /* The game writes the number zero-padded to the field (GOLD is "01259"), so the run of digit cells is
             * the field; a value with more digits may use the blank cells up to the next label. */
            int run = first;
            while (run <= stop && text_kind(&p, run) == 2)
                run++;
            int width = run - first, digits = 1;
            for (int v = value / 10; v; v /= 10)
                digits++;
            while (width < digits && first + width <= stop && text_kind(&p, first + width) == 0)
                width++;
            for (int k = first + width - 1; k >= first; k--) {
                int d = value % 10;
                value /= 10;
                uint16_t word = (uint16_t)(YS_PAL(p.cell[0][k]) << 12 | (YS_TILE_DIGIT_FIRST + d));
                int at = ((line / 8) % bh) * bw + (col0 + k) % bw;
                if (pce->vdc.vram[at] != word) {
                    pce->vdc.vram[at] = word;
                    changed = 1;
                }
            }
        }
        c = end + 1;
    }
    return changed;
}
