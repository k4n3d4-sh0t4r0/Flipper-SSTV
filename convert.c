#include "convert.h"
#include <stdlib.h>
#include <string.h>
#include "picojpeg/picojpeg.h"

#define MAX_SIZE 16384
#define WINDOW_MAX 32768

typedef enum {
    FormatBmp,
    FormatPng,
    FormatJpeg,
} Format;

/* Huffman decoding table: codes up to FAST_BITS long are looked up directly. */
#define FAST_BITS 9
typedef struct {
    uint16_t fast[1 << FAST_BITS]; /* symbol << 4 | length, 0 when not there */
    uint16_t count[16];
    uint16_t symbol[288];
} Huffman;

typedef struct {
    const ConvertIo* io;
    ConvertResult result;
    Format format;
    int src_w, src_h;

    /* buffered input */
    uint8_t in[1024];
    size_t in_pos, in_len;
    bool eof;

    /* scaling: source rows are summed until a row of the picture is complete */
    int out_w, out_h; /* BMP */
    int pic_w, pic_h; /* picture inside the BMP */
    int in_x, in_w, in_h; /* part of the decoded picture fed to the scaler */
    int first_row; /* decoded rows above that part */
    int row; /* decoded rows so far */
    int mid_w, mid_h; /* smaller of in and pic */
    int in_y, mid_y, pic_y, first_y;
    uint32_t* sums;
    uint8_t* out;

    /* BMP */
    uint32_t bmp_offset;
    int bmp_bytes;
    bool bmp_bottom_up;

    /* PNG */
    int depth, color;
    int png_bytes; /* per pixel, at least 1 */
    size_t line_size, line_pos;
    int corner_pos, filter;
    uint8_t corner[8]; /* previous row, one pixel to the left */
    uint8_t* line;
    uint8_t palette[256][3];
    uint8_t palette_alpha[256];
    uint32_t chunk_left;
    uint32_t bits;
    int bit_count, overrun;
    uint8_t* window;
    uint32_t window_size, window_pos;
    bool window_full;
    Huffman lit, dist;
} Conv;

static bool fail(Conv* c, ConvertResult result) {
    if(c->result == ConvertOk) c->result = result;
    return false;
}

/* ---- input ---- */

static int get8(Conv* c) {
    if(c->in_pos == c->in_len) {
        c->in_pos = 0;
        c->in_len = c->eof ? 0 : c->io->read(c->io->ctx, c->in, sizeof(c->in));
        if(!c->in_len) {
            c->eof = true;
            return 0;
        }
    }
    return c->in[c->in_pos++];
}

static uint32_t le32(Conv* c) {
    uint32_t v = get8(c);
    v |= (uint32_t)get8(c) << 8;
    v |= (uint32_t)get8(c) << 16;
    return v | (uint32_t)get8(c) << 24;
}

static uint32_t be32(Conv* c) {
    uint32_t v = 0;
    for(int i = 0; i < 4; i++)
        v = v << 8 | get8(c);
    return v;
}

static bool seek(Conv* c, uint32_t position) {
    c->in_pos = c->in_len = 0;
    c->eof = false;
    return c->io->seek(c->io->ctx, position) || fail(c, ConvertCorrupt);
}

static void skip(Conv* c, uint32_t n) {
    while(n-- && !c->eof)
        get8(c);
}

/* ---- output ---- */

static bool write_out(Conv* c, const void* data, size_t size) {
    return c->io->write(c->io->ctx, data, size) || fail(c, ConvertWriteError);
}

static bool black_rows(Conv* c, int n) {
    memset(c->out, 0, c->out_w * 3);
    while(n-- > 0)
        if(!write_out(c, c->out, c->out_w * 3)) return false;
    return true;
}

static void put32(uint8_t* p, uint32_t v) {
    for(int i = 0; i < 4; i++)
        p[i] = v >> (8 * i);
}

static void* alloc(Conv* c, size_t size) {
    void* p = c->io->alloc(size);
    if(!p) fail(c, ConvertNoMemory);
    return p;
}

