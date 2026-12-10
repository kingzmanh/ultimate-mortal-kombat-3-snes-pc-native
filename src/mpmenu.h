// The menu bar on the game window: Multiplayer (Host and Join dialogs) and
// Controllers (which device each player uses).
// All the Win32 work is in mpmenu.c; window handles pass through as void*.
#pragma once
#include <SDL.h>

enum { MP_NONE, MP_HOST, MP_JOIN, MP_LEAVE, MP_CONTROLLER, MP_TESTCMD };
typedef struct { int mode, port, delay; char addr[64]; } mp_choice;

// puts the Multiplayer menu on the SDL window; returns its window handle, or
// NULL when there is no real window (headless video driver)
void* mp_attach(SDL_Window* win, int online);
void  mp_show_menu(void* hwnd, int show);        // fullscreen hides the bar
// MP_HOST / MP_JOIN / MP_LEAVE / MP_CONTROLLER when a menu item was picked, else 0.
// For MP_CONTROLLER: *player = 0 / 1, *choice = 0 automatic, 1 keyboard, 2 + slot = that controller
int   mp_event_command(const SDL_Event* e, int* player, int* choice);
void  mp_refresh_controllers(void* hwnd);        // rebuild the Controllers menu (a pad came or went, or a choice changed)
// shows the Host (join = 0) or Join (join = 1) dialog; returns 1 and fills
// *out when the player confirmed, 0 when they cancelled
int   mp_dialog(void* owner, int join, int port, int delay, const char* last_host, mp_choice* out);
void  mp_message(void* owner, const char* text);
int   mp_ask_rom(char* out, int n);              // "pick your ROM" box and file picker; 0 = cancelled
int   mp_relaunch(const char* args);             // start this exe again with other arguments
void  mp_console(void);                          // headless modes: print to the console we were started from
void  mp_logfile(const char* path);              // play mode: print to this file when there is nowhere else
// tests, nothing shown on screen
void  mp_post_testcmd(void* hwnd, int player, int choice);   // prints the menus, then posts that Controllers pick (player < 0: none)
int   mp_selftest(int port, int delay);
