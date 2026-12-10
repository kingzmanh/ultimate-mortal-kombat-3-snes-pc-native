// Runtime support included by every generated bank_XX.c file.
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "snes.h"
#include "rc_helpers.h"

typedef bool (*RcChunkFn)(Cpu* cpu);

extern const RcChunkFn* const rc_banks[256];
extern const int rc_insn_count;
extern uint64_t rc_icount;      // instructions run as recompiled code

// m | x << 1, the flag state an instruction was decoded with
#define RC_KEY(cpu) ((cpu)->mf | ((cpu)->xf << 1))

// A chunk returns to snes_runFrame at every point where the interpreter
// would see something other than "fetch the next opcode": a pending
// interrupt, WAI/STP, or the vblank/frame edge that ends its loops.
#define RC_ENTER() \
  Snes* const rc_s = (Snes*) cpu->mem; \
  const bool rc_v0 = rc_s->inVblank; \
  const uint32_t rc_f0 = rc_s->frames

#define RC_CHECK() \
  rc_icount++; \
  if(cpu->intWanted | cpu->waiting | cpu->stopped | (rc_s->inVblank != rc_v0) | (rc_s->frames != rc_f0)) return true