/* a * b / c, rounded, at least 1 */
static int scaled(int a, int b, int c) {
    int v = (a * b + c / 2) / c;
    return v < 1 ? 1 : v;
}

/* Size of the picture inside the output, and part of the source used for it. */
static void fit(Conv* c, int width, int height, bool crop) {
    bool wide = c->src_w * height >= c->src_h * width;
    c->out_w = c->pic_w = width;
    c->out_h = c->pic_h = height;
    c->in_w = c->src_w;
    c->in_h = c->src_h;
    if(crop && wide)
        c->in_w = scaled(c->src_h, width, height);
    else if(crop)
        c->in_h = scaled(c->src_w, height, width);
    else if(wide)
        c->pic_h = scaled(c->src_h, width, c->src_w);
    else
        c->pic_w = scaled(c->src_w, height, c->src_h);
    if(c->in_w > c->src_w) c->in_w = c->src_w;
    if(c->in_h > c->src_h) c->in_h = c->src_h;
}

static bool scaler_start(Conv* c, int frame_w, int frame_h) {
    int in_w = c->in_w, in_h = c->in_h;
    c->in_x = (frame_w - in_w) / 2;
    c->first_row = (frame_h - in_h) / 2;
    c->mid_w = in_w < c->pic_w ? in_w : c->pic_w;
    c->mid_h = in_h < c->pic_h ? in_h : c->pic_h;
    if(!(c->sums = alloc(c, c->mid_w * 3 * sizeof(uint32_t)))) return false;
    if(!(c->out = alloc(c, c->out_w * 3))) return false;
    memset(c->sums, 0, c->mid_w * 3 * sizeof(uint32_t));

    uint8_t h[54] = {'B', 'M'};
    uint32_t size = c->out_w * 3 * c->out_h; /* widths are multiples of 4 */
    put32(h + 2, sizeof(h) + size);
    put32(h + 10, sizeof(h));
    put32(h + 14, 40);
    put32(h + 18, c->out_w);
    put32(h + 22, -c->out_h); /* top row first */
    h[26] = 1;
    h[28] = 24;
    put32(h + 34, size);
    return write_out(c, h, sizeof(h)) && black_rows(c, (c->out_h - c->pic_h) / 2);
}

static int mid_column(const Conv* c, int x) {
    return c->mid_w == c->in_w ? x : ((x + 1) * c->mid_w - 1) / c->in_w;
}

static inline void add_pixel(Conv* c, int column, int r, int g, int b) {
    uint32_t* s = &c->sums[column * 3];
    s[0] += r;
    s[1] += g;
    s[2] += b;
}

static bool progress(Conv* c) {
    return c->io->progress(c->io->ctx, c->row * 100 / (c->first_row + c->in_h)) ||
           fail(c, ConvertCancelled);
}

/* Is the row being decoded part of the picture? */
static bool row_used(const Conv* c) {
    return c->row >= c->first_row;
}

/* A row has been decoded, and added to the sums if it is used. */
static bool end_row(Conv* c) {
    bool used = row_used(c);
    c->row++;
    if(!used) return progress(c);
    c->in_y++;
    if(c->in_y < (c->mid_y + 1) * c->in_h / c->mid_h) return true;

    uint32_t rows = c->in_y - c->first_y;
    int left = (c->out_w - c->pic_w) / 2;
    memset(c->out, 0, c->out_w * 3);
    for(int x = 0; x < c->pic_w; x++) {
        int m = x * c->mid_w / c->pic_w;
        uint32_t n = rows * ((m + 1) * c->in_w / c->mid_w - m * c->in_w / c->mid_w);
        for(int i = 0; i < 3; i++) /* BMP is in BGR order */
            c->out[(left + x) * 3 + 2 - i] = (c->sums[m * 3 + i] + n / 2) / n;
    }
    while(c->pic_y < c->pic_h && c->pic_y * c->mid_h / c->pic_h == c->mid_y) {
        if(!write_out(c, c->out, c->out_w * 3)) return false;
        c->pic_y++;
    }
    memset(c->sums, 0, c->mid_w * 3 * sizeof(uint32_t));
    c->mid_y++;
    c->first_y = c->in_y;
    return progress(c);
}

