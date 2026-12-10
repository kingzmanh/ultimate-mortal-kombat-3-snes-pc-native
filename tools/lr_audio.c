// Minimal headless libretro host: runs a SNES core with no input for N frames
// and writes the core's audio, at the core's own sample rate, to a WAV file.
// Used to get reference sound from an established emulator.
//
//   lr_audio.exe CORE.dll ROM.sfc FRAMES OUT.wav
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <windows.h>

// the parts of libretro.h this host needs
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
#define RETRO_ENVIRONMENT_GET_VARIABLE 15
#define RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE 17

static FILE* g_out;
static uint32_t g_frames;

static bool env(unsigned cmd, void* data) {
  switch(cmd) {
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: return true;
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
    case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**) data = "."; return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE: *(bool*) data = false; return true;
  }
  return false;  // defaults for everything else (variables included)
}
static void video(const void* d, unsigned w, unsigned h, size_t p) { (void) d; (void) w; (void) h; (void) p; }
static void sample(int16_t l, int16_t r) { int16_t s[2] = {l, r}; fwrite(s, 2, 2, g_out); g_frames++; }
static size_t batch(const int16_t* d, size_t n) { fwrite(d, 4, n, g_out); g_frames += (uint32_t) n; return n; }
static void poll(void) {}
static int16_t state(unsigned port, unsigned dev, unsigned idx, unsigned id) { (void) port; (void) dev; (void) idx; (void) id; return 0; }

static void header(FILE* f, uint32_t rate, uint32_t frames) {
  uint32_t v;
  uint16_t s;
  fwrite("RIFF", 1, 4, f); v = 36 + frames * 4; fwrite(&v, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
  s = 1; fwrite(&s, 2, 1, f); s = 2; fwrite(&s, 2, 1, f);
  fwrite(&rate, 4, 1, f); v = rate * 4; fwrite(&v, 4, 1, f);
  s = 4; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
  fwrite("data", 1, 4, f); v = frames * 4; fwrite(&v, 4, 1, f);
}

#define SYM(name, type) __typeof__(type) name = (__typeof__(type)) (void*) GetProcAddress(lib, #name); if(!name) { printf("missing %s\n", #name); return 1; }

int main(int argc, char** argv) {
  if(argc < 5) { printf("usage: lr_audio CORE.dll ROM FRAMES OUT.wav\n"); return 1; }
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
  SYM(retro_get_system_av_info, void (*)(struct retro_system_av_info*));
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
  struct retro_system_av_info av;
  retro_get_system_av_info(&av);
  printf("core timing: %.4f fps, %.1f Hz audio\n", av.timing.fps, av.timing.sample_rate);

  g_out = fopen(argv[4], "wb");
  header(g_out, (uint32_t) (av.timing.sample_rate + 0.5), 0);
  int frames = atoi(argv[3]);
  for(int i = 0; i < frames; i++) retro_run();
  rewind(g_out);
  header(g_out, (uint32_t) (av.timing.sample_rate + 0.5), g_frames);
  fclose(g_out);
  printf("wrote %u samples (%.2f per frame) to %s\n", g_frames, (double) g_frames / frames, argv[4]);
  return 0;
}
