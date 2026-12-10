// UMK3 native port host: SDL2 window/audio/input around the LakeSnes
// hardware core, with the 65816 code supplied by the recompiled chunks.
//
//   umk3.exe                 play (recompiled code, interpreter fallback)
//   umk3.exe --interp        play on the pure interpreter
//   umk3.exe --bot           play, but the autoplay bot drives player 1
//   umk3.exe --trace N       headless: interpreter + bot for N frames, record coverage
//   umk3.exe --verify N      headless: interpreter and recompiled in lockstep, compare state
//   umk3.exe --bench N       headless: recompiled + bot for N frames, report speed/coverage
//   umk3.exe --host [PORT]   play online as player 1, waiting for a partner (default port 7845)
//   umk3.exe --join ADDR     play online as player 2; ADDR is IP or IP:PORT of the host
//   umk3.exe --mp host|join  open the Multiplayer menu's Host or Join dialog first
//   --delay N                online input delay in frames (default 3)
//   --nettest host PORT N | --nettest join ADDR N   headless online sync test with bots
//   --find-hosts SECS        headless: list the games announced on the networks
//   --mp-selftest            headless: exercise the Host / Join dialogs without showing them
//   --hidden-test N          play mode with the window kept hidden, loopback-only network, quit after N frames
//   --virtual-pads N         with --hidden-test: plug in N virtual controllers of the same model
//   --rom PATH               ROM location (default: next to the exe, then ../)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <time.h>
#include <SDL.h>

#include "snes.h"
#include "rc_rt.h"
#include "audio.h"
#include "controls.h"
#include "netplay.h"
#include "lan.h"
#include "mpmenu.h"
#include "apu.h"
#include "dsp.h"

#define ROM_SIZE 0x400000
#define ROM_CRC32 0xf5bfe41eu

// ---------------------------------------------------------------- coverage

static uint8_t* g_cov;          // bit per (24-bit address, m | x << 1 | e << 2)
static uint64_t g_covNew;
static uint64_t g_nativeCycles, g_interpCycles;
uint64_t rc_icount;
static uint64_t g_missRom, g_missRam;  // instructions the interpreter ran instead
static bool g_recordAll;        // --trace: record every executed ROM instruction
static bool g_shots;            // --shots: save screenshots to build/shots_run/
static bool g_audioOld;         // --audio-old: LakeSnes' fixed-window sound output
static bool g_consoleFilter = true; // console DAC treble droop; --no-console-filter, F2 in game
static const char* g_shotTag = "run";
// online co-op (netplay.c)
extern uint32_t net_rom_crc;
extern bool net_loopback_only;
static const char* g_netHost;    // --host: port as text ("" = default)
static const char* g_netJoin;    // --join: address
static int g_netDelay;           // --delay; 0 = use the saved setting
static int g_mpStart;            // --mp host|join: show that dialog before the game starts
static uint32_t g_hiddenTest;    // --hidden-test N
static int g_virtualPads;        // --virtual-pads N
static const char* g_romArg;     // --rom, passed on when the Multiplayer menu restarts the game
// settings.ini next to the exe: what the Multiplayer dialogs remember
static char g_lastHost[64];
static int g_cfgPort = NET_DEFAULT_PORT, g_cfgDelay = NET_DEFAULT_DELAY;

static bool isRomAddress(uint8_t bank, uint16_t adr) {
  if(bank == 0x7e || bank == 0x7f) return false;
  if(bank >= 0xc0 || (bank >= 0x40 && bank < 0x7e)) return true;
  return adr >= 0x8000;
}

static void covMark(Cpu* cpu) {
  if(!isRomAddress(cpu->k, cpu->pc)) return;
  uint32_t key = cpu->mf | (cpu->xf << 1) | (cpu->e << 2);
  uint32_t bit = ((((uint32_t) cpu->k << 16) | cpu->pc) << 3) | key;
  uint8_t mask = 1 << (bit & 7);
  if(!(g_cov[bit >> 3] & mask)) {
    g_cov[bit >> 3] |= mask;
    g_covNew++;
  }
}

static void covWrite(const char* path) {
  if(!g_covNew) return;
  FILE* f = fopen(path, "w");
  if(!f) { printf("can't write %s\n", path); return; }
  int n = 0;
  for(uint32_t i = 0; i < (1u << 27) / 8; i++) {
    if(!g_cov[i]) continue;
    for(int b = 0; b < 8; b++) {
      if(g_cov[i] & (1 << b)) {
        uint32_t bit = (i << 3) | b;
        fprintf(f, "%06x %d\n", bit >> 3, bit & 7);
        n++;
      }
    }
  }
  fclose(f);
  printf("wrote %d coverage entries to %s\n", n, path);
}

static bool hookRecomp(Cpu* cpu) {
  Snes* snes = (Snes*) cpu->mem;
  const RcChunkFn* t = rc_banks[cpu->k];
  if(t) {
    RcChunkFn f = t[cpu->pc >> 10];
    if(f) {
      uint64_t c0 = snes->cycles;
      if(f(cpu)) {
        g_nativeCycles += snes->cycles - c0;
        return true;
      }
    }
  }
  // not recompiled (yet): log it so the next build covers it, then interpret
  if(isRomAddress(cpu->k, cpu->pc)) g_missRom++; else g_missRam++;
  covMark(cpu);
  return false;
}

static bool hookTrace(Cpu* cpu) {
  covMark(cpu);
  return false;
}

// ---------------------------------------------------------------- autoplay bot

enum { BTN_B = 0, BTN_Y, BTN_SELECT, BTN_START, BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_A, BTN_X, BTN_L, BTN_R };

static uint32_t g_rng = 12345;
static uint32_t rnd(void) { g_rng = g_rng * 1103515245 + 12345; return g_rng >> 16; }

// Ultimate Mortal Kombat 3: Start through the intro and the title, then fights with
// random moves: directions, all six attack/block buttons, held for 4-30
// frames. Start every 20 s gets past "continue" and win screens (in a fight
// it pauses, the next Start goes on).
static uint16_t botButtons(uint32_t frame) {
  static uint16_t held = 0;
  static uint32_t until = 0;
  if(frame < 300) return 0;
  if(frame < 2400) return frame % 40 < 2 ? 1 << BTN_START : (frame % 40 >= 20 && frame % 40 < 22 ? 1 << BTN_B : 0);
  if(frame % 1200 < 2 || frame % 1200 == 30 || frame % 1200 == 31) return 1 << BTN_START;
  if(frame >= until) {
    static const uint8_t dirs[] = {0, BTN_LEFT, BTN_RIGHT, BTN_UP, BTN_DOWN};
    static const uint8_t btns[] = {BTN_B, BTN_Y, BTN_A, BTN_X, BTN_L, BTN_R};
    uint32_t r = rnd() % 100;
    held = 0;
    if(r < 70) { uint8_t d = dirs[rnd() % 5]; if(d) held |= 1 << d; }
    if(rnd() % 3) held |= 1 << btns[rnd() % 6];
    until = frame + 4 + rnd() % 27;
  }
  return held;
}