static bool scaler_finish(Conv* c) {
    return black_rows(c, c->out_h - c->pic_h - (c->out_h - c->pic_h) / 2);
}

/* ---- BMP ---- */

static bool bmp_header(Conv* c) {
    skip(c, 8);
    c->bmp_offset = le32(c);
    skip(c, 4);
    int32_t w = le32(c), h = le32(c);
    skip(c, 2);
    int bpp = get8(c);
    skip(c, 1);
    uint32_t compression = le32(c);
    if(!((bpp == 24 && compression == 0) || (bpp == 32 && (compression == 0 || compression == 3))))
        return fail(c, ConvertUnsupported);
    if(h < -MAX_SIZE) return fail(c, ConvertTooBig);
    c->bmp_bytes = bpp / 8;
    c->bmp_bottom_up = h > 0;
    c->src_w = w;
    c->src_h = h > 0 ? h : -h;
    return true;
}

static bool bmp_decode(Conv* c) {
    uint32_t stride = (c->src_w * c->bmp_bytes + 3) & ~3;
    c->row = c->first_row; /* the rows above are not read */
    while(c->in_y < c->in_h) {
        int row = c->bmp_bottom_up ? c->src_h - 1 - c->row : c->row;
        if(!seek(c, c->bmp_offset + row * stride + c->in_x * c->bmp_bytes)) return false;
        for(int x = 0; x < c->in_w; x++) {
            int b = get8(c), g = get8(c), r = get8(c);
            if(c->bmp_bytes == 4) get8(c);
            add_pixel(c, mid_column(c, x), r, g, b);
        }
        if(c->eof) return fail(c, ConvertCorrupt);
        if(!end_row(c)) return false;
    }
    return true;
}

/* ---- PNG ---- */

#define CHUNK(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

static bool png_header(Conv* c) {
    skip(c, 6);
    if(be32(c) != 13 || be32(c) != CHUNK('I', 'H', 'D', 'R')) return fail(c, ConvertCorrupt);
    uint32_t w = be32(c), h = be32(c);
    if(w > MAX_SIZE || h > MAX_SIZE) return fail(c, ConvertTooBig);
    c->src_w = w;
    c->src_h = h;
    c->depth = get8(c);
    c->color = get8(c);
    get8(c);
    get8(c);
    int interlace = get8(c);
    skip(c, 4);

    static const uint8_t channels[7] = {1, 0, 3, 1, 2, 0, 4};
    int d = c->depth;
    int n = c->color < 7 ? channels[c->color] : 0;
    if(!n || !(d == 8 || (d == 16 && c->color != 3) ||
               ((d == 1 || d == 2 || d == 4) && (c->color == 0 || c->color == 3))))
        return fail(c, ConvertUnsupported);
    if(interlace) return fail(c, ConvertInterlaced);
    c->png_bytes = n * d < 8 ? 1 : n * d / 8;
    c->line_size = ((size_t)w * n * d + 7) / 8;
    return true;
}

/* Next byte of the compressed data, which may be split in several IDAT chunks. */
static int idat8(Conv* c) {
    while(!c->chunk_left) {
        skip(c, 4); /* CRC */
        c->chunk_left = be32(c);
        if(be32(c) != CHUNK('I', 'D', 'A', 'T') || c->eof) {
            c->eof = true;
            c->chunk_left = 0;
            break;
        }
    }
    if(c->eof) {
        /* the last code may be looked up with a few bits past the end */
        if(++c->overrun > 4) fail(c, ConvertCorrupt);
        return 0;
    }
    c->chunk_left--;
    return get8(c);
}

static void need_bits(Conv* c, int n) {
    while(c->bit_count < n) {
        c->bits |= (uint32_t)idat8(c) << c->bit_count;
        c->bit_count += 8;
    }
}

static void drop_bits(Conv* c, int n) {
    c->bits >>= n;
    c->bit_count -= n;
}

static int get_bits(Conv* c, int n) {
    need_bits(c, n);
    int v = c->bits & ((1u << n) - 1);
    drop_bits(c, n);
    return v;
}

