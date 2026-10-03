// TEMPORARY headless probe compiled through the same elc pipeline as the SDL
// frontend: counts vblanks, hashes the framebuffer and audio stream.
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <crt_externs.h>
#include <time.h>
#include "sms.h"

static struct SMS_Core sms;
static uint32_t fb[2][192 * 256];
static int fb_index;
static int vblank_count;
static int16_t sample_data[4096];
static uint64_t audio_hash = 0xcbf29ce484222325ULL;
static uint64_t audio_bytes;

static uint32_t colour_cb(void* user, uint8_t r, uint8_t g, uint8_t b) {
    (void)user;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
}

static void vblank_cb(void* user, uint32_t oc) {
    (void)user; (void)oc;
    vblank_count++;
    fb_index ^= 1;
    SMS_set_pixels(&sms, fb[fb_index], 256, 32);
}

static void apu_cb(void* user, int16_t* samples, uint32_t size) {
    (void)user;
    const uint8_t* p = (const uint8_t*)samples;
    for (uint32_t i = 0; i < size * sizeof(*samples); i++) {
        audio_hash ^= p[i]; audio_hash *= 0x100000001b3ULL;
    }
    audio_bytes += size * sizeof(*samples);
}

int frontend_main(void) {
    int argc = *_NSGetArgc();
    char** argv = *_NSGetArgv();
    if (argc < 2) { fprintf(stderr, "usage: %s rom\n", argv[0]); return 2; }

    FILE* f = fopen(argv[1], "rb");
    static uint8_t rom[1024 * 1024];
    size_t sz = fread(rom, 1, sizeof(rom), f);
    fclose(f);

    memset(&sms, 0, sizeof(sms));
    SMS_init(&sms);
    SMS_set_colour_callback(&sms, colour_cb);
    SMS_set_vblank_callback(&sms, vblank_cb);
    SMS_set_apu_callback(&sms, apu_cb, sample_data, 4096, 48000);
    SMS_set_pixels(&sms, fb[0], 256, 32);
    if (!SMS_loadrom(&sms, rom, sz)) { printf("loadrom failed\n"); return 1; }

    // warmup
    for (int i = 0; i < 60; i++) SMS_run(&sms, SMS_cycles_per_frame(&sms));

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const int bench_frames = 600;
    for (int i = 0; i < bench_frames; i++) SMS_run(&sms, SMS_cycles_per_frame(&sms));
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("bench: %d frames in %.3fs = %.1f fps (need 60; %.2fx real-time), %.2f ms/frame\n",
           bench_frames, secs, bench_frames / secs, bench_frames / secs / 60.0,
           secs * 1000.0 / bench_frames);

    for (int i = 0; i < 300; i++) SMS_run(&sms, SMS_cycles_per_frame(&sms));

    uint64_t fb_hash = 0xcbf29ce484222325ULL;
    int nonzero = 0;
    const uint8_t* p = (const uint8_t*)fb[fb_index ^ 1];
    for (size_t i = 0; i < sizeof(fb[0]); i++) {
        fb_hash ^= p[i]; fb_hash *= 0x100000001b3ULL;
        nonzero += p[i] != 0;
    }
    printf("vblank=%d nonzero=%d fb=%016llx audio=%016llx audio_bytes=%llu\n",
           vblank_count, nonzero, (unsigned long long)fb_hash,
           (unsigned long long)audio_hash, (unsigned long long)audio_bytes);
    return 0;
}