static void applyButtons(Snes* snes, int player, uint16_t mask) {
  for(int i = 0; i < 12; i++) snes_setButtonState(snes, player, i, (mask >> i) & 1);
}

// the bot presses the same buttons on both controllers, so it keeps playing
// when a 2-player mode hands the turn to player 2
static void applyBot(Snes* snes, uint32_t frame) {
  uint16_t b = botButtons(frame);
  applyButtons(snes, 1, b);
  applyButtons(snes, 2, b);
}

// ---------------------------------------------------------------- setup

static uint8_t* g_rom;
static char g_base[1024];

static uint32_t crc32(const uint8_t* d, size_t n) {
  uint32_t c = 0xffffffffu;
  for(size_t i = 0; i < n; i++) {
    c ^= d[i];
    for(int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & -(c & 1));
  }
  return ~c;
}

#define ROM_NAME "Ultimate Mortal Kombat 3 (USA).sfc"

// Reads the player's own ROM. A 512-byte copier header (.smc files) is skipped.
static bool loadRom(const char* path) {
  FILE* f = fopen(path, "rb");
  if(!f) { printf("can't open ROM: %s\n", path); return false; }
  if(!g_rom) g_rom = malloc(ROM_SIZE + 513);
  size_t n = fread(g_rom, 1, ROM_SIZE + 513, f);
  fclose(f);
  if(n == ROM_SIZE + 512) { memmove(g_rom, g_rom + 512, ROM_SIZE); n = ROM_SIZE; }
  if(n != ROM_SIZE || crc32(g_rom, n) != ROM_CRC32) {
    printf("%s is not the Ultimate Mortal Kombat 3 (USA) ROM\n", path);
    return false;
  }
  return true;
}

// Copies a checked ROM next to the exe, where the game looks first.
static bool importRom(const char* path) {
  if(!loadRom(path)) return false;
  char dst[1200];
  snprintf(dst, sizeof(dst), "%s" ROM_NAME, g_base);
  FILE* f = fopen(dst, "wb");
  if(!f) { printf("can't write %s\n", dst); return false; }
  bool ok = fwrite(g_rom, 1, ROM_SIZE, f) == ROM_SIZE;
  fclose(f);
  printf(ok ? "ROM copied to %s\n" : "can't write %s\n", dst);
  return ok;
}

static Snes* newSnes(void) {
  Snes* snes = snes_init();
  if(!snes_loadRom(snes, g_rom, ROM_SIZE)) exit(1);
  snes_setPixelFormat(snes, pixelFormatRGBX);
  return snes;
}

static void runFrame(Snes* snes, CpuExecHook hook) {
  cpu_execHook = hook;
  snes_runFrame(snes);
  cpu_execHook = NULL;
}

static void report(Snes* snes, double secs, uint32_t frames) {
  uint64_t total = rc_icount + g_missRom + g_missRam;
  printf("%u frames in %.2fs (%.1f fps); %d instructions recompiled\n"
         "executed: %.3f%% recompiled, %.3f%% interpreted from ROM, %.3f%% interpreted from RAM; %llu new coverage entries\n",
         frames, secs, frames / secs, rc_insn_count,
         total ? 100.0 * rc_icount / total : 0.0, total ? 100.0 * g_missRom / total : 0.0,
         total ? 100.0 * g_missRam / total : 0.0, (unsigned long long) g_covNew);
  (void) snes;
}

// ---------------------------------------------------------------- headless modes

static void saveShot(Snes* snes, uint32_t frame) {
  static uint8_t px[512 * 480 * 4];
  snes_setPixels(snes, px);
  SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(px, 512, 480, 32, 512 * 4, SDL_PIXELFORMAT_RGBX8888);
  char path[1200];
  snprintf(path, sizeof(path), "%sbuild/shots_%s/f%06u.bmp", g_base, g_shotTag, frame);
  SDL_SaveBMP(s, path);
  SDL_FreeSurface(s);
}

static int modeTrace(uint32_t frames) {
  Snes* snes = newSnes();
  g_recordAll = true;
  clock_t t0 = clock();
  for(uint32_t f = 0; f < frames; f++) {
    applyBot(snes, f);
    runFrame(snes, hookTrace);
    if(f % 3600 == 0) printf("frame %u, %llu entries\n", f, (unsigned long long) g_covNew);
    if(g_shots && f % 600 == 0) saveShot(snes, f);
  }
  printf("traced %u frames in %.1fs\n", frames, (double) (clock() - t0) / CLOCKS_PER_SEC);
  char path[1200];
  snprintf(path, sizeof(path), "%scoverage/trace_bot_%u.txt", g_base, (unsigned) time(NULL));
  covWrite(path);
  return 0;
}

// --sprites N: bot run; every 60 frames saves the frame twice, once normal
// (shots_full) and once with only the sprite layer over a magenta backdrop
// (shots_obj), by replaying the same frame from a save state. Used to cut
// the exe icon out of the game's own graphics.
static int modeSprites(uint32_t frames) {
  Snes* snes = newSnes();
  static uint8_t st[1 << 20];
  for(uint32_t f = 0; f < frames; f++) {
    applyBot(snes, f);
    if(f >= 600 && f % 60 == 0) {
      int n = snes_saveState(snes, st);
      runFrame(snes, hookRecomp);
      g_shotTag = "full"; saveShot(snes, f);
      snes_loadState(snes, st, n);
      applyBot(snes, f);
      Ppu* p = snes->ppu;
      const char* lm = getenv("MK_SHOT_LAYERS");   // bit 0-3 = BG1-4, bit 4 = sprites
      int mask = lm ? (int) strtol(lm, NULL, 0) : 0x10;
      for(int i = 0; i < 5; i++) {
        p->layer[i].mainScreenEnabled = p->layer[i].mainScreenEnabled && (mask >> i & 1);
        p->layer[i].subScreenEnabled = false;
      }
      p->cgram[0] = 0x7c1f;
      runFrame(snes, hookRecomp);
      g_shotTag = "obj"; saveShot(snes, f);
      snes_loadState(snes, st, n);
      applyBot(snes, f);
    }
    runFrame(snes, hookRecomp);
  }
  return 0;
}

