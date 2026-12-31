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

/* Presets in kHz, in increasing order. Any other frequency can be typed in. */
static const uint32_t freqs[] = {433400, 434000, 434500};
#define FREQ_COUNT ((int)(sizeof(freqs) / sizeof(freqs[0])))
#define FREQ_DIGITS 6 /* kHz */

/* CC1101 PATABLE values: 300-464 MHz, then 779-928 MHz */
static const uint8_t pa_values[2][3] = {{0x12, 0x0E, 0x34}, {0x03, 0x17, 0x26}};
static const char* const pa_names[] = {"-30 dBm", "-20 dBm", "-10 dBm"};

typedef struct {
    FuriMessageQueue* input;
    FuriStreamBuffer* stream;
    FuriString* path; /* empty: built-in test card */
    File* file;
    uint32_t data_offset;
    int bytes_pp;
    int width, height; /* of the BMP */
    bool bottom_up;
    uint8_t raw[SSTV_MAX_W * 4];
    Sstv sstv;
    int row, mode, power;
    uint32_t khz;
    bool editing;
    uint32_t edit_khz;
    int edit_digit; /* 0 = hundreds of MHz */
    bool sending;
    volatile bool done;
    const char* message;
} App;

/* NULL when the firmware lets us transmit there, else the reason. */
static const char* freq_error(uint32_t khz) {
    if(!furi_hal_subghz_is_frequency_valid(khz * 1000)) return "Hors limites du Flipper";
    if(!furi_hal_region_is_frequency_allowed(khz * 1000)) return "Bloquee par le firmware";
    return NULL;
}

static void draw_freq_editor(Canvas* canvas, App* app) {
    char digit[2] = {0};
    uint32_t khz = app->edit_khz;
    canvas_draw_str(canvas, 2, 8, "Frequence (MHz)");
    canvas_set_font(canvas, FontBigNumbers);
    for(int i = FREQ_DIGITS - 1; i >= 0; i--, khz /= 10) {
        int x = 20 + i * 13 + (i > 2 ? 8 : 0);
        digit[0] = '0' + khz % 10;
        canvas_draw_str(canvas, x, 29, digit);
        if(i == app->edit_digit) canvas_draw_box(canvas, x, 32, 11, 2);
    }
    canvas_draw_box(canvas, 60, 27, 2, 2); /* decimal point */
    canvas_set_font(canvas, FontSecondary);
    const char* error = freq_error(app->edit_khz);
    canvas_draw_str(canvas, 2, 44, error ? error : "Emission possible");
    canvas_draw_str(canvas, 2, 54, "Haut/Bas : chiffre");
    canvas_draw_str(canvas, 2, 63, "OK : valider");
}

static void draw(Canvas* canvas, void* ctx) {
    App* app = ctx;
    char line[48];
    canvas_set_font(canvas, FontPrimary);
    if(app->editing) {
        draw_freq_editor(canvas, app);
        return;
    }
    canvas_draw_str(canvas, 2, 8, "SSTV TX 1.5");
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
                app->khz / 1000,
                app->khz % 1000);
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
    app->width = width;
    return h[0] == 'B' && h[1] == 'M' &&
           ((width == 320 && (app->height == 240 || app->height == 256)) ||
            (width == 640 && (app->height == 480 || app->height == 496))) &&
           ((bpp == 24 && compression == 0) ||
            (bpp == 32 && (compression == 0 || compression == 3)));
}

static bool read_file_row(App* app, int y) {
    size_t stride = app->width * app->bytes_pp;
    int file_row = app->bottom_up ? app->height - 1 - y : y;
    return storage_file_seek(app->file, app->data_offset + file_row * stride, true) &&
           storage_file_read(app->file, app->raw, stride) == stride;
}

static void test_card_row(int width, int y, uint8_t* rgb) {
    /* colour bars, grey ramp, then a checkerboard */
    static const uint8_t bars[8][3] = {
        {255, 255, 255}, {255, 255, 0}, {0, 255, 255}, {0, 255, 0},
        {255, 0, 255},   {255, 0, 0},   {0, 0, 255},   {0, 0, 0}};
    int scale = width / 320;
    y /= scale;
    for(int x = 0; x < width; x++) {
        uint8_t* p = &rgb[x * 3];
        if(y < 160) {
            memcpy(p, bars[x * 8 / width], 3);
        } else {
            uint8_t v = y < 200 ? x * 255 / (width - 1) :
                                  ((x / scale / 20 + y / 20) & 1) * 255;
            p[0] = p[1] = p[2] = v;
        }
    }
}

