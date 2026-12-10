#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "controls.h"

// SNES button bits, the order LakeSnes' snes_setButtonState uses
enum { BTN_B = 0, BTN_Y, BTN_SELECT, BTN_START, BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_A, BTN_X, BTN_L, BTN_R };

InputSource g_playerInput[2] = {
  {SRC_AUTO, 0},  // player 1: keyboard + first free controller
  {SRC_AUTO, 0},  // player 2: next free controller
};

#define STICK_DEADZONE 16000

// Controller slots. A controller keeps its slot until it is unplugged, and a
// new one takes the lowest empty slot, so "Controller 2" stays the same pad
// when another one comes or goes.
static SDL_GameController* pads[CONTROLS_MAX_PADS];
static bool changed;

static void addPad(int deviceIndex) {
  if(!SDL_IsGameController(deviceIndex)) return;
  SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(deviceIndex);
  int slot = -1;
  for(int i = CONTROLS_MAX_PADS - 1; i >= 0; i--) {
    if(!pads[i]) slot = i;
    else if(SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == id) return;  // already open (ADDED also fires for pads present at start)
  }
  if(slot < 0) return;
  SDL_GameController* gc = SDL_GameControllerOpen(deviceIndex);
  if(!gc) return;
  pads[slot] = gc;
  changed = true;
  printf("controller %d connected: %s\n", slot + 1, SDL_GameControllerName(gc));
}

static void removePad(SDL_JoystickID id) {
  for(int i = 0; i < CONTROLS_MAX_PADS; i++) {
    if(!pads[i] || SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) != id) continue;
    printf("controller %d disconnected\n", i + 1);
    SDL_GameControllerClose(pads[i]);
    pads[i] = NULL;
    changed = true;
    return;
  }
}

void controls_init(void) {
  for(int i = 0; i < SDL_NumJoysticks(); i++) addPad(i);
}

void controls_event(const SDL_Event* e) {
  if(e->type == SDL_CONTROLLERDEVICEADDED) addPad(e->cdevice.which);
  else if(e->type == SDL_CONTROLLERDEVICEREMOVED) removePad(e->cdevice.which);
}

bool controls_takeChanged(void) {
  bool c = changed;
  changed = false;
  return c;
}

int controls_padCount(void) {
  int n = 0;
  for(int i = 0; i < CONTROLS_MAX_PADS; i++) n += pads[i] != NULL;
  return n;
}

const char* controls_padName(int slot) {
  if(slot < 0 || slot >= CONTROLS_MAX_PADS || !pads[slot]) return NULL;
  const char* name = SDL_GameControllerName(pads[slot]);
  return name ? name : "controller";
}

static int firstFreePad(int taken) {
  for(int i = 0; i < CONTROLS_MAX_PADS; i++) if(pads[i] && i != taken) return i;
  return -1;
}

void controls_resolve(int player, bool* keyboard, int* pad) {
  const InputSource a = g_playerInput[0], b = g_playerInput[1];
  bool kb1 = false, kb2 = b.kind == SRC_KEYBOARD;
  int pad1 = -1, pad2 = b.kind == SRC_PAD ? b.pad : -1;
  if(a.kind == SRC_KEYBOARD) kb1 = true;
  else if(a.kind == SRC_PAD) pad1 = a.pad;
  else {               // automatic: the keyboard and the first controller player 2 did not pick
    kb1 = !kb2;
    pad1 = firstFreePad(pad2);
  }
  if(b.kind == SRC_AUTO) pad2 = firstFreePad(pad1);   // automatic: the next controller
  if(keyboard) *keyboard = player ? kb2 : kb1;
  if(pad) *pad = player ? pad2 : pad1;
}

void controls_choose(int player, InputKind kind, int pad) {
  if(player < 0 || player > 1) return;
  if(kind == SRC_PAD && (pad < 0 || pad >= CONTROLS_MAX_PADS)) return;
  InputSource* me = &g_playerInput[player];
  InputSource* other = &g_playerInput[!player];
  me->kind = kind;
  me->pad = kind == SRC_PAD ? pad : 0;
  // one device, one player: the other player goes back to automatic
  if(kind != SRC_AUTO && other->kind == kind && (kind == SRC_KEYBOARD || other->pad == pad)) {
    other->kind = SRC_AUTO;
    other->pad = 0;
  }
}

void controls_toText(int player, char* out, size_t n) {
  const InputSource* s = &g_playerInput[player & 1];
  if(s->kind == SRC_KEYBOARD) snprintf(out, n, "keyboard");
  else if(s->kind == SRC_PAD) snprintf(out, n, "controller %d", s->pad + 1);
  else snprintf(out, n, "auto");
}

