// probe: research tool on top of the port (not part of the game).
// Runs a small script against the recompiled game with no window:
//
//   bot N                 run N frames with the autoplay bot on player 1
//   hold MASK N           run N frames holding SNES buttons MASK (hex, BTN_* bits) on player 1
//   hold2 M1 M2 N         same, both players
//   save FILE / load FILE save state
//   dump FILE             write the 128 KiB of work RAM
//   print ADDR LEN        hex dump of work RAM (ADDR 0-1ffff)
//   poke ADDR VAL / poke16 ADDR VAL
//   watch ADDR            report every change of that RAM byte with the instruction that made it
//   unwatch
//   utrace LO HI          log each (PC, m, x) in LO-HI (24-bit) the first time it runs, with registers
//   untrace
//   shot FILE             256x224 BMP
//   frame                 print the frame counter
//
// Build: see tools/probe.sh. Not shipped.
#define main umk3_game_main
#include "../src/main.c"
#undef main

static uint32_t g_frame;
static struct { uint32_t adr; uint8_t last; } g_watch[32];
static int g_nwatch;
static uint32_t g_tlo, g_thi;
static bool g_utrace;
static uint8_t* g_seen;   // bit per (24-bit pc, m, x)
static struct { uint8_t k; uint16_t pc, a, x, y, sp, dp; uint8_t db; bool m, xf, e; } g_prev;
static bool g_havePrev;
static int g_logged;

// indirect jumps: (pc, x) -> count
static bool g_ij;
static struct { uint32_t a24; uint16_t x, d; uint32_t n; } g_ijs[60000];
static int g_nij;

static uint8_t romByte(uint32_t a24) {
  uint8_t bank = a24 >> 16;
  uint16_t adr = a24 & 0xffff;
  if(bank == 0x7e || bank == 0x7f) return 0;
  // HiROM, 4 MiB (see tools/recomp.py)
  if(bank >= 0xc0 || (bank >= 0x40 && bank < 0x7e) || adr >= 0x8000)
    return g_rom[((uint32_t) (bank & 0x3f) << 16) | adr];
  return 0;
}

static bool hookProbe(Cpu* cpu) {
  Snes* snes = (Snes*) cpu->mem;
  if(g_ij) {
    uint32_t a24 = ((uint32_t) cpu->k << 16) | cpu->pc;
    uint8_t op = romByte(a24);
    if(op == 0x7c || op == 0xfc || op == 0x6c || op == 0xdc) {
      int i = 0;
      for(; i < g_nij; i++) if(g_ijs[i].a24 == a24 && g_ijs[i].x == cpu->x) break;
      if(i == g_nij && g_nij < 60000) { g_ijs[i].a24 = a24; g_ijs[i].x = cpu->x; g_ijs[i].d = cpu->dp; g_ijs[i].n = 0; g_nij++; }
      if(i < g_nij) g_ijs[i].n++;
    }
  }
  for(int i = 0; i < g_nwatch; i++) {
    uint8_t v = snes->ram[g_watch[i].adr];
    if(v != g_watch[i].last) {
      if(g_logged < 4000 && g_havePrev)
        printf("f%u $%05x %02x->%02x by %02x:%04x A=%04x X=%04x Y=%04x D=%04x DB=%02x m%d x%d\n", g_frame, g_watch[i].adr,
               g_watch[i].last, v, g_prev.k, g_prev.pc, g_prev.a, g_prev.x, g_prev.y, g_prev.dp, g_prev.db, g_prev.m, g_prev.xf);
      g_logged++;
      g_watch[i].last = v;
    }
  }
  uint32_t a24 = ((uint32_t) cpu->k << 16) | cpu->pc;
  if(g_utrace && a24 >= g_tlo && a24 <= g_thi) {
    uint32_t bit = (a24 << 2) | (cpu->mf ? 1 : 0) | (cpu->xf ? 2 : 0);
    if(!(g_seen[bit >> 3] & (1 << (bit & 7)))) {
      g_seen[bit >> 3] |= 1 << (bit & 7);
      printf("T f%u %02x:%04x m%d x%d A=%04x X=%04x Y=%04x D=%04x DB=%02x S=%04x\n", g_frame, cpu->k, cpu->pc,
             cpu->mf, cpu->xf, cpu->a, cpu->x, cpu->y, cpu->dp, cpu->db, cpu->sp);
    }
  }
  g_prev.k = cpu->k; g_prev.pc = cpu->pc; g_prev.a = cpu->a; g_prev.x = cpu->x; g_prev.y = cpu->y;
  g_prev.dp = cpu->dp; g_prev.db = cpu->db; g_prev.m = cpu->mf; g_prev.xf = cpu->xf;
  g_havePrev = true;
  return false;   // interpret: every instruction passes through here
}

static void step(Snes* snes, uint16_t p1, uint16_t p2) {
  applyButtons(snes, 1, p1);
  applyButtons(snes, 2, p2);
  bool slow = g_nwatch || g_utrace || g_ij;
  if(slow) for(int i = 0; i < g_nwatch; i++) g_watch[i].last = snes->ram[g_watch[i].adr];
  runFrame(snes, slow ? hookProbe : hookRecomp);
  g_frame++;
}

