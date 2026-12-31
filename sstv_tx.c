/* header noise with newer GCC */
#pragma GCC diagnostic ignored "-Wstrict-aliasing"
#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <dialogs/dialogs.h>
#include <storage/storage.h>
#include <lib/subghz/devices/cc1101_configs.h>
#include <lib/drivers/cc1101_regs.h>
#include <stdio.h>
#include <string.h>
#include "sstv.h"

#define QUEUE_LEN 1024

enum { RowImage, RowMode, RowFreq, RowPower, RowSend, RowCount };

static const uint32_t freqs[] = {433400000, 434000000, 434500000};
/* CC1101 PATABLE values for 433 MHz */
static const uint8_t pa_values[] = {0x12, 0x0E, 0x34};
static const char* const pa_names[] = {"-30 dBm", "-20 dBm", "-10 dBm"};

typedef struct {
    FuriMessageQueue* input;
    FuriStreamBuffer* stream;
    FuriString* path; /* empty: built-in test card */
    File* file;
    uint32_t data_offset;
    int bytes_pp;
    int height; /* of the BMP */
    bool bottom_up;
    uint8_t raw[SSTV_W * 4];
    Sstv sstv;
    int row, mode, freq, power;
    bool sending;
    volatile bool done;
    const char* message;
} App;

static void draw(Canvas* canvas, void* ctx) {
    App* app = ctx;
    char line[48];
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 8, "SSTV TX 1.3");
    canvas_set_font(canvas, FontSecondary);
    const SstvMode* mode = &sstv_modes[app->mode];
    if(app->sending) {
        snprintf(line, sizeof(line), "%s, %u s", mode->name, mode->seconds);
        canvas_draw_str(canvas, 2, 20, line);
        snprintf(line, sizeof(line), "Emission... ligne %d/%u", app->sstv.line, mode->height);
        canvas_draw_str(canvas, 2, 31, line);
        canvas_draw_frame(canvas, 2, 36, 124, 8);
        canvas_draw_box(canvas, 4, 38, app->sstv.line * 120 / mode->height, 4);
        canvas_draw_str(canvas, 2, 60, "Retour : arreter");
        return;
    }
    const char* name = "mire de test";
    if(!furi_string_empty(app->path)) {
        const char* full = furi_string_get_cstr(app->path);
        const char* slash = strrchr(full, '/');
        name = slash ? slash + 1 : full;
    }
    for(int i = 0; i < RowCount; i++) {
        int y = 18 + i * 9;
        if(i == RowImage)
            snprintf(line, sizeof(line), "Image: %.18s", name);
        else if(i == RowMode)
            snprintf(line, sizeof(line), "Mode: < %s > %u s", mode->name, mode->seconds);
        else if(i == RowFreq)
            snprintf(
                line,
                sizeof(line),
                "Freq: < %lu.%03lu >",
                freqs[app->freq] / 1000000,
                freqs[app->freq] / 1000 % 1000);
        else if(i == RowPower)
            snprintf(line, sizeof(line), "Puissance: < %s >", pa_names[app->power]);
        else
            snprintf(line, sizeof(line), "[ EMETTRE ]");
        if(app->row == i) canvas_draw_str(canvas, 2, y, ">");
        canvas_draw_str(canvas, 10, y, line);
    }
    if(app->message) canvas_draw_str(canvas, 2, 63, app->message);
}

static void on_input(InputEvent* event, void* ctx) {
    App* app = ctx;
    furi_message_queue_put(app->input, event, 0);
}