static bool huffman_build(Huffman* h, const uint8_t* lengths, int n) {
    uint16_t offset[16], code[16];
    memset(h->count, 0, sizeof(h->count));
    memset(h->fast, 0, sizeof(h->fast));
    for(int i = 0; i < n; i++)
        h->count[lengths[i]]++;
    h->count[0] = 0;
    int left = 1;
    offset[0] = offset[1] = code[0] = 0;
    for(int len = 1; len < 16; len++) {
        left = left * 2 - h->count[len];
        if(left < 0) return false;
        code[len] = (code[len - 1] + h->count[len - 1]) << 1;
        if(len < 15) offset[len + 1] = offset[len] + h->count[len];
    }
    for(int i = 0; i < n; i++) {
        int len = lengths[i];
        if(!len) continue;
        h->symbol[offset[len]++] = i;
        int value = code[len]++, reversed = 0;
        if(len > FAST_BITS) continue;
        for(int b = 0; b < len; b++)
            reversed |= ((value >> b) & 1) << (len - 1 - b);
        for(int k = reversed; k < 1 << FAST_BITS; k += 1 << len)
            h->fast[k] = i << 4 | len;
    }
    return true;
}

static int huffman_get(Conv* c, const Huffman* h) {
    need_bits(c, 15);
    int entry = h->fast[c->bits & ((1 << FAST_BITS) - 1)];
    if(entry) {
        drop_bits(c, entry & 15);
        return entry >> 4;
    }
    int code = 0, first = 0, index = 0;
    for(int len = 1; len < 16; len++) {
        code |= (c->bits >> (len - 1)) & 1;
        int count = h->count[len];
        if(code - count < first) {
            drop_bits(c, len);
            return h->symbol[index + code - first];
        }
        index += count;
        first = (first + count) << 1;
        code <<= 1;
    }
    fail(c, ConvertCorrupt);
    return 256;
}

static bool png_row(Conv* c) {
    if(!row_used(c)) return end_row(c);
    int depth = c->depth;
    const uint8_t* p = c->line + (depth < 8 ? 0 : c->in_x * c->png_bytes);
    int step = depth == 16 ? 2 : 1; /* 16 bits: keep the high byte */
    for(int x = 0; x < c->in_w; x++) {
        int r, g, b, a = 255;
        if(depth < 8) {
            int bit = (c->in_x + x) * depth;
            int shift = 8 - depth - (bit & 7);
            r = (p[bit / 8] >> shift) & ((1 << depth) - 1);
            if(c->color == 0) r = r * 255 / ((1 << depth) - 1);
        } else {
            r = p[0];
            p += step;
        }
        g = b = r;
        if(c->color == 3) {
            const uint8_t* entry = c->palette[r];
            a = c->palette_alpha[r];
            r = entry[0];
            g = entry[1];
            b = entry[2];
        } else if(c->color & 2) {
            g = p[0];
            b = p[step];
            p += 2 * step;
        }
        if(c->color & 4) {
            a = p[0];
            p += step;
        }
        if(a != 255) { /* transparent pixels are shown on white */
            int white = (255 - a) * 255 + 127;
            r = (r * a + white) / 255;
            g = (g * a + white) / 255;
            b = (b * a + white) / 255;
        }
        add_pixel(c, mid_column(c, x), r, g, b);
    }
    return end_row(c);
}