static int modeBench(uint32_t frames) {
  Snes* snes = newSnes();
  clock_t t0 = clock();
  uint64_t c0 = 0;
  for(uint32_t f = 0; f < frames; f++) {
    applyBot(snes, f);
    c0 = snes->cycles;
    uint64_t n0 = g_nativeCycles;
    runFrame(snes, hookRecomp);
    g_interpCycles += (snes->cycles - c0) - (g_nativeCycles - n0);
    if(g_shots && f % 1200 == 0) saveShot(snes, f);
  }
  report(snes, (double) (clock() - t0) / CLOCKS_PER_SEC, frames);
  char path[1200];
  snprintf(path, sizeof(path), "%scoverage/bench_%u.txt", g_base, (unsigned) time(NULL));
  covWrite(path);
  return 0;
}

static void wavHeaderRate(FILE* f, uint32_t frames, uint32_t rate) {
  uint32_t bytes = frames * 4, byteRate = rate * 4, v32;
  uint16_t v16;
  fwrite("RIFF", 1, 4, f); v32 = 36 + bytes; fwrite(&v32, 4, 1, f);
  fwrite("WAVEfmt ", 1, 8, f); v32 = 16; fwrite(&v32, 4, 1, f);
  v16 = 1; fwrite(&v16, 2, 1, f); v16 = 2; fwrite(&v16, 2, 1, f);
  fwrite(&rate, 4, 1, f); fwrite(&byteRate, 4, 1, f);
  v16 = 4; fwrite(&v16, 2, 1, f); v16 = 16; fwrite(&v16, 2, 1, f);
  fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
}

static void wavHeader(FILE* f, uint32_t frames) { wavHeaderRate(f, frames, 48000); }

// headless: the same bot run written through both sound paths, for comparison
static int modeWav(uint32_t frames) {
  Snes* snes = newSnes();
  Resampler rs;
  rs_init(&rs, snes, 48000);
  rs.console = g_consoleFilter;
  char pOld[1200], pNew[1200];
  snprintf(pOld, sizeof(pOld), "%sbuild/audio_old.wav", g_base);
  snprintf(pNew, sizeof(pNew), "%sbuild/audio_new.wav", g_base);
  FILE* fo = fopen(pOld, "wb");
  FILE* fn = fopen(pNew, "wb");
  if(!fo || !fn) { printf("can't write wav files\n"); return 1; }
  // raw S-DSP output at its native 32040 Hz, for comparing the emulation itself
  char pRaw[1200];
  snprintf(pRaw, sizeof(pRaw), "%sbuild/audio_raw.wav", g_base);
  FILE* fr = fopen(pRaw, "wb");
  wavHeader(fo, 0);
  wavHeader(fn, 0);
  wavHeaderRate(fr, 0, 32040);
  static int16_t buf[4096 * 2];
  uint32_t nOld = 0, nNew = 0, nRaw = 0;
  uint16_t rawOff = snes->apu->dsp->sampleOffset;
  for(uint32_t f = 0; f < frames; f++) {
    applyBot(snes, f);
    runFrame(snes, hookRecomp);
    for(uint16_t end = snes->apu->dsp->sampleOffset; rawOff != end; rawOff++, nRaw++)
      fwrite(&snes->apu->dsp->sampleBuffer[(rawOff & 0x3ff) * 2], 2, 2, fr);
    snes_setSamples(snes, buf, 800);
    fwrite(buf, 4, 800, fo);
    nOld += 800;
    int n = rs_pull(&rs, snes, 1.0, buf, 4096);
    fwrite(buf, 4, n, fn);
    nNew += n;
  }
  rewind(fo); wavHeader(fo, nOld); fclose(fo);
  rewind(fn); wavHeader(fn, nNew); fclose(fn);
  rewind(fr); wavHeaderRate(fr, nRaw, 32040); fclose(fr);
  printf("%u video frames in %u runFrame calls; per video frame: %.1f master cycles (real NTSC ~357366), "
         "%.3f S-DSP samples (real %.3f)\n", snes->frames, frames, (double) snes->cycles / snes->frames,
         (double) nRaw / snes->frames, 32040.0 / (21477272.7 / ((double) snes->cycles / snes->frames)));
  printf("wrote %s (%u samples) and %s (%u samples, %.2f per frame)\n", pOld, nOld, pNew, nNew, (double) nNew / frames);
  return 0;
}

// headless, with virtual SDL gamepads of the same model: the buttons must
// reach the SNES port of the player the pad is chosen for, and nobody else's
static bool padPress(SDL_Joystick* js, int button) {   // press one button on one pad, release everything else on it
  for(int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) SDL_JoystickSetVirtualButton(js, b, b == button);
  for(int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) SDL_JoystickSetVirtualAxis(js, a, 0);
  return true;
}

// tests use virtual controllers only: real ones plugged into this PC would shift the slots
static void onlyVirtualPads(void) {
  SDL_SetHint(SDL_HINT_JOYSTICK_HIDAPI, "0");
  SDL_SetHint(SDL_HINT_JOYSTICK_RAWINPUT, "0");
  SDL_SetHint(SDL_HINT_XINPUT_ENABLED, "0");
  SDL_SetHint("SDL_DIRECTINPUT_ENABLED", "0");
  SDL_SetHint("SDL_JOYSTICK_WGI", "0");
}

static void detachVirtual(SDL_JoystickID id) {   // device indices move when a pad goes, instance ids don't
  for(int i = 0; i < SDL_NumJoysticks(); i++)
    if(SDL_JoystickGetDeviceInstanceID(i) == id) { SDL_JoystickDetachVirtual(i); return; }
}

static int expectPlayers(const char* what, uint16_t want1, uint16_t want2) {
  SDL_GameControllerUpdate();
  uint16_t p1 = controls_player(0), p2 = controls_player(1);
  bool ok = p1 == want1 && p2 == want2;
  printf("%-58s player1=%03x player2=%03x  %s\n", what, p1, p2, ok ? "OK" : "FAIL");
  return !ok;
}