static uint32_t le32(const uint8_t* p) {
    return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool open_bmp(App* app) {
    uint8_t h[54];
    if(!storage_file_open(
           app->file, furi_string_get_cstr(app->path), FSAM_READ, FSOM_OPEN_EXISTING))
        return false;
    if(storage_file_read(app->file, h, sizeof(h)) != sizeof(h)) return false;
    int32_t width = le32(h + 18), height = le32(h + 22);
    int bpp = h[28];
    uint32_t compression = le32(h + 30);
    app->data_offset = le32(h + 10);
    app->bytes_pp = bpp / 8;
    app->bottom_up = height > 0;
    app->height = height > 0 ? height : -height;
    return h[0] == 'B' && h[1] == 'M' && width == SSTV_W &&
           (app->height == 240 || app->height == 256) &&
           ((bpp == 24 && compression == 0) ||
            (bpp == 32 && (compression == 0 || compression == 3)));
}

static bool read_row(void* ctx, int y, uint8_t* rgb) {
    App* app = ctx;
    if(furi_string_empty(app->path)) {
        /* colour bars, grey ramp, then a checkerboard */
        static const uint8_t bars[8][3] = {
            {255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
            {255, 0, 255},   {255, 0, 0},   {0, 0, 255},   {0, 0, 0}};
        for(int x = 0; x < SSTV_W; x++) {
            uint8_t* p = &rgb[x * 3];
            if(y < 160) {
                memcpy(p, bars[x / 40], 3);
            } else {
                uint8_t v = y < 200 ? x * 255 / (SSTV_W - 1) : ((x / 20 + y / 20) & 1) * 255;
                p[0] = p[1] = p[2] = v;
            }
        }
        return true;
    }
    /* centre the picture: black bands, or cropping, when the heights differ */
    y += (app->height - sstv_modes[app->mode].height) / 2;
    if(y < 0 || y >= app->height) {
        memset(rgb, 0, SSTV_W * 3);
        return true;
    }
    size_t stride = SSTV_W * app->bytes_pp;
    int file_row = app->bottom_up ? app->height - 1 - y : y;
    if(!storage_file_seek(app->file, app->data_offset + file_row * stride, true)) return false;
    if(storage_file_read(app->file, app->raw, stride) != stride) return false;
    for(int x = 0; x < SSTV_W; x++) {
        const uint8_t* p = &app->raw[x * app->bytes_pp];
        rgb[x * 3] = p[2];
        rgb[x * 3 + 1] = p[1];
        rgb[x * 3 + 2] = p[0];
    }
    return true;
}

/* Interrupt context: only touches the stream buffer. */
static LevelDuration tx_yield(void* ctx) {
    App* app = ctx;
    LevelDuration ld;
    if(furi_stream_buffer_bytes_available(app->stream) >= sizeof(ld)) {
        furi_stream_buffer_receive(app->stream, &ld, sizeof(ld), 0);
        return ld;
    }
    return app->done ? level_duration_reset() : level_duration_wait();
}

/* Queue pulses until the buffer is full or the picture ends. */
static void fill(App* app, bool* level) {
    while(!app->done &&
          furi_stream_buffer_spaces_available(app->stream) >= sizeof(LevelDuration)) {
        uint32_t us = sstv_next(&app->sstv);
        if(!us) {
            app->done = true;
            break;
        }
        *level = !*level;
        LevelDuration ld = level_duration_make(*level, us);
        furi_stream_buffer_send(app->stream, &ld, sizeof(ld), 0);
    }
}

static void transmit(App* app, ViewPort* view_port) {
    app->message = NULL;
    if(!furi_hal_region_is_frequency_allowed(freqs[app->freq])) {
        app->message = "Frequence bloquee (region)";
        return;
    }
    if(!furi_string_empty(app->path) && !open_bmp(app)) {
        app->message = "BMP 320x240 ou 256 requis";
        storage_file_close(app->file);
        return;
    }

    /* 2-FSK, 2.38 kHz deviation, with our own output power */
    uint8_t preset[128];
    const uint8_t* src = subghz_device_cc1101_preset_2fsk_dev2_38khz_async_regs;
    size_t n = 0;
    while(src[n])
        n += 2;
    furi_check(n + 10 <= sizeof(preset));
    memset(preset, 0, sizeof(preset));
    memcpy(preset, src, n);
    preset[n + 2] = pa_values[app->power];
    /* The pin is sampled at 8x the data rate: raise 4.8 to 153 kBaud (26 us -> 0.8 us) */
    for(size_t i = 0; i < n; i += 2) {
        if(preset[i] == CC1101_MDMCFG4) preset[i + 1] = (preset[i + 1] & 0xF0) | 0x0C;
    }

    sstv_init(&app->sstv, &sstv_modes[app->mode], read_row, app);
    furi_stream_buffer_reset(app->stream);
    app->done = false;
    app->sending = true;
    bool level = false;
    fill(app, &level);

    furi_hal_power_suppress_charge_enter();
    furi_hal_subghz_reset();
    furi_hal_subghz_load_custom_preset(preset);
    furi_hal_subghz_set_frequency_and_path(freqs[app->freq]);

    if(!app->sstv.error && furi_hal_subghz_start_async_tx(tx_yield, app)) {
        furi_hal_light_set(LightRed, 255);
        uint32_t last_draw = 0;
        InputEvent event;
        while(!furi_hal_subghz_is_async_tx_complete()) {
            fill(app, &level);
            if(furi_message_queue_get(app->input, &event, 10) == FuriStatusOk &&
               event.key == InputKeyBack && event.type == InputTypeShort) {
                app->message = "Emission annulee";
                break;
            }
            if(furi_get_tick() - last_draw > furi_ms_to_ticks(500)) {
                last_draw = furi_get_tick();
                view_port_update(view_port);
            }
        }
        furi_hal_subghz_stop_async_tx();
        furi_hal_light_set(LightRed, 0);
        if(!app->message) app->message = app->sstv.error ? "Erreur de lecture" : "Image envoyee";
    } else {
        app->message = app->sstv.error ? "Erreur de lecture" : "Emission refusee";
    }

    furi_hal_subghz_sleep();
    furi_hal_power_suppress_charge_exit();
    storage_file_close(app->file);
    app->sending = false;
}

int32_t sstv_tx_app(void* p) {
    UNUSED(p);
    App* app = malloc(sizeof(App));
    memset(app, 0, sizeof(App));
    app->input = furi_message_queue_alloc(8, sizeof(InputEvent));
    app->stream =
        furi_stream_buffer_alloc(QUEUE_LEN * sizeof(LevelDuration), sizeof(LevelDuration));
    app->path = furi_string_alloc();
    Storage* storage = furi_record_open(RECORD_STORAGE);
    app->file = storage_file_alloc(storage);
    DialogsApp* dialogs = furi_record_open(RECORD_DIALOGS);
    Gui* gui = furi_record_open(RECORD_GUI);
    ViewPort* view_port = view_port_alloc();
    view_port_draw_callback_set(view_port, draw, app);
    view_port_input_callback_set(view_port, on_input, app);
    gui_add_view_port(gui, view_port, GuiLayerFullscreen);

    InputEvent event;
    while(true) {
        if(furi_message_queue_get(app->input, &event, FuriWaitForever) != FuriStatusOk) continue;
        if(event.type != InputTypeShort) continue;
        if(event.key == InputKeyBack) break;
        if(event.key == InputKeyUp) app->row = (app->row + RowCount - 1) % RowCount;
        if(event.key == InputKeyDown) app->row = (app->row + 1) % RowCount;
        if(event.key == InputKeyLeft || event.key == InputKeyRight) {
            bool right = event.key == InputKeyRight;
            int d = right ? 1 : 2;
            if(app->row == RowImage) furi_string_reset(app->path); /* back to test card */
            if(app->row == RowMode)
                app->mode = (app->mode + (right ? 1 : SSTV_MODE_COUNT - 1)) % SSTV_MODE_COUNT;
            if(app->row == RowFreq) app->freq = (app->freq + d) % 3;
            if(app->row == RowPower) app->power = (app->power + d) % 3;
        }
        if(event.key == InputKeyOk) {
            if(app->row == RowImage) {
                DialogsFileBrowserOptions options;
                dialog_file_browser_set_basic_options(&options, ".bmp", NULL);
                options.base_path = STORAGE_EXT_PATH_PREFIX;
                FuriString* picked = furi_string_alloc_set(STORAGE_EXT_PATH_PREFIX);
                if(dialog_file_browser_show(dialogs, picked, picked, &options))
                    furi_string_set(app->path, picked);
                furi_string_free(picked);
            } else if(app->row == RowSend) {
                view_port_update(view_port);
                transmit(app, view_port);
                furi_message_queue_reset(app->input);
            }
        }
        view_port_update(view_port);
    }

    gui_remove_view_port(gui, view_port);
    view_port_free(view_port);
    furi_record_close(RECORD_GUI);
    furi_record_close(RECORD_DIALOGS);
    storage_file_free(app->file);
    furi_record_close(RECORD_STORAGE);
    furi_string_free(app->path);
    furi_stream_buffer_free(app->stream);
    furi_message_queue_free(app->input);
    free(app);
    return 0;
}