static bool read_row(void* ctx, int y, uint8_t* rgb) {
    App* app = ctx;
    const SstvMode* mode = &sstv_modes[app->mode];
    int width = mode->width;
    if(furi_string_empty(app->path)) {
        test_card_row(width, y, rgb);
        return true;
    }
    bool enlarge = app->width < width, reduce = app->width > width;
    int height = enlarge ? app->height * 2 : reduce ? app->height / 2 : app->height;
    /* centre the picture: black bands, or cropping, when the heights differ */
    y += (height - mode->height) / 2;
    if(y < 0 || y >= height) {
        memset(rgb, 0, width * 3);
        return true;
    }
    if(!read_file_row(app, enlarge ? y / 2 : reduce ? y * 2 : y)) return false;
    int bpp = app->bytes_pp;
    for(int x = 0; x < width; x++) {
        const uint8_t* p = &app->raw[(enlarge ? x / 2 : reduce ? x * 2 : x) * bpp];
        for(int c = 0; c < 3; c++) /* the file is in BGR order */
            rgb[x * 3 + c] = reduce ? (p[2 - c] + p[2 - c + bpp]) / 2 : p[2 - c];
    }
    if(reduce) { /* average with the second row */
        if(!read_file_row(app, y * 2 + 1)) return false;
        for(int x = 0; x < width; x++) {
            const uint8_t* p = &app->raw[x * 2 * bpp];
            for(int c = 0; c < 3; c++)
                rgb[x * 3 + c] = (rgb[x * 3 + c] + (p[2 - c] + p[2 - c + bpp]) / 2) / 2;
        }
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
    app->message = freq_error(app->khz);
    if(app->message) {
        return;
    }
    if(!furi_string_empty(app->path) && !open_bmp(app)) {
        app->message = "BMP 320x240 ou 640x480";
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
    preset[n + 2] = pa_values[app->khz > 600000][app->power];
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
    furi_hal_subghz_set_frequency_and_path(app->khz * 1000);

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

/* Next preset above or below the current frequency, wrapping around. */
static uint32_t next_preset(uint32_t khz, bool up) {
    if(up) {
        for(int i = 0; i < FREQ_COUNT; i++)
            if(freqs[i] > khz) return freqs[i];
        return freqs[0];
    }
    for(int i = FREQ_COUNT - 1; i >= 0; i--)
        if(freqs[i] < khz) return freqs[i];
    return freqs[FREQ_COUNT - 1];
}

static void edit_freq(App* app, InputKey key) {
    uint32_t unit = 1;
    for(int i = app->edit_digit; i < FREQ_DIGITS - 1; i++)
        unit *= 10;
    uint32_t digit = app->edit_khz / unit % 10;
    if(key == InputKeyUp) app->edit_khz += digit == 9 ? -9 * unit : unit;
    if(key == InputKeyDown) app->edit_khz -= digit == 0 ? -9 * unit : unit;
    if(key == InputKeyLeft) app->edit_digit = (app->edit_digit + FREQ_DIGITS - 1) % FREQ_DIGITS;
    if(key == InputKeyRight) app->edit_digit = (app->edit_digit + 1) % FREQ_DIGITS;
    if(key == InputKeyBack) app->editing = false;
    /* the reason is already on screen when the frequency is refused */
    if(key == InputKeyOk && !freq_error(app->edit_khz)) {
        app->khz = app->edit_khz;
        app->message = NULL;
        app->editing = false;
    }
}

int32_t sstv_tx_app(void* p) {
    UNUSED(p);
    App* app = malloc(sizeof(App));
    memset(app, 0, sizeof(App));
    app->khz = freqs[0];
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
        if(app->editing && event.type == InputTypeRepeat &&
           (event.key == InputKeyUp || event.key == InputKeyDown))
            event.type = InputTypeShort;
        if(event.type != InputTypeShort) continue;
        if(app->editing) {
            edit_freq(app, event.key);
            view_port_update(view_port);
            continue;
        }
        if(event.key == InputKeyBack) break;
        if(event.key == InputKeyUp) app->row = (app->row + RowCount - 1) % RowCount;
        if(event.key == InputKeyDown) app->row = (app->row + 1) % RowCount;
        if(event.key == InputKeyLeft || event.key == InputKeyRight) {
            bool right = event.key == InputKeyRight;
            int d = right ? 1 : 2;
            if(app->row == RowImage) furi_string_reset(app->path); /* back to test card */
            if(app->row == RowMode)
                app->mode = (app->mode + (right ? 1 : SSTV_MODE_COUNT - 1)) % SSTV_MODE_COUNT;
            if(app->row == RowFreq) app->khz = next_preset(app->khz, right);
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
            } else if(app->row == RowFreq) {
                app->edit_khz = app->khz;
                app->editing = true;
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
