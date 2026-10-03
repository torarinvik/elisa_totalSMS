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

// SAMPLE_COUNT small so the core hands us audio in fine-grained chunks; the
// stream is primed with ~100ms of silence so playback never underruns.
enum { SCALE = 3, AUDIO_FREQ = 48000, SAMPLE_COUNT = 1024, AUDIO_PRIME_MS = 100 };

static struct SMS_Core sms;
static uint32_t fb[2][SMS_SCREEN_HEIGHT * SMS_SCREEN_WIDTH];
static int fb_index;
static int frame_ready;
static int16_t sample_data[SAMPLE_COUNT];
static SDL_AudioStream* audio_stream;

static uint32_t colour_cb(void* user, uint8_t r, uint8_t g, uint8_t b) {
    (void)user;
    // The core hands over raw palette channels: 2-bit (0-3) on SMS, 4-bit
    // (0-15) on Game Gear. Expand to 8-bit before packing.
    if (SMS_is_system_type_gg(&sms)) {
        r *= 17; g *= 17; b *= 17;
    } else {
        r *= 85; g *= 85; b *= 85;
    }
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static void vblank_cb(void* user, uint32_t overscan_colour) {
    (void)user; (void)overscan_colour;
    frame_ready = 1;
    fb_index ^= 1;
    SMS_set_pixels(&sms, fb[fb_index], SMS_SCREEN_WIDTH, 32);
}

static uint64_t audio_bytes_pushed;

static void apu_cb(void* user, int16_t* samples, uint32_t size) {
    (void)user;
    if (audio_stream) {
        SDL_PutAudioStreamData(audio_stream, samples, size * sizeof(*samples));
        audio_bytes_pushed += size * sizeof(*samples);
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
    if (!window) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return 1; }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, NULL);
    if (!renderer) { fprintf(stderr, "SDL_CreateRenderer: %s\n", SDL_GetError()); return 1; }
    // No vsync: RenderPresent must not block the loop (audio queue paces it);
    // a blocking present stalls emulation into bursts (jerky video, bursty
    // audio refill).
    SDL_SetRenderVSync(renderer, 0);
    SDL_Texture* texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_XRGB8888,
        SDL_TEXTUREACCESS_STREAMING, SMS_SCREEN_WIDTH, SMS_SCREEN_HEIGHT);
    if (!texture) { fprintf(stderr, "SDL_CreateTexture: %s\n", SDL_GetError()); return 1; }
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
    SDL_RaiseWindow(window);

    const SDL_AudioSpec spec = { SDL_AUDIO_S16, 2, AUDIO_FREQ };
    audio_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
        &spec, NULL, NULL);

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

    // Prime the audio stream just before emulation starts (priming any
    // earlier gets consumed during rom load) and only then start playback.
    if (audio_stream) {
        static const int16_t silence[AUDIO_FREQ / 1000 * 2 * AUDIO_PRIME_MS];
        SDL_PutAudioStreamData(audio_stream, silence, sizeof(silence));
        SDL_ResumeAudioStreamDevice(audio_stream);
    }

    // Pace emulation off the AUDIO clock: keep the stream queue topped up to
    // a target level. A timer-paced loop drifts against the audio device
    // (SDL_Delay oversleeps), draining the queue into chronic underrun
    // (crackle). Audio-driven pacing locks emu speed to playback exactly.
    const int audio_target = AUDIO_FREQ * 2 * sizeof(int16_t) * 80 / 1000; // 80ms
    const Uint64 frame_ns = 1000000000ull / 60;
    Uint64 next_frame = SDL_GetTicksNS();

    const char* quit_after_env = getenv("SMS_QUIT_AFTER");
    long quit_after = quit_after_env ? atol(quit_after_env) : 0;
    long loops = 0, frames_seen = 0;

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

        if (audio_stream) {
            // run frames until the audio queue is back at target (usually 1)
            int guard = 4;
            while (guard-- && SDL_GetAudioStreamQueued(audio_stream) < audio_target) {
                SMS_run(&sms, SMS_cycles_per_frame(&sms));
            }
        } else {
            SMS_run(&sms, SMS_cycles_per_frame(&sms));
        }

        if (frame_ready) {
            frame_ready = 0;
            frames_seen++;
            if (!SDL_UpdateTexture(texture, NULL, fb[fb_index ^ 1],
                    SMS_SCREEN_WIDTH * sizeof(uint32_t))) {
                fprintf(stderr, "SDL_UpdateTexture: %s\n", SDL_GetError());
            }
        }
        loops++;
        if (quit_after && loops >= quit_after) {
            int nonzero = 0;
            const uint32_t* px = fb[fb_index ^ 1];
            for (int i = 0; i < SMS_SCREEN_WIDTH * SMS_SCREEN_HEIGHT; i++)
                nonzero += px[i] != 0;
            fprintf(stderr, "debug: loops=%ld frames_seen=%ld nonzero=%d renderer=%s queued_audio=%d pushed=%llu bytes (%.0f B/s expected 192000)\n",
                loops, frames_seen, nonzero, SDL_GetRendererName(renderer),
                audio_stream ? SDL_GetAudioStreamQueued(audio_stream) : -1,
                (unsigned long long)audio_bytes_pushed,
                (double)audio_bytes_pushed / (loops / 60.0));
            goto done;
        }
        SDL_RenderClear(renderer);
        SDL_RenderTexture(renderer, texture, NULL, NULL);
        SDL_RenderPresent(renderer);

        if (audio_stream) {
            SDL_DelayNS(2000000); // 2ms; the audio queue does the real pacing
        } else {
            next_frame += frame_ns;
            const Uint64 now = SDL_GetTicksNS();
            if (next_frame > now) {
                SDL_DelayNS(next_frame - now);
            } else if (now - next_frame > frame_ns * 4) {
                next_frame = now; // fell behind badly; resync
            }
        }
    }

done:
    SDL_Quit();
    return 0;
}