static void shot(Snes* snes, const char* path) {
  static uint8_t px[512 * 480 * 4];
  snes_setPixels(snes, px);
  SDL_Surface* s = SDL_CreateRGBSurfaceWithFormatFrom(px + 512 * 4 * 16, 512, 448, 32, 512 * 4, SDL_PIXELFORMAT_RGBX8888);
  SDL_Surface* h = SDL_CreateRGBSurfaceWithFormat(0, 256, 224, 32, SDL_PIXELFORMAT_RGBX8888);
  SDL_BlitScaled(s, NULL, h, NULL);
  SDL_SaveBMP(h, path);
  SDL_FreeSurface(h);
  SDL_FreeSurface(s);
}

int main(int argc, char** argv) {
  if(argc < 3) { printf("probe ROM SCRIPT\n"); return 1; }
  setvbuf(stdout, NULL, _IOFBF, 1 << 16);
  if(!loadRom(argv[1])) return 1;
  g_cov = calloc(1, (1u << 27) / 8);
  g_seen = calloc(1, (1u << 26) / 8);
  Snes* snes = newSnes();
  FILE* sf = fopen(argv[2], "r");
  if(!sf) { printf("no script %s\n", argv[2]); return 1; }
  static uint8_t st[1 << 20];
  char ln[512], cmd[64], s1[400];
  while(fgets(ln, sizeof(ln), sf)) {
    unsigned a = 0, b = 0, c = 0;
    if(sscanf(ln, "%63s", cmd) != 1 || cmd[0] == '#') continue;
    if(!strcmp(cmd, "bot") && sscanf(ln, "%*s %u", &a) == 1) {
      for(unsigned i = 0; i < a; i++) step(snes, botButtons(g_frame), 0);
    } else if(!strcmp(cmd, "hold") && sscanf(ln, "%*s %x %u", &a, &b) == 2) {
      for(unsigned i = 0; i < b; i++) step(snes, (uint16_t) a, 0);
    } else if(!strcmp(cmd, "hold2") && sscanf(ln, "%*s %x %x %u", &a, &b, &c) == 3) {
      for(unsigned i = 0; i < c; i++) step(snes, (uint16_t) a, (uint16_t) b);
    } else if(!strcmp(cmd, "save") && sscanf(ln, "%*s %399s", s1) == 1) {
      int n = snes_saveState(snes, st);
      FILE* f = fopen(s1, "wb");
      fwrite(&g_frame, 4, 1, f);
      fwrite(st, 1, n, f);
      fclose(f);
    } else if(!strcmp(cmd, "load") && sscanf(ln, "%*s %399s", s1) == 1) {
      FILE* f = fopen(s1, "rb");
      if(!f) { printf("no state %s\n", s1); return 1; }
      fread(&g_frame, 4, 1, f);
      int n = (int) fread(st, 1, sizeof(st), f);
      fclose(f);
      snes_loadState(snes, st, n);
    } else if(!strcmp(cmd, "dump") && sscanf(ln, "%*s %399s", s1) == 1) {
      FILE* f = fopen(s1, "wb");
      fwrite(snes->ram, 1, 0x20000, f);
      fclose(f);
    } else if(!strcmp(cmd, "print") && sscanf(ln, "%*s %x %x", &a, &b) == 2) {
      for(unsigned i = 0; i < b; i++) printf("%s%02x", i % 16 ? " " : i ? "\n" : "", snes->ram[(a + i) & 0x1ffff]);
      printf("\n");
    } else if(!strcmp(cmd, "poke") && sscanf(ln, "%*s %x %x", &a, &b) == 2) {
      snes->ram[a & 0x1ffff] = (uint8_t) b;
    } else if(!strcmp(cmd, "poke16") && sscanf(ln, "%*s %x %x", &a, &b) == 2) {
      snes->ram[a & 0x1ffff] = (uint8_t) b;
      snes->ram[(a + 1) & 0x1ffff] = (uint8_t) (b >> 8);
    } else if(!strcmp(cmd, "watch") && sscanf(ln, "%*s %x", &a) == 1 && g_nwatch < 32) {
      g_watch[g_nwatch++].adr = a & 0x1ffff;
    } else if(!strcmp(cmd, "unwatch")) {
      g_nwatch = 0;
    } else if(!strcmp(cmd, "utrace") && sscanf(ln, "%*s %x %x", &a, &b) == 2) {
      g_tlo = a; g_thi = b; g_utrace = true;
    } else if(!strcmp(cmd, "untrace")) {
      g_utrace = false;
    } else if(!strcmp(cmd, "shot") && sscanf(ln, "%*s %399s", s1) == 1) {
      shot(snes, s1);
    } else if(!strcmp(cmd, "ijlog")) {
      g_ij = true;
      g_nij = 0;
    } else if(!strcmp(cmd, "ijdump")) {
      g_ij = false;
      for(int i = 0; i < g_nij; i++)
        printf("IJ %06x op%02x X=%04x D=%04x n=%u\n", g_ijs[i].a24, romByte(g_ijs[i].a24), g_ijs[i].x, g_ijs[i].d, g_ijs[i].n);
    } else if(!strcmp(cmd, "frame")) {
      printf("frame %u\n", g_frame);
    } else {
      printf("? %s", ln);
    }
    fflush(stdout);
  }
  fflush(stdout);
  return 0;
}