static int modeTestControls(void) {
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  onlyVirtualPads();
  if(SDL_Init(SDL_INIT_GAMECONTROLLER) != 0) { printf("SDL init failed: %s\n", SDL_GetError()); return 1; }
  int dev = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX,
                                      SDL_CONTROLLER_BUTTON_MAX, 0);
  if(dev < 0) { printf("no virtual joystick: %s\n", SDL_GetError()); return 1; }
  controls_init();
  const SDL_JoystickID id1 = SDL_JoystickGetDeviceInstanceID(dev);
  SDL_Joystick* js = SDL_JoystickFromInstanceID(id1);
  int fails = 0;
  const uint16_t B = 1 << BTN_B, A = 1 << BTN_A;
  SDL_Event e;

  // 1. defaults (both automatic), one controller: it is player 1's
  controls_choose(0, SRC_AUTO, 0);
  controls_choose(1, SRC_AUTO, 0);
  padPress(js, SDL_CONTROLLER_BUTTON_A);
  fails += expectPlayers("one pad, both automatic: pad -> player 1", B, 0);

  // 2. player 2 picks that controller: the game itself must read it on port 2
  controls_choose(1, SRC_PAD, 0);
  struct { const char* what; int button, axis, value; uint16_t want; } cases[] = {
    {"pad A (bottom) -> SNES B", SDL_CONTROLLER_BUTTON_A, -1, 0, 1 << BTN_B},
    {"pad B (right) -> SNES A", SDL_CONTROLLER_BUTTON_B, -1, 0, 1 << BTN_A},
    {"pad X (left) -> SNES Y", SDL_CONTROLLER_BUTTON_X, -1, 0, 1 << BTN_Y},
    {"pad Start -> SNES Start", SDL_CONTROLLER_BUTTON_START, -1, 0, 1 << BTN_START},
    {"pad D-pad right -> SNES Right", SDL_CONTROLLER_BUTTON_DPAD_RIGHT, -1, 0, 1 << BTN_RIGHT},
    {"left stick left -> SNES Left", -1, SDL_CONTROLLER_AXIS_LEFTX, -32768, 1 << BTN_LEFT},
  };
  Snes* snes = newSnes();
  // let the game boot far enough to switch on its joypad auto-read
  // (UMK3 does it later than the DKC games: wait for it, at most 60 s of game time)
  int boot = 0;
  for(; boot < 400 || (!snes->autoJoyRead && boot < 3600); boot++) runFrame(snes, hookRecomp);
  printf("joypad auto-read on after %d frames: %s\n", boot, snes->autoJoyRead ? "yes" : "NO");
  for(size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
    padPress(js, cases[i].button);
    if(cases[i].button < 0) SDL_JoystickSetVirtualAxis(js, cases[i].axis, (int16_t) cases[i].value);
    SDL_GameControllerUpdate();
    uint16_t p1 = controls_player(0), p2 = controls_player(1);
    applyButtons(snes, 1, p1);
    applyButtons(snes, 2, p2);
    runFrame(snes, hookRecomp);
    // what the game itself reads: the auto-joypad registers ($421A/$421B = port 2)
    uint16_t game2 = snes->portAutoRead[1], game1 = snes->portAutoRead[0];
    // auto-read order is B Y Select Start Up Down Left Right A X L R from bit 15 down
    uint16_t want2 = 0;
    for(int b = 0; b < 12; b++) if(cases[i].want & (1 << b)) want2 |= 0x8000 >> b;
    bool ok = p2 == cases[i].want && p1 == 0 && game2 == want2 && game1 == 0;
    printf("%-32s player2=%03x player1=%03x  game reads port2=%04x port1=%04x  %s\n", cases[i].what,
           p2, p1, game2, game1, ok ? "OK" : "FAIL");
    fails += !ok;
  }

  // 3. a second controller of the same model
  int dev2 = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX,
                                       SDL_CONTROLLER_BUTTON_MAX, 0);
  const SDL_JoystickID id2 = SDL_JoystickGetDeviceInstanceID(dev2);
  while(SDL_PollEvent(&e)) controls_event(&e);
  SDL_Joystick* js2 = SDL_JoystickFromInstanceID(id2);
  printf("controllers: 1 = %s, 2 = %s\n", controls_padName(0) ? controls_padName(0) : "-", controls_padName(1) ? controls_padName(1) : "-");
  fails += controls_padCount() != 2;
  controls_choose(0, SRC_AUTO, 0);
  controls_choose(1, SRC_AUTO, 0);
  padPress(js, SDL_CONTROLLER_BUTTON_A);
  padPress(js2, SDL_CONTROLLER_BUTTON_B);
  fails += expectPlayers("two same pads, both automatic: pad 1 -> P1, pad 2 -> P2", B, A);
  controls_choose(0, SRC_PAD, 1);
  fails += expectPlayers("player 1 picks controller 2: P2 (automatic) gets pad 1", A, B);
  controls_choose(1, SRC_PAD, 1);
  fails += expectPlayers("player 2 picks controller 2 too: P1 back on automatic", B, A);
  controls_choose(0, SRC_KEYBOARD, 0);
  fails += expectPlayers("player 1 keyboard only: pad 1 unused", 0, A);
  controls_choose(1, SRC_KEYBOARD, 0);
  fails += expectPlayers("player 2 takes the keyboard: P1 automatic, pad 1", B, 0);
  controls_choose(0, SRC_PAD, 0);
  controls_choose(1, SRC_PAD, 1);
  bool all = controls_everything() == (A | B);
  printf("%-58s everything=%03x          %s\n", "online: both chosen devices drive this PC's player", controls_everything(), all ? "OK" : "FAIL");
  fails += !all;

  // 4. unplug controller 1: controller 2 keeps its slot and its player
  detachVirtual(id1);
  while(SDL_PollEvent(&e)) controls_event(&e);
  fails += expectPlayers("pad 1 unplugged: P2 keeps controller 2, P1 has none", 0, A);
  char t1[32], t2[32];
  controls_toText(0, t1, sizeof(t1));
  controls_toText(1, t2, sizeof(t2));
  controls_choose(0, SRC_AUTO, 0);
  controls_choose(1, SRC_AUTO, 0);
  controls_fromText(0, t1);
  controls_fromText(1, t2);
  bool saved = g_playerInput[0].kind == SRC_PAD && g_playerInput[0].pad == 0 && g_playerInput[1].kind == SRC_PAD && g_playerInput[1].pad == 1;
  printf("settings text \"%s\" / \"%s\" reads back the same: %s\n", t1, t2, saved ? "OK" : "FAIL");
  fails += !saved;
  detachVirtual(id2);
  while(SDL_PollEvent(&e)) controls_event(&e);
  bool unplugged = controls_padCount() == 0 && controls_player(0) == 0 && controls_player(1) == 0;
  printf("all controllers unplugged -> both players idle: %s\n", unplugged ? "OK" : "FAIL");
  fails += !unplugged;
  printf(fails ? "controls test FAILED (%d)\n" : "controls test passed\n", fails);
  SDL_Quit();
  return fails != 0;
}