/* Undo the PNG filters on decompressed bytes, keeping only one row in memory. */
static bool png_unfilter(Conv* c, const uint8_t* data, uint32_t size) {
    for(uint32_t n = 0; n < size && c->in_y < c->in_h; n++) {
        if(c->filter < 0) {
            c->filter = data[n];
            if(c->filter > 4) return fail(c, ConvertCorrupt);
            memset(c->corner, 0, sizeof(c->corner));
            c->line_pos = c->corner_pos = 0;
            continue;
        }
        size_t i = c->line_pos;
        int up = c->line[i];
        int left = i >= (size_t)c->png_bytes ? c->line[i - c->png_bytes] : 0;
        int corner = c->corner[c->corner_pos];
        int predicted = 0;
        if(c->filter == 1) {
            predicted = left;
        } else if(c->filter == 2) {
            predicted = up;
        } else if(c->filter == 3) {
            predicted = (left + up) / 2;
        } else if(c->filter == 4) {
            int pa = abs(up - corner), pb = abs(left - corner), pc = abs(left + up - 2 * corner);
            predicted = pa <= pb && pa <= pc ? left : pb <= pc ? up : corner;
        }
        c->line[i] = data[n] + predicted;
        c->corner[c->corner_pos] = up;
        if(++c->corner_pos == c->png_bytes) c->corner_pos = 0;
        if(++c->line_pos == c->line_size) {
            c->filter = -1;
            if(!png_row(c)) return false;
        }
    }
    return true;
}

static bool put_byte(Conv* c, uint8_t v) {
    c->window[c->window_pos++] = v;
    if(c->window_pos < c->window_size) return true;
    c->window_pos = 0;
    c->window_full = true;
    return png_unfilter(c, c->window, c->window_size);
}

static bool dynamic_tables(Conv* c) {
    static const uint8_t order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[320] = {0};
    int lit = get_bits(c, 5) + 257, dist = get_bits(c, 5) + 1, n = get_bits(c, 4) + 4;
    if(lit > 286 || dist > 30) return fail(c, ConvertCorrupt);
    for(int i = 0; i < n; i++)
        lengths[order[i]] = get_bits(c, 3);
    if(!huffman_build(&c->lit, lengths, 19)) return fail(c, ConvertCorrupt);
    memset(lengths, 0, sizeof(lengths));
    for(int i = 0; i < lit + dist;) {
        int symbol = huffman_get(c, &c->lit);
        if(c->result != ConvertOk) return false;
        if(symbol < 16) {
            lengths[i++] = symbol;
            continue;
        }
        int value = 0, repeat;
        if(symbol == 16) {
            if(i == 0) return fail(c, ConvertCorrupt);
            value = lengths[i - 1];
            repeat = 3 + get_bits(c, 2);
        } else {
            repeat = symbol == 17 ? 3 + get_bits(c, 3) : 11 + get_bits(c, 7);
        }
        if(i + repeat > lit + dist) return fail(c, ConvertCorrupt);
        while(repeat--)
            lengths[i++] = value;
    }
    return (huffman_build(&c->lit, lengths, lit) && huffman_build(&c->dist, lengths + lit, dist)) ||
           fail(c, ConvertCorrupt);
}

static void fixed_tables(Conv* c) {
    uint8_t lengths[288];
    memset(lengths, 8, 144);
    memset(lengths + 144, 9, 112);
    memset(lengths + 256, 7, 24);
    memset(lengths + 280, 8, 8);
    huffman_build(&c->lit, lengths, 288);
    memset(lengths, 5, 30);
    huffman_build(&c->dist, lengths, 30);
}

