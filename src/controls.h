// Player input: which device drives which SNES controller port.
//
// Each player has a choice (Controllers menu, saved in settings.ini):
//   automatic   player 1: the keyboard plus the first free controller
//               player 2: the next free controller
//   keyboard
//   controller N (the Nth controller slot; two pads of the same model are
//               two different slots, so both players can use the same kind)
// A device belongs to one player: picking it for one player puts the other
// one back on automatic.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <SDL.h>

#define CONTROLS_MAX_PADS 8

typedef enum { SRC_AUTO, SRC_KEYBOARD, SRC_PAD } InputKind;

typedef struct InputSource {
  InputKind kind;
  int pad;  // SRC_PAD: controller slot, 0 = "Controller 1"
} InputSource;

extern InputSource g_playerInput[2];  // [0] = SNES port 1, [1] = SNES port 2

void controls_init(void);                     // opens controllers already plugged in
void controls_event(const SDL_Event* e);      // controller plug/unplug
bool controls_takeChanged(void);              // true once after a controller came or went
uint16_t controls_player(int player);         // SNES button mask (bit = BTN_*) of player 0 / 1
uint16_t controls_everything(void);           // online: every chosen device drives this PC's own player
void controls_choose(int player, InputKind kind, int pad);
// what a player really uses right now (pad = -1: no controller)
void controls_resolve(int player, bool* keyboard, int* pad);
int controls_padCount(void);                  // connected controllers
const char* controls_padName(int slot);       // NULL: nothing in that slot
// settings.ini text: "auto", "keyboard", "controller 2"
void controls_toText(int player, char* out, size_t n);
void controls_fromText(int player, const char* text);
