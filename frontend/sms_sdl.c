// Minimal SDL3 frontend for the all-Elisa TotalSMS core.
//
// Deliberately tiny (no rewind/mgb/zip support like the upstream frontend):
// window + texture + keyboard + audio stream. Compiled against the
// bitfield-WIDENED headers (zig_src_patched/core) — the ABI the Elisa core
// implements. Entry point is frontend_main(), called from src/play.elisa's
// Elisa main (the Elisa entry owns the real main symbol).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <crt_externs.h> // _NSGetArgc/_NSGetArgv (macOS)
#include <SDL3/SDL.h>
#include "sms.h"

enum { SCALE = 3, AUDIO_FREQ = 48000, SAMPLE_COUNT = 4096 };

static struct SMS_Core sms;
static uint32_t fb[2][SMS_SCREEN_HEIGHT * SMS_SCREEN_WIDTH];
static int fb_index;
static int frame_ready;
static int16_t sample_data[SAMPLE_COUNT];
static SDL_AudioStream* audio_stream;

static uint32_t colour_cb(void* user, uint8_t r, uint8_t g, uint8_t b) {
    (void)user;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b; // XRGB8888
}

static void vblank_cb(void* user, uint32_t overscan_colour) {
    (void)user; (void)overscan_colour;
    frame_ready = 1;
    fb_index ^= 1;
    SMS_set_pixels(&sms, fb[fb_index], SMS_SCREEN_WIDTH, 32);
}

static void apu_cb(void* user, int16_t* samples, uint32_t size) {
    (void)user;
    if (audio_stream) {
        SDL_PutAudioStreamData(audio_stream, samples, size * sizeof(*samples));
    }
}

static const struct { SDL_Scancode sc; enum SMS_Button btn; } KEY_MAP[] = {
    { SDL_SCANCODE_UP,     SMS_Button_JOY1_UP },
    { SDL_SCANCODE_DOWN,   SMS_Button_JOY1_DOWN },
    { SDL_SCANCODE_LEFT,   SMS_Button_JOY1_LEFT },
    { SDL_SCANCODE_RIGHT,  SMS_Button_JOY1_RIGHT },
    { SDL_SCANCODE_Z,      SMS_Button_JOY1_A },
    { SDL_SCANCODE_X,      SMS_Button_JOY1_B },
    { SDL_SCANCODE_RETURN, SMS_Button_PAUSE },
    { SDL_SCANCODE_R,      SMS_Button_RESET },
};

int frontend_main(void) {
    int argc = *_NSGetArgc();
    char** argv = *_NSGetArgv();
    if (argc < 2) {
        fprintf(stderr, "usage: %s <rom.sms>\n", argv[0]);
        return 2;
    }

    FILE* f = fopen(argv[1], "rb");
    if (!f) { fprintf(stderr, "cannot open rom: %s\n", argv[1]); return 2; }
    static uint8_t rom[1024 * 1024];
    size_t rom_size = fread(rom, 1, sizeof(rom), f);
    fclose(f);

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    SDL_Window* window = SDL_CreateWindow("TotalSMS (Elisa core)",
        SMS_SCREEN_WIDTH * SCALE, SMS_SCREEN_HEIGHT * SCALE, SDL_WINDOW_RESIZABLE);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, NULL);
    SDL_SetRenderVSync(renderer, 1);
    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XRGB8888,
        SDL_TEXTUREACCESS_STREAMING, SMS_SCREEN_WIDTH, SMS_SCREEN_HEIGHT);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);

    const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, AUDIO_FREQ };
    audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
        &spec, NULL, NULL);
    if (audio_stream) SDL_ResumeAudioStreamDevice(audio_stream);

    memset(&sms, 0, sizeof(sms));
    SMS_init(&sms);
    SMS_set_colour_callback(&sms, colour_cb);
    SMS_set_vblank_callback(&sms, vblank_cb);
    if (audio_stream) {
        SMS_set_apu_callback(&sms, apu_cb, sample_data, SAMPLE_COUNT, AUDIO_FREQ);
    }
    SMS_set_pixels(&sms, fb[fb_index], SMS_SCREEN_WIDTH, 32);
    if (!SMS_loadrom(&sms, rom, rom_size)) {
        fprintf(stderr, "loadrom failed\n");
        return 1;
    }

    for (;;) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            if (ev.type == SDL_EVENT_QUIT) goto done;
            if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP) {
                if (ev.key.scancode == SDL_SCANCODE_ESCAPE) goto done;
                for (size_t i = 0; i < SDL_arraysize(KEY_MAP); i++) {
                    if (ev.key.scancode == KEY_MAP[i].sc) {
                        SMS_set_buttons(&sms, KEY_MAP[i].btn,
                            ev.type == SDL_EVENT_KEY_DOWN);
                    }
                }
            }
        }

        SMS_run(&sms, SMS_cycles_per_frame(&sms));

        if (frame_ready) {
            frame_ready = 0;
            SDL_UpdateTexture(texture, NULL, fb[fb_index ^ 1],
                SMS_SCREEN_WIDTH * sizeof(uint32_t));
        }
        SDL_RenderClear(renderer);
        SDL_RenderTexture(renderer, texture, NULL, NULL);
        SDL_RenderPresent(renderer);
    }

done:
    SDL_Quit();
    return 0;
}
