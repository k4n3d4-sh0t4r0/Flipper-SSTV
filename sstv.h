/* Robot36 encoder producing square-wave half periods. No Flipper dependency. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define SSTV_W 320
#define SSTV_H 240

/* Fill rgb[SSTV_W * 3] with image row y (0 = top). Return false to abort. */
typedef bool (*SstvRowCb)(void* ctx, int y, uint8_t* rgb);

typedef struct {
    SstvRowCb row_cb;
    void* ctx;
    uint8_t rgb[2][SSTV_W * 3];
    int vis; /* next VIS segment */
    int line;
    int step; /* segment inside the line */
    int px;
    bool error;
    /* tone synthesis: time in ns, phase in 1e-9 cycles */
    uint32_t freq;
    uint32_t left_ns;
    uint64_t phase;
    uint64_t pending_ns;
    uint32_t carry_ns;
} Sstv;

void sstv_init(Sstv* s, SstvRowCb cb, void* ctx);
/* Next half period in microseconds, 0 when the picture is finished. */
uint32_t sstv_next(Sstv* s);