static bool inflate_codes(Conv* c) {
    static const uint16_t len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10,  11,  13,
                                          15, 17, 19, 23, 27, 31, 35, 43,  51,  59,
                                          67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t dist_base[30] = {
        1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    while(true) {
        int symbol = huffman_get(c, &c->lit);
        if(c->result != ConvertOk) return false;
        if(symbol < 256) {
            if(!put_byte(c, symbol)) return false;
            continue;
        }
        if(symbol == 256) return true;
        if(symbol > 285) return fail(c, ConvertCorrupt);
        int length = len_base[symbol - 257] + get_bits(c, len_extra[symbol - 257]);
        symbol = huffman_get(c, &c->dist);
        if(c->result != ConvertOk) return false;
        if(symbol > 29) return fail(c, ConvertCorrupt);
        uint32_t distance = dist_base[symbol] + get_bits(c, symbol < 2 ? 0 : symbol / 2 - 1);
        if(distance > (c->window_full ? c->window_size : c->window_pos))
            return fail(c, ConvertCorrupt);
        while(length--) {
            uint32_t from = (c->window_pos - distance) & (c->window_size - 1);
            if(!put_byte(c, c->window[from])) return false;
        }
    }
}

static bool inflate_stored(Conv* c) {
    drop_bits(c, c->bit_count & 7);
    int length = get_bits(c, 16);
    if((length ^ get_bits(c, 16)) != 0xFFFF) return fail(c, ConvertCorrupt);
    while(length--) {
        uint8_t v = get_bits(c, 8);
        if(c->result != ConvertOk || !put_byte(c, v)) return false;
    }
    return true;
}

static bool png_decode(Conv* c) {
    memset(c->palette_alpha, 255, sizeof(c->palette_alpha));
    while(true) {
        uint32_t size = be32(c), type = be32(c);
        if(c->eof || type == CHUNK('I', 'E', 'N', 'D')) return fail(c, ConvertCorrupt);
        if(type == CHUNK('I', 'D', 'A', 'T')) {
            c->chunk_left = size;
            break;
        }
        uint32_t used = 0;
        if(type == CHUNK('P', 'L', 'T', 'E'))
            for(; used < size && used < 768; used++)
                c->palette[used / 3][used % 3] = get8(c);
        if(type == CHUNK('t', 'R', 'N', 'S') && c->color == 3)
            for(; used < size && used < 256; used++)
                c->palette_alpha[used] = get8(c);
        skip(c, size - used);
        skip(c, 4);
    }

    int cmf = get_bits(c, 8), flags = get_bits(c, 8);
    if((cmf & 15) != 8 || cmf >> 4 > 7 || (flags & 32) || (cmf << 8 | flags) % 31)
        return fail(c, ConvertCorrupt);
    c->window_size = 1u << ((cmf >> 4) + 8);
    if(!(c->window = alloc(c, c->window_size))) return false;
    if(!(c->line = alloc(c, c->line_size))) return false;
    memset(c->line, 0, c->line_size);
    c->filter = -1;

    bool last = false;
    while(!last && c->in_y < c->in_h) {
        last = get_bits(c, 1);
        int type = get_bits(c, 2);
        if(type == 0) {
            if(!inflate_stored(c)) return false;
            continue;
        }
        if(type == 1)
            fixed_tables(c);
        else if(type == 3 || !dynamic_tables(c))
            return fail(c, ConvertCorrupt);
        if(!inflate_codes(c)) return false;
    }
    if(!png_unfilter(c, c->window, c->window_pos)) return false;
    return c->in_y == c->in_h || fail(c, ConvertCorrupt);
}

/* ---- JPEG ---- */

static unsigned char jpeg_read(unsigned char* buf, unsigned char size, unsigned char* got, void* ctx) {
    Conv* c = ctx;
    unsigned char n = 0;
    while(n < size) {
        uint8_t v = get8(c);
        if(c->eof) break;
        buf[n++] = v;
    }
    *got = n;
    if(!n) c->overrun++; /* picojpeg used all the data and wants more */
    return 0;
}

static bool jpeg_open(Conv* c, pjpeg_image_info_t* info, bool reduce) {
    if(!seek(c, 0)) return false;
    int error = pjpeg_decode_init(info, jpeg_read, c, reduce);
    if(error == PJPG_UNSUPPORTED_MODE) return fail(c, ConvertProgressive);
    if(error == PJPG_BAD_WIDTH || error == PJPG_BAD_HEIGHT) return fail(c, ConvertTooBig);
    if(error) return fail(c, ConvertUnsupported);
    c->src_w = info->m_width;
    c->src_h = info->m_height;
    return true;
}

static bool jpeg_decode(Conv* c, const pjpeg_image_info_t* info, bool reduce) {
    /* one row of blocks, already scaled horizontally */
    int unit = reduce ? 1 : 8;
    int block_w = info->m_MCUWidth / 8 * unit, block_h = info->m_MCUHeight / 8 * unit;
    size_t row_values = c->mid_w * 3;
    uint16_t* strip = alloc(c, block_h * row_values * sizeof(uint16_t));
    if(!strip) return false;
    for(int my = 0; my < info->m_MCUSPerCol && c->in_y < c->in_h; my++) {
        memset(strip, 0, block_h * row_values * sizeof(uint16_t));
        for(int mx = 0; mx < info->m_MCUSPerRow; mx++) {
            if(pjpeg_decode_mcu()) {
                fail(c, ConvertCorrupt);
                goto end;
            }
            for(int x = 0; x < block_w; x++) {
                int column = mx * block_w + x - c->in_x;
                if(column < 0 || column >= c->in_w) continue;
                uint16_t* s = strip + mid_column(c, column) * 3;
                for(int y = 0; y < block_h; y++, s += row_values) {
                    int i = y / unit * 128 + x / unit * 64 + y % unit * 8 + x % unit;
                    s[0] += info->m_pMCUBufR[i];
                    s[1] += info->m_comps == 1 ? info->m_pMCUBufR[i] : info->m_pMCUBufG[i];
                    s[2] += info->m_comps == 1 ? info->m_pMCUBufR[i] : info->m_pMCUBufB[i];
                }
            }
        }
        /* picojpeg does not report the end of the file */
        if(c->overrun && my < info->m_MCUSPerCol - 1) {
            fail(c, ConvertCorrupt);
            goto end;
        }
        for(int y = 0; y < block_h && c->in_y < c->in_h; y++) {
            for(size_t i = 0; i < row_values && row_used(c); i++)
                c->sums[i] += strip[y * row_values + i];
            if(!end_row(c)) goto end;
        }
    }
end:
    free(strip);
    return c->result == ConvertOk;
}

/* ---- entry points ---- */

static bool open_image(Conv* c, pjpeg_image_info_t* info) {
    if(!seek(c, 0)) return false;
    int a = get8(c), b = get8(c);
    bool ok;
    if(a == 'B' && b == 'M') {
        c->format = FormatBmp;
        ok = bmp_header(c);
    } else if(a == 0x89 && b == 'P') {
        c->format = FormatPng;
        ok = png_header(c);
    } else if(a == 0xFF && b == 0xD8) {
        c->format = FormatJpeg;
        ok = jpeg_open(c, info, false);
    } else {
        return fail(c, ConvertUnsupported);
    }
    if(!ok) return false;
    if(c->eof && c->format != FormatJpeg) return fail(c, ConvertCorrupt);
    if(c->src_w < 1 || c->src_h < 1) return fail(c, ConvertCorrupt);
    if(c->src_w > MAX_SIZE || c->src_h > MAX_SIZE) return fail(c, ConvertTooBig);
    return true;
}

static ConvertResult run(const ConvertIo* io, int width, int height, bool crop, bool check_only) {
    Conv* c = io->alloc(sizeof(Conv));
    if(!c) return ConvertNoMemory;
    memset(c, 0, sizeof(*c));
    c->io = io;
    pjpeg_image_info_t info;
    if(open_image(c, &info) && !check_only) {
        fit(c, width, height, crop);
        int frame_w = c->src_w, frame_h = c->src_h;
        /* big photos: decoding one pixel per 8x8 block is enough, and much faster */
        bool reduce = c->format == FormatJpeg && c->in_w >= 8 * c->pic_w &&
                      c->in_h >= 8 * c->pic_h;
        if(reduce) {
            frame_w = (frame_w + 7) / 8;
            frame_h = (frame_h + 7) / 8;
            c->in_w = (c->in_w + 7) / 8;
            c->in_h = (c->in_h + 7) / 8;
        }
        if((!reduce || jpeg_open(c, &info, true)) && scaler_start(c, frame_w, frame_h)) {
            bool ok = c->format == FormatBmp ? bmp_decode(c) :
                      c->format == FormatPng ? png_decode(c) :
                                               jpeg_decode(c, &info, reduce);
            if(ok) scaler_finish(c);
        }
    }
    ConvertResult result = c->result;
    free(c->sums);
    free(c->out);
    free(c->window);
    free(c->line);
    free(c);
    return result;
}

ConvertResult convert_check(const ConvertIo* io) {
    return run(io, 0, 0, false, true);
}

ConvertResult convert_image(const ConvertIo* io, int width, int height, bool crop) {
    return run(io, width, height, crop, false);
}