static int modeVerify(uint32_t frames) {
  Snes* a = newSnes();
  Snes* b = newSnes();
  int size = snes_saveState(a, NULL);
  uint8_t* sa = malloc(size);
  uint8_t* sb = malloc(size);
  clock_t t0 = clock();
  for(uint32_t f = 0; f < frames; f++) {
    uint16_t btn = botButtons(f);
    applyButtons(a, 1, btn);
    applyButtons(a, 2, btn);
    applyButtons(b, 1, btn);
    applyButtons(b, 2, btn);
    runFrame(a, NULL);
    uint64_t c0 = b->cycles, n0 = g_nativeCycles;
    runFrame(b, hookRecomp);
    g_interpCycles += (b->cycles - c0) - (g_nativeCycles - n0);
    snes_saveState(a, sa);
    snes_saveState(b, sb);
    if(memcmp(sa, sb, size) != 0) {
      int at = 0;
      while(sa[at] == sb[at]) at++;
      printf("MISMATCH after frame %u at state offset %d (cpu a: k=%02x pc=%04x  b: k=%02x pc=%04x)\n",
             f, at, a->cpu->k, a->cpu->pc, b->cpu->k, b->cpu->pc);
      return 1;
    }
  }
  printf("verify OK: %u frames identical to the interpreter (full machine state)\n", frames);
  report(b, (double) (clock() - t0) / CLOCKS_PER_SEC, frames);
  return 0;
}

// ---------------------------------------------------------------- interactive

// headless online test: two processes (host + join) play bots against each other
// in lockstep for N frames, then print their game-RAM hash, which must match
static uint32_t ramHash(Snes* snes) {
  uint32_t h = 2166136261u;
  for(int i = 0; i < 0x20000; i++) h = (h ^ snes->ram[i]) * 16777619u;
  return h;
}

static int modeNetTest(const char* role, const char* where, uint32_t frames) {
  if(!net_startup()) { printf("winsock failed\n"); return 1; }
  Snes* snes = newSnes();
  Net net;
  bool host = !strcmp(role, "host");
  net_loopback_only = true;
  if(host) {
    if(!net_host_listen(&net, atoi(where), g_netDelay)) return 1;
    uint32_t f = 0;
    while(!net_host_poll(&net, snes)) {   // run solo until the partner connects
      applyBot(snes, f++);
      runFrame(snes, hookRecomp);
    }
  } else {
    g_rng = 777;   // a different bot for player 2
    if(!net_join(&net, where, snes, 10000)) return 1;
  }
  uint32_t local_frame = 600;   // skip the bot's idle intro wait
  while(net.state == NET_PLAYING && net.frame < frames) {
    uint16_t p1, p2;
    if(!net_next_frame(&net, botButtons(local_frame), &p1, &p2)) { SDL_Delay(0); continue; }
    local_frame++;
    applyButtons(snes, 1, p1);
    applyButtons(snes, 2, p2);
    runFrame(snes, hookRecomp);
    net_after_frame(&net, snes);
  }
  printf("nettest %s: %u lockstep frames, %u desyncs, final RAM hash %08x\n", role, net.frame, net.desyncs, ramHash(snes));
  SDL_Delay(1500);   // let the partner finish its last frames before we say goodbye
  net_close(&net);
  return net.desyncs ? 1 : 0;
}

static void sramPath(char* out, size_t n) { snprintf(out, n, "%sumk3.srm", g_base); }

static void loadSram(Snes* snes) {
  char p[1200];
  sramPath(p, sizeof(p));
  FILE* f = fopen(p, "rb");
  if(!f) return;
  uint8_t buf[0x20000];
  int n = (int) fread(buf, 1, sizeof(buf), f);
  fclose(f);
  snes_loadBattery(snes, buf, n);
}

static void saveSram(Snes* snes) {
  int n = snes_saveBattery(snes, NULL);
  if(n <= 0) return;
  uint8_t* buf = malloc(n);
  snes_saveBattery(snes, buf);
  char p[1200];
  sramPath(p, sizeof(p));
  FILE* f = fopen(p, "wb");
  if(f) { fwrite(buf, 1, n, f); fclose(f); }
  free(buf);
}

static void cfgLoad(void) {
  char p[1200], ln[200], k[64], hv[64];
  int v;
  snprintf(p, sizeof(p), "%ssettings.ini", g_base);
  FILE* f = fopen(p, "r");
  if(!f) return;
  while(fgets(ln, sizeof(ln), f)) {
    if(sscanf(ln, " player%d = %63[^;\r\n]", &v, hv) == 2 && (v == 1 || v == 2)) { controls_fromText(v - 1, hv); continue; }
    if(sscanf(ln, " last_host = %63[^ ;\r\n]", hv) == 1) { snprintf(g_lastHost, sizeof(g_lastHost), "%s", hv); continue; }
    if(sscanf(ln, " %63[a-z_] = %d", k, &v) == 2) {
      if(!strcmp(k, "net_port") && v >= 1 && v <= 65535) g_cfgPort = v;
      else if(!strcmp(k, "net_delay") && v >= 1 && v <= 30) g_cfgDelay = v;
    }
  }
  fclose(f);
}

static void cfgSave(void) {
  char p[1200];
  snprintf(p, sizeof(p), "%ssettings.ini", g_base);
  FILE* f = fopen(p, "w");
  if(!f) return;
  char c1[32], c2[32];
  controls_toText(0, c1, sizeof(c1));
  controls_toText(1, c2, sizeof(c2));
  fprintf(f, "; Ultimate Mortal Kombat 3 - native: settings (Multiplayer and Controllers menus)\n"
             "net_port = %d    ; TCP port a hosted game listens on\n"
             "net_delay = %d      ; frames of input delay (2 = same city, 3-4 = far away)\n"
             "last_host = %s\n"
             "player1 = %s      ; auto (keyboard + first free controller), keyboard, controller N\n"
             "player2 = %s      ; auto (next free controller), keyboard, controller N\n", g_cfgPort, g_cfgDelay, g_lastHost, c1, c2);
  fclose(f);
}

// a confirmed Host / Join dialog: remember it and turn it into command-line arguments
static void choiceArgs(const mp_choice* mc, char* args, size_t n) {
  if(mc->mode == MP_HOST) {
    g_cfgPort = mc->port;
    g_cfgDelay = mc->delay;
    snprintf(args, n, "--host %d --delay %d", mc->port, mc->delay);
  } else {
    snprintf(g_lastHost, sizeof(g_lastHost), "%s", mc->addr);
    if(strchr(mc->addr, ':')) snprintf(args, n, "--join %s", mc->addr);
    else snprintf(args, n, "--join %s:%d", mc->addr, mc->port);
  }
  cfgSave();
}

