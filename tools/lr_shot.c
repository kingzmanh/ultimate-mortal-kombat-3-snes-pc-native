// Minimal headless libretro host for reference pictures: runs a SNES core
// with the same input schedule as our autoplay bot's menu phase, and saves
// the core's video frame at chosen frame numbers as 24-bit BMPs.
//
//   lr_shot.exe CORE.dll ROM.sfc OUTPREFIX STOPINPUT FRAME [FRAME ...]
//
// Input: from frame 600 until STOPINPUT, every 60 frames a 2-frame press,
// Start and B alternating (exactly what botButtons() does there); then none.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <windows.h>

struct retro_game_info { const char* path; const void* data; size_t size; const char* meta; };
struct retro_system_timing { double fps; double sample_rate; };
struct retro_game_geometry { unsigned base_width, base_height, max_width, max_height; float aspect_ratio; };
struct retro_system_av_info { struct retro_game_geometry geometry; struct retro_system_timing timing; };
typedef bool (*env_t)(unsigned, void*);
typedef void (*video_t)(const void*, unsigned, unsigned, size_t);
typedef void (*sample_t)(int16_t, int16_t);
typedef size_t (*batch_t)(const int16_t*, size_t);
typedef void (*poll_t)(void);
typedef int16_t (*state_t)(unsigned, unsigned, unsigned, unsigned);

#define RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY 9
#define RETRO_ENVIRONMENT_SET_PIXEL_FORMAT 10
#define RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY 31
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE 17
#define RETRO_DEVICE_JOYPAD 1

static int g_fmt = 0;   // 0 = 0RGB1555, 1 = XRGB8888, 2 = RGB565
static uint32_t g_frame, g_stop;
static const void* g_px;
static unsigned g_w, g_h;
static size_t g_pitch;
static uint8_t* g_copy;

static bool env(unsigned cmd, void* data) {
  switch(cmd) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: g_fmt = *(const int*) data; return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**) data = "."; return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool*) data = false; return true;
  }
  return false;
}
static void video(const void* d, unsigned w, unsigned h, size_t p) {
  if(!d) return;   // frame dupe: keep the last one
  g_w = w; g_h = h; g_pitch = p;
  free(g_copy);
  g_copy = malloc(p * h);
  memcpy(g_copy, d, p * h);
  g_px = g_copy;
}
static void sample(int16_t l, int16_t r) { (void) l; (void) r; }
static size_t batch(const int16_t* d, size_t n) { (void) d; return n; }
static void poll(void) {}

// SNES joypad ids: B Y Select Start Up Down Left Right A X L R
static uint16_t buttons(uint32_t f) {
  if(f < 600 || f >= g_stop) return 0;
  if(f % 60 >= 2) return 0;
  return (f / 60) & 1 ? 1 << 0 : 1 << 3;
}
static int16_t state(unsigned port, unsigned dev, unsigned idx, unsigned id) {
  (void) idx;
  if(dev != RETRO_DEVICE_JOYPAD || port > 1 || id > 11) return 0;
  return (buttons(g_frame) >> id) & 1;
}

static void save_bmp(const char* path) {
  FILE* f = fopen(path, "wb");
  if(!f) return;
  int w = (int) g_w, h = (int) g_h, row = (w * 3 + 3) & ~3, sz = 54 + row * h;
  uint8_t hd[54] = {'B', 'M'};
  *(uint32_t*) (hd + 2) = sz; *(uint32_t*) (hd + 10) = 54; *(uint32_t*) (hd + 14) = 40;
  *(int32_t*) (hd + 18) = w; *(int32_t*) (hd + 22) = -h; *(uint16_t*) (hd + 26) = 1; *(uint16_t*) (hd + 28) = 24;
  *(uint32_t*) (hd + 34) = row * h;
  fwrite(hd, 1, 54, f);
  uint8_t* line = calloc(1, row);
  for(int y = 0; y < h; y++) {
    const uint8_t* src = (const uint8_t*) g_px + y * g_pitch;
    for(int x = 0; x < w; x++) {
      uint8_t r, g, b;
      if(g_fmt == 1) { uint32_t c = ((const uint32_t*) src)[x]; r = c >> 16; g = c >> 8; b = c; }
      else if(g_fmt == 2) { uint16_t c = ((const uint16_t*) src)[x]; r = (c >> 11) << 3; g = ((c >> 5) & 63) << 2; b = (c & 31) << 3; r |= r >> 5; g |= g >> 6; b |= b >> 5; }
      else { uint16_t c = ((const uint16_t*) src)[x]; r = ((c >> 10) & 31) << 3; g = ((c >> 5) & 31) << 3; b = (c & 31) << 3; r |= r >> 5; g |= g >> 5; b |= b >> 5; }
      line[x * 3] = b; line[x * 3 + 1] = g; line[x * 3 + 2] = r;
    }
    fwrite(line, 1, row, f);
  }
  free(line);
  fclose(f);
}

#define SYM(name, type) __typeof__(type) name = (__typeof__(type)) (void*) GetProcAddress(lib, #name); if(!name) { printf("missing %s\n", #name); return 1; }

int main(int argc, char** argv) {
  if(argc < 6) { printf("usage: lr_shot CORE.dll ROM OUTPREFIX STOPINPUT FRAME...\n"); return 1; }
  HMODULE lib = LoadLibraryA(argv[1]);
  if(!lib) { printf("can't load %s\n", argv[1]); return 1; }
  SYM(retro_set_environment, void (*)(env_t));
  SYM(retro_set_video_refresh, void (*)(video_t));
  SYM(retro_set_audio_sample, void (*)(sample_t));
  SYM(retro_set_audio_sample_batch, void (*)(batch_t));
  SYM(retro_set_input_poll, void (*)(poll_t));
  SYM(retro_set_input_state, void (*)(state_t));
  SYM(retro_init, void (*)(void));
  SYM(retro_load_game, bool (*)(const struct retro_game_info*));
  SYM(retro_run, void (*)(void));

  FILE* rf = fopen(argv[2], "rb");
  if(!rf) { printf("can't open ROM\n"); return 1; }
  fseek(rf, 0, SEEK_END);
  long size = ftell(rf);
  fseek(rf, 0, SEEK_SET);
  void* rom = malloc(size);
  fread(rom, 1, size, rf);
  fclose(rf);

  retro_set_environment(env);
  retro_init();
  retro_set_video_refresh(video);
  retro_set_audio_sample(sample);
  retro_set_audio_sample_batch(batch);
  retro_set_input_poll(poll);
  retro_set_input_state(state);
  struct retro_game_info gi = {argv[2], rom, (size_t) size, NULL};
  if(!retro_load_game(&gi)) { printf("core refused the ROM\n"); return 1; }
  g_stop = (uint32_t) atoi(argv[4]);
  uint32_t last = 0;
  for(int i = 5; i < argc; i++) if((uint32_t) atoi(argv[i]) > last) last = (uint32_t) atoi(argv[i]);
  for(g_frame = 0; g_frame <= last; g_frame++) {
    retro_run();
    for(int i = 5; i < argc; i++)
      if((uint32_t) atoi(argv[i]) == g_frame && g_px) {
        char p[600];
        snprintf(p, sizeof p, "%s_f%06u.bmp", argv[3], g_frame);
        save_bmp(p);
        printf("frame %u: %ux%u (pixel format %d) -> %s\n", g_frame, g_w, g_h, g_fmt, p);
      }
  }
  return 0;
}