void controls_fromText(int player, const char* text) {
  while(*text == ' ' || *text == '\t') text++;
  if(!strncmp(text, "keyboard", 8)) controls_choose(player, SRC_KEYBOARD, 0);
  else if(!strncmp(text, "controller", 10)) {
    int k = atoi(text + 10);
    if(k >= 1 && k <= CONTROLS_MAX_PADS) controls_choose(player, SRC_PAD, k - 1);
  } else if(!strncmp(text, "auto", 4)) controls_choose(player, SRC_AUTO, 0);
}

static uint16_t keyboardButtons(void) {
  // by key position (scancode), so it works on any keyboard layout
  static const struct { SDL_Scancode key; int button; } map[] = {
    {SDL_SCANCODE_Z, BTN_B}, {SDL_SCANCODE_X, BTN_A}, {SDL_SCANCODE_A, BTN_Y}, {SDL_SCANCODE_S, BTN_X},
    {SDL_SCANCODE_D, BTN_L}, {SDL_SCANCODE_C, BTN_R}, {SDL_SCANCODE_RSHIFT, BTN_SELECT},
    {SDL_SCANCODE_RETURN, BTN_START}, {SDL_SCANCODE_UP, BTN_UP}, {SDL_SCANCODE_DOWN, BTN_DOWN},
    {SDL_SCANCODE_LEFT, BTN_LEFT}, {SDL_SCANCODE_RIGHT, BTN_RIGHT},
  };
  const Uint8* k = SDL_GetKeyboardState(NULL);
  // Alt+Enter toggles fullscreen; don't let it press Start too
  bool alt = k[SDL_SCANCODE_LALT] || k[SDL_SCANCODE_RALT];
  uint16_t m = 0;
  for(size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
    if(k[map[i].key] && !(alt && map[i].button == BTN_START)) m |= 1 << map[i].button;
  }
  return m;
}

static uint16_t padButtons(SDL_GameController* gc) {
  // SNES layout by position: bottom = B, right = A, left = Y, top = X
  static const struct { SDL_GameControllerButton pad; int button; } map[] = {
    {SDL_CONTROLLER_BUTTON_A, BTN_B}, {SDL_CONTROLLER_BUTTON_B, BTN_A},
    {SDL_CONTROLLER_BUTTON_X, BTN_Y}, {SDL_CONTROLLER_BUTTON_Y, BTN_X},
    {SDL_CONTROLLER_BUTTON_BACK, BTN_SELECT}, {SDL_CONTROLLER_BUTTON_START, BTN_START},
    {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, BTN_L}, {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, BTN_R},
    {SDL_CONTROLLER_BUTTON_DPAD_UP, BTN_UP}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, BTN_DOWN},
    {SDL_CONTROLLER_BUTTON_DPAD_LEFT, BTN_LEFT}, {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, BTN_RIGHT},
  };
  uint16_t m = 0;
  for(size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
    if(SDL_GameControllerGetButton(gc, map[i].pad)) m |= 1 << map[i].button;
  }
  // left stick doubles as the D-pad
  int x = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
  int y = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTY);
  if(x < -STICK_DEADZONE) m |= 1 << BTN_LEFT;
  if(x > STICK_DEADZONE) m |= 1 << BTN_RIGHT;
  if(y < -STICK_DEADZONE) m |= 1 << BTN_UP;
  if(y > STICK_DEADZONE) m |= 1 << BTN_DOWN;
  return m;
}

// a real SNES pad's rocker can't press opposite directions at once
static uint16_t clean(uint16_t m) {
  if((m & (1 << BTN_LEFT)) && (m & (1 << BTN_RIGHT))) m &= ~((1 << BTN_LEFT) | (1 << BTN_RIGHT));
  if((m & (1 << BTN_UP)) && (m & (1 << BTN_DOWN))) m &= ~((1 << BTN_UP) | (1 << BTN_DOWN));
  return m;
}

static uint16_t rawPlayer(int player) {
  bool kb;
  int pad;
  controls_resolve(player, &kb, &pad);
  uint16_t m = kb ? keyboardButtons() : 0;
  if(pad >= 0 && pad < CONTROLS_MAX_PADS && pads[pad]) m |= padButtons(pads[pad]);
  return m;
}

uint16_t controls_player(int player) { return clean(rawPlayer(player & 1)); }

uint16_t controls_everything(void) { return clean(rawPlayer(0) | rawPlayer(1)); }