static int modePlay(bool interp, bool bot) {
  if(g_hiddenTest && g_virtualPads) onlyVirtualPads();
  if(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER) != 0) {
    printf("SDL init failed: %s\n", SDL_GetError());
    return 1;
  }
  SDL_Window* win = SDL_CreateWindow(interp ? "UMK3 (interpreter)" : "Ultimate Mortal Kombat 3 - native",
                                     SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1024, 896,
                                     SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (g_hiddenTest ? SDL_WINDOW_HIDDEN : 0));
  SDL_Renderer* ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
  SDL_RenderSetLogicalSize(ren, 512, 448);
  SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBX8888, SDL_TEXTUREACCESS_STREAMING, 512, 480);
  SDL_AudioSpec want = {0}, have;
  want.freq = 48000;
  want.format = AUDIO_S16;
  want.channels = 2;
  want.samples = 512;  // 10.7 ms device chunks: the queue level moves in smaller steps
  SDL_AudioDeviceID audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
  static int16_t samples[4096 * 2];
  if(audio) SDL_PauseAudioDevice(audio, 0);
  uint32_t underruns = 0, drops = 0;
  for(int i = 0; i < g_virtualPads && g_hiddenTest; i++)
    SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, SDL_CONTROLLER_AXIS_MAX, SDL_CONTROLLER_BUTTON_MAX, 0);
  SDL_version sv;
  SDL_GetVersion(&sv);
  printf("SDL %d.%d.%d, %d joystick device(s) at start\n", sv.major, sv.minor, sv.patch, SDL_NumJoysticks());
  controls_init();

  Snes* snes = newSnes();
  loadSram(snes);
  // online co-op: the host keeps playing solo until a partner joins; a guest
  // takes over the host's exact game state, so its own save file is left alone
  Net net = {0};
  net.state = NET_OFF;
  char fail[400] = "";
  if((g_netHost || g_netJoin) && !net_startup()) snprintf(fail, sizeof(fail), "Windows networking failed to start.\nPlaying offline.");
  else if(g_netHost) {
    int port = *g_netHost ? atoi(g_netHost) : g_cfgPort;
    if(!net_host_listen(&net, port, g_netDelay))
      snprintf(fail, sizeof(fail), "Could not host: port %d is already in use (is another copy hosting?).\nPlaying offline.", port);
  } else if(g_netJoin) {
    SDL_SetWindowTitle(win, "Ultimate Mortal Kombat 3 - native - connecting ...");
    if(!net_join(&net, g_netJoin, snes, 10000))
      snprintf(fail, sizeof(fail), "Could not join the game at %s.\nNo answer from the host, or it runs a different ROM.\nPlaying offline.", g_netJoin);
    else if(!g_hiddenTest) {   // remember the host for the Join dialog
      snprintf(g_lastHost, sizeof(g_lastHost), "%s", g_netJoin);
      char* colon = strrchr(g_lastHost, ':');
      if(colon) *colon = 0;
      cfgSave();
    }
  }
  const bool guest = g_netJoin && net.state == NET_PLAYING;
  // the Multiplayer menu (Host a game / Join a game / Leave); adding the bar
  // takes its height from the picture, so give the window that height back
  void* hwnd = mp_attach(win, net.state != NET_OFF);
  if(hwnd) {
    SDL_SetWindowSize(win, 1024, 896);
    SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
  }
  if(fail[0]) {
    printf("online: %s\n", fail);
    if(hwnd && !g_hiddenTest) mp_message(hwnd, fail);
  }
  int menuCmd = 0;
  bool relaunch = false, testPosted = false;
  char relaunchArgs[200] = "";
  Resampler rs;
  rs_init(&rs, snes, audio ? have.freq : 48000);
  rs.console = g_consoleFilter;
  // keep about 50 ms of sound queued (the game loop below runs frames to hold it)
  const double target = (audio ? have.freq : 48000) * 0.050;
  uint32_t frame = 0;
  bool running = true, fullscreen = false;
  uint64_t freq = SDL_GetPerformanceFrequency(), last = SDL_GetPerformanceCounter();
  double acc = 0;
  while(running) {
    SDL_Event e;
    while(SDL_PollEvent(&e)) {
      if(e.type == SDL_QUIT) running = false;
      else if(e.type == SDL_KEYDOWN || e.type == SDL_KEYUP) {
        bool down = e.type == SDL_KEYDOWN;
        if(down && e.key.keysym.sym == SDLK_ESCAPE) running = false;
        if(down && e.key.keysym.sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT)) {
          fullscreen = !fullscreen;
          // no menu bar in fullscreen; it is put back before the window is restored so the size comes out right
          if(fullscreen) { SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP); mp_show_menu(hwnd, 0); }
          else { mp_show_menu(hwnd, 1); SDL_SetWindowFullscreen(win, 0); }
          continue;
        }
        if(down && e.key.keysym.sym == SDLK_F1 && net.state != NET_PLAYING) snes_reset(snes, false);  // a reset on one PC would desync
        if(down && e.key.keysym.sym == SDLK_F2) {
          rs.console = !rs.console;
          printf("console DAC filter %s\n", rs.console ? "on" : "off");
        }
      } else if(e.type == SDL_SYSWMEVENT) {
        int pl = 0, choice = 0;
        int c = mp_event_command(&e, &pl, &choice);   // a pick from the menu bar
        if(c == MP_TESTCMD) printf("window: menu command reached the game loop\n");
        else if(c == MP_CONTROLLER) {
          controls_choose(pl, choice == 0 ? SRC_AUTO : choice == 1 ? SRC_KEYBOARD : SRC_PAD, choice - 2);
          mp_refresh_controllers(hwnd);
          if(!g_hiddenTest) cfgSave();
        }
        else if(c) menuCmd = c;
      } else {
        controls_event(&e);  // controller plug / unplug
      }
    }
    if(controls_takeChanged()) mp_refresh_controllers(hwnd);   // a controller came or went
    if(menuCmd) {
      // an online game has to start the same way on both PCs, so Host / Join /
      // Leave restart the game with the matching arguments (after it has saved)
      int c = menuCmd;
      menuCmd = 0;
      if(c == MP_LEAVE) relaunch = true;
      else {
        mp_choice mc;
        if(mp_dialog(hwnd, c == MP_JOIN, g_cfgPort, g_cfgDelay, g_lastHost, &mc)) {
          choiceArgs(&mc, relaunchArgs, sizeof(relaunchArgs));
          relaunch = true;
        }
        last = SDL_GetPerformanceCounter();   // the dialog's time is not game time
        acc = 0;
      }
      if(relaunch) break;
    }
    if(g_hiddenTest) {
      // at frame 60: show the menus, then pick "Player 2 > Controller 1" through the real menu path
      if(hwnd && !testPosted && frame >= 60) { mp_post_testcmd(hwnd, g_virtualPads ? 1 : -1, 2); testPosted = true; }
      if(frame >= g_hiddenTest) { if(hwnd && g_virtualPads) mp_post_testcmd(hwnd, -1, 0); break; }
    }
    // Pacing. With a sound device, the audio clock sets the speed: a frame runs
    // whenever less than `target` is queued, so the game keeps exact speed and
    // pitch against the device and the queue can't drain or overflow. Without
    // one (or with --audio-old) a 60.0988 Hz timer paces it.
    const bool audioPaced = audio && !g_audioOld;
    uint64_t now = SDL_GetPerformanceCounter();
    acc += (double) (now - last) / freq;
    last = now;
    if(acc > 0.1) acc = 0.1;
    int ran = 0;
    while(ran < 4) {
      int queued = audio ? (int) (SDL_GetQueuedAudioSize(audio) / 4) : 0;
      if(audioPaced) {
        if(queued >= target) break;
      } else {
        if(acc < 1.0 / 60.0988 - 0.002) break;
        acc -= 1.0 / 60.0988;
      }
      // each SNES controller port reads its player's devices (Controllers menu, see controls.h);
      // online there is one player on this PC, so every chosen device drives our
      // side and the partner's buttons arrive over the network
      uint16_t local = bot ? botButtons(frame) : net.state == NET_PLAYING ? controls_everything() : controls_player(0);
      uint16_t p1 = local, p2 = controls_player(1);
      if(net.is_host && net.state == NET_HOST_WAITING) net_host_poll(&net, snes);   // only between frames
      if(net.state == NET_PLAYING && !net_next_frame(&net, local, &p1, &p2)) {
        if(!audioPaced) acc += 1.0 / 60.0988;   // give the frame's time back: it didn't run
        break;   // partner's input for this frame hasn't arrived; keep the window alive and retry
      }
      ran++;
      if(audio && queued == 0 && frame > 120) {
        underruns++;
        printf("audio underrun at frame %u (video frame %u)\n", frame, snes->frames);
      }
      applyButtons(snes, 1, p1);
      applyButtons(snes, 2, p2);
      uint64_t c0 = snes->cycles, n0 = g_nativeCycles;
      uint32_t vf0 = snes->frames;
      runFrame(snes, interp ? hookTrace : hookRecomp);
      net_after_frame(&net, snes);
      g_interpCycles += (snes->cycles - c0) - (g_nativeCycles - n0);
      // a DMA that swallows vblank makes one call run two video frames; on the
      // timer, charge the extra frame's time (audio pacing accounts for it itself)
      if(!audioPaced && snes->frames - vf0 > 1) acc -= (snes->frames - vf0 - 1) / 60.0988;
      frame++;
      if(audio && g_audioOld) {
        // the LakeSnes frontend's method, kept for comparison
        snes_setSamples(snes, samples, 800);
        if(queued <= 800 * 6) SDL_QueueAudio(audio, samples, 800 * 4);
        else drops++;
      } else if(audio) {
        int n = rs_pull(&rs, snes, 1.0, samples, 4096);
        SDL_QueueAudio(audio, samples, n * 4);
        static int minQueued = 1 << 30;
        static uint64_t sent = 0, t0 = 0, sent0 = 0;
        static uint32_t vfs = 0;
        if(frame > 120 && queued < minQueued) minQueued = queued;
        sent += n;
        if(frame % 600 == 0 && frame > 120) {
          uint64_t tn = SDL_GetPerformanceCounter();
          double secs = t0 ? (double) (tn - t0) / freq : 0;
          printf("audio queue: lowest %d (%.1f ms), target %.0f | %.3f video fps, %.1f samples/s\n",
                 minQueued, minQueued * 1000.0 / have.freq, target,
                 secs ? (snes->frames - vfs) / secs : 0, secs ? (sent - sent0) / secs : 0);
          minQueued = 1 << 30;
          t0 = tn; sent0 = sent; vfs = snes->frames;
        }
      }
      void* px;
      int pitch;
      if(SDL_LockTexture(tex, NULL, &px, &pitch) == 0) {
        snes_setPixels(snes, px);
        SDL_UnlockTexture(tex);
      }
      if(frame % 30 == 0 && !interp && net.state != NET_OFF) {
        char title[200];
        snprintf(title, sizeof(title), "Ultimate Mortal Kombat 3 - native - %s", net.status);
        SDL_SetWindowTitle(win, title);
      } else if(frame % 300 == 0 && !interp) {
        char title[128];
        uint64_t total = rc_icount + g_missRom + g_missRam;
        snprintf(title, sizeof(title), "Ultimate Mortal Kombat 3 - native (%.2f%% recompiled)", total ? 100.0 * rc_icount / total : 0.0);
        SDL_SetWindowTitle(win, title);
      }
    }
    if(!ran) SDL_Delay(1);  // in case vsync isn't honoured
    SDL_RenderClear(ren);
    SDL_Rect src = {0, 16, 512, 448};
    SDL_RenderCopy(ren, tex, &src, NULL);
    SDL_RenderPresent(ren);
  }
  if(net.state != NET_OFF) printf("online: %s, %u lockstep frames, %u desyncs, final RAM hash %08x\n", net.status, net.frame, net.desyncs, ramHash(snes));
  net_close(&net);
  if(!guest && !g_hiddenTest) saveSram(snes);   // a guest played the host's game: keep this PC's own save untouched
  printf("audio (%s): %u underruns, %u dropped blocks in %u frames\n",
         g_audioOld ? "old" : "new", underruns, drops, frame);
  if(!g_hiddenTest) {
    char path[1200];
    snprintf(path, sizeof(path), "%scoverage/play_%u.txt", g_base, (unsigned) time(NULL));
    covWrite(path);
  }
  SDL_Quit();
  if(relaunch) {   // everything is saved and the network port is free again
    char cmd[1500];
    if(g_romArg) snprintf(cmd, sizeof(cmd), "%s --rom \"%s\"", relaunchArgs, g_romArg);
    else snprintf(cmd, sizeof(cmd), "%s", relaunchArgs);
    mp_relaunch(cmd);
  }
  return 0;
}

