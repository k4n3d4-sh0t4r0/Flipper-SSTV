#include "sstv.h"
#include <string.h>

#define HALF 500000000ULL /* one half cycle: Hz * ns, where 1e9 is a full cycle */

void sstv_init(Sstv* s, SstvRowCb cb, void* ctx) {
    memset(s, 0, sizeof(*s));
    s->row_cb = cb;
    s->ctx = ctx;
}

static int clamp(int v) {
    return v < 0 ? 0 : v > 255 ? 255 : v;
}

static uint32_t level_freq(int v) {
    return 1500 + (uint32_t)clamp(v) * 800 / 255;
}

static int luma(const uint8_t* p) {
    return 16 + (65738 * p[0] + 129057 * p[1] + 25064 * p[2]) / 256000;
}

/* Chroma averaged over the two rows of the pair and two pixels. */
static int chroma(const Sstv* s, int x, bool red) {
    int r = 0, g = 0, b = 0;
    for(int row = 0; row < 2; row++) {
        const uint8_t* p = &s->rgb[row][x * 6];
        r += p[0] + p[3];
        g += p[1] + p[4];
        b += p[2] + p[5];
    }
    r /= 4;
    g /= 4;
    b /= 4;
    if(red) return 128 + (112439 * r - 94154 * g - 18285 * b) / 256000;
    return 128 + (-37945 * r - 74494 * g + 112439 * b) / 256000;
}

/* VIS header for Robot36 (code 8, even parity). */
static const struct {
    uint16_t freq, ms;
} vis[] = {
    {1900, 300}, {1200, 10}, {1900, 300}, {1200, 30}, {1300, 30}, {1300, 30},
    {1300, 30},  {1100, 30}, {1300, 30},  {1300, 30}, {1300, 30}, {1100, 30},
    {1200, 30},
};
#define VIS_COUNT ((int)(sizeof(vis) / sizeof(vis[0])))

static bool next_segment(Sstv* s, uint32_t* freq, uint32_t* ns) {
    if(s->vis < VIS_COUNT) {
        *freq = vis[s->vis].freq;
        *ns = vis[s->vis].ms * 1000000UL;
        s->vis++;
        return true;
    }
    if(s->line >= SSTV_H) return false;
    bool odd = s->line & 1;
    switch(s->step) {
    case 0: /* sync, loading the row pair on even lines */
        if(!odd && (!s->row_cb(s->ctx, s->line, s->rgb[0]) ||
                    !s->row_cb(s->ctx, s->line + 1, s->rgb[1]))) {
            s->error = true;
            return false;
        }
        *freq = 1200, *ns = 9000000, s->step++;
        break;
    case 1:
        *freq = 1500, *ns = 3000000, s->step++, s->px = 0;
        break;
    case 2: /* Y: 88 ms */
        *freq = level_freq(luma(&s->rgb[odd][s->px * 3])), *ns = 88000000 / SSTV_W;
        if(++s->px == SSTV_W) s->step++;
        break;
    case 3:
        *freq = odd ? 2300 : 1500, *ns = 4500000, s->step++;
        break;
    case 4:
        *freq = 1900, *ns = 1500000, s->step++, s->px = 0;
        break;
    default: /* R-Y (even) or B-Y (odd): 44 ms */
        *freq = level_freq(chroma(s, s->px, !odd)), *ns = 44000000 / (SSTV_W / 2);
        if(++s->px == SSTV_W / 2) s->step = 0, s->line++;
        break;
    }
    return true;
}

uint32_t sstv_next(Sstv* s) {
    while(true) {
        if(s->left_ns == 0) {
            if(!next_segment(s, &s->freq, &s->left_ns)) return 0;
        }
        uint64_t to_edge = (HALF - s->phase + s->freq - 1) / s->freq;
        if(to_edge > s->left_ns) {
            /* segment ends before the edge: keep the phase */
            s->phase += (uint64_t)s->freq * s->left_ns;
            s->pending_ns += s->left_ns;
            s->left_ns = 0;
            continue;
        }
        s->left_ns -= to_edge;
        s->phase += (uint64_t)s->freq * to_edge - HALF;
        uint64_t total = s->pending_ns + to_edge + s->carry_ns;
        s->pending_ns = 0;
        s->carry_ns = total % 1000;
        return total / 1000;
    }
}