int main(int argc, char** argv) {
  SDL_SetMainReady();
  char* base = SDL_GetBasePath();
  if(base) { snprintf(g_base, sizeof(g_base), "%s", base); SDL_free(base); }
  char romPath[1200] = "";
  const char* mode = "play";
  const char* importPath = NULL;
  uint32_t frames = 0;
  for(int i = 1; i < argc; i++) {
    if(!strcmp(argv[i], "--rom") && i + 1 < argc) { g_romArg = argv[++i]; snprintf(romPath, sizeof(romPath), "%s", g_romArg); }
    else if(!strcmp(argv[i], "--import") && i + 1 < argc) { mode = "import"; importPath = argv[++i]; }
    else if(!strcmp(argv[i], "--interp")) mode = "interp";
    else if(!strcmp(argv[i], "--bot")) mode = "bot";
    else if(!strcmp(argv[i], "--test-controls")) mode = "test-controls";
    else if(!strcmp(argv[i], "--shots")) g_shots = true;
    else if(!strcmp(argv[i], "--audio-old")) g_audioOld = true;
    else if(!strcmp(argv[i], "--no-console-filter")) g_consoleFilter = false;
    else if(!strcmp(argv[i], "--host")) g_netHost = (i + 1 < argc && argv[i + 1][0] != '-') ? argv[++i] : "";
    else if(!strcmp(argv[i], "--join") && i + 1 < argc) g_netJoin = argv[++i];
    else if(!strcmp(argv[i], "--delay") && i + 1 < argc) g_netDelay = atoi(argv[++i]);
    else if(!strcmp(argv[i], "--mp") && i + 1 < argc) g_mpStart = !strcmp(argv[++i], "join") ? MP_JOIN : MP_HOST;
    else if(!strcmp(argv[i], "--mp-selftest")) mode = "mp-selftest";
    else if(!strcmp(argv[i], "--find-hosts") && i + 1 < argc) { mode = "find-hosts"; frames = (uint32_t) atoi(argv[++i]); }
    else if(!strcmp(argv[i], "--hidden-test") && i + 1 < argc) g_hiddenTest = (uint32_t) atoi(argv[++i]);
    else if(!strcmp(argv[i], "--virtual-pads") && i + 1 < argc) g_virtualPads = atoi(argv[++i]);
    else if(!strcmp(argv[i], "--loopback")) net_loopback_only = true;
    else if(!strcmp(argv[i], "--nettest") && i + 3 < argc) {
      mode = "nettest";
      g_netJoin = argv[++i];   // role
      g_netHost = argv[++i];   // port or address
      frames = (uint32_t) atoi(argv[++i]);
    }
    else if((!strcmp(argv[i], "--trace") || !strcmp(argv[i], "--verify") || !strcmp(argv[i], "--bench") ||
             !strcmp(argv[i], "--wav") || !strcmp(argv[i], "--sprites")) && i + 1 < argc) {
      mode = argv[i] + 2;
      frames = (uint32_t) atoi(argv[++i]);
    }
  }
  // The exe is a windows-subsystem program (no console window). Headless
  // modes print to the console they were started from, if there is one.
  if(strcmp(mode, "play") && strcmp(mode, "interp") && strcmp(mode, "bot")) mp_console();
  else {   // umk3.log next to the exe: controllers found, online status, sound statistics
    char logPath[1200];
    snprintf(logPath, sizeof(logPath), "%sumk3.log", g_base);
    mp_logfile(logPath);
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  cfgLoad();
  if(g_netDelay < 1 || g_netDelay > 30) g_netDelay = g_cfgDelay;
  if(g_hiddenTest || !strcmp(mode, "nettest")) net_loopback_only = true;
  lan_loopback_only = net_loopback_only;
  if(!strcmp(mode, "find-hosts")) {
    char me[64];
    int rad = 0;
    lan_best_address(me, sizeof(me), &rad);
    printf("this PC: %s%s\n", me, rad ? " (Radmin VPN)" : "");
    if(lan_listen()) { printf("cannot listen for games (another copy is searching)\n"); return 1; }
    lan_game g[16];
    int n = 0;
    for(uint32_t t = 0; t < frames * 10; t++) { SDL_Delay(100); n = lan_poll(g, 16); }
    for(int k = 0; k < n; k++) printf("found: %s at %s:%d, %d of %d players\n", g[k].name, g[k].addr, g[k].port, g[k].joined, g[k].total);
    if(!n) printf("no games found\n");
    return 0;
  }
  if(!strcmp(mode, "mp-selftest")) return mp_selftest(g_cfgPort, g_cfgDelay);
  // the installer's step: check the player's ROM and copy it next to the exe
  if(!strcmp(mode, "import")) return importRom(importPath) ? 0 : 1;
  // The player's own ROM: next to the exe (installed copy), else the folder above (source tree).
  bool haveRom = false;
  if(romPath[0]) haveRom = loadRom(romPath);
  else {
    snprintf(romPath, sizeof(romPath), "%s" ROM_NAME, g_base);
    haveRom = loadRom(romPath);
    if(!haveRom) {
      snprintf(romPath, sizeof(romPath), "%s..\\" ROM_NAME, g_base);
      haveRom = loadRom(romPath);
    }
  }
  const bool playing = !strcmp(mode, "play") || !strcmp(mode, "interp") || !strcmp(mode, "bot");
  while(!haveRom && playing && !g_hiddenTest) {   // ask for it, as often as it takes
    char picked[1200];
    if(!mp_ask_rom(picked, sizeof(picked))) return 1;
    haveRom = importRom(picked);
    if(!haveRom) mp_message(NULL, "That file is not Ultimate Mortal Kombat 3 (USA).\nPick another file.");
  }
  if(!haveRom) return 1;
  net_rom_crc = ROM_CRC32;
  g_cov = calloc(1, (1u << 27) / 8);
  if(g_mpStart && !g_netHost && !g_netJoin && !strcmp(mode, "play")) {
    // "Host Online.bat" / "Join Online.bat": the dialog comes first, then the game starts online
    static char arg[96];
    mp_choice mc;
    if(mp_dialog(NULL, g_mpStart == MP_JOIN, g_cfgPort, g_cfgDelay, g_lastHost, &mc)) {
      char args[200];
      choiceArgs(&mc, args, sizeof(args));
      if(mc.mode == MP_HOST) {
        snprintf(arg, sizeof(arg), "%d", mc.port);
        g_netHost = arg;
        g_netDelay = mc.delay;
      } else {
        snprintf(arg, sizeof(arg), "%s", args + 7);   // after "--join "
        g_netJoin = arg;
      }
    }
  }
  if(!strcmp(mode, "nettest")) return modeNetTest(g_netJoin, g_netHost, frames);
  if(!strcmp(mode, "trace")) return modeTrace(frames);
  if(!strcmp(mode, "verify")) return modeVerify(frames);
  if(!strcmp(mode, "bench")) return modeBench(frames);
  if(!strcmp(mode, "sprites")) return modeSprites(frames);
  if(!strcmp(mode, "wav")) return modeWav(frames);
  if(!strcmp(mode, "test-controls")) return modeTestControls();
  return modePlay(!strcmp(mode, "interp"), !strcmp(mode, "bot"));
}
