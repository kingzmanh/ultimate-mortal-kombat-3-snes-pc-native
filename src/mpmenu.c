// The Multiplayer menu: Host and Join dialogs. Choosing one restarts the game
// in online mode (see main.c).
#include <SDL.h>
#include <SDL_syswm.h>
#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <string.h>
#include "../res/resource.h"
#include "lan.h"
#include "controls.h"
#include "mpmenu.h"

#define IDM_TESTCMD 2999

static mp_choice ch;
static char last_host[64];
static int edited;
static HMENU menubar, ctlmenu;

static INT_PTR CALLBACK host_proc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
  (void) lp;
  switch(msg) {
    case WM_INITDIALOG: {
      char a[64];
      int radmin = 0;
      lan_best_address(a, sizeof a, &radmin);
      SetDlgItemText(d, IDC_ADDR, a);
      SetDlgItemText(d, IDC_NOTE, radmin ? "Radmin VPN found: your partner will see this game in the Join list."
                                         : "No Radmin VPN found: this is your network address. A partner on another network needs Radmin VPN or a forwarded TCP port.");
      SetDlgItemInt(d, IDC_PORT, ch.port, FALSE);
      SetDlgItemInt(d, IDC_DELAY, ch.delay, FALSE);
      return TRUE;
    }
    case WM_COMMAND:
      if(LOWORD(wp) == IDC_COPY) {
        char a[64];
        GetDlgItemText(d, IDC_ADDR, a, sizeof a);
        if(OpenClipboard(d)) {
          EmptyClipboard();
          HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, strlen(a) + 1);
          memcpy(GlobalLock(g), a, strlen(a) + 1);
          GlobalUnlock(g);
          SetClipboardData(CF_TEXT, g);
          CloseClipboard();
        }
        return TRUE;
      }
      if(LOWORD(wp) == IDOK) {
        int port = (int) GetDlgItemInt(d, IDC_PORT, NULL, FALSE), delay = (int) GetDlgItemInt(d, IDC_DELAY, NULL, FALSE);
        if(port < 1 || port > 65535) { MessageBox(d, "The port must be between 1 and 65535.", "Host a game", MB_OK); return TRUE; }
        ch.mode = MP_HOST;
        ch.port = port;
        ch.delay = delay < 1 ? 1 : delay > 30 ? 30 : delay;
        EndDialog(d, 1);
        return TRUE;
      }
      if(LOWORD(wp) == IDCANCEL) { EndDialog(d, 0); return TRUE; }
      break;
  }
  return FALSE;
}

static lan_game found[16];
static int nfound;
static INT_PTR CALLBACK join_proc(HWND d, UINT msg, WPARAM wp, LPARAM lp) {
  (void) lp;
  switch(msg) {
    case WM_INITDIALOG:
      SetDlgItemText(d, IDC_ADDR, last_host);
      SetDlgItemInt(d, IDC_PORT, ch.port, FALSE);
      edited = 0;
      nfound = 0;
      if(lan_listen()) SetDlgItemText(d, IDC_FOUND, "Games found: (search not available - another copy is already searching)");
      SetTimer(d, 1, 300, NULL);
      return TRUE;
    case WM_TIMER: {
      lan_game g[16];
      int n = lan_poll(g, 16);
      int changed = n != nfound;
      for(int i = 0; i < n && !changed; i++)
        if(strcmp(g[i].addr, found[i].addr) || g[i].port != found[i].port || g[i].joined != found[i].joined) changed = 1;
      if(changed) {
        int sel = (int) SendDlgItemMessage(d, IDC_LIST, LB_GETCURSEL, 0, 0);
        SendDlgItemMessage(d, IDC_LIST, LB_RESETCONTENT, 0, 0);
        for(int i = 0; i < n; i++) {
          char t[160];
          snprintf(t, sizeof t, "%s  -  %s%s  -  %d of %d players", g[i].name, g[i].addr, g[i].radmin ? " (Radmin)" : "", g[i].joined, g[i].total);
          SendDlgItemMessage(d, IDC_LIST, LB_ADDSTRING, 0, (LPARAM) t);
        }
        memcpy(found, g, sizeof g);
        nfound = n;
        if(n) {
          if(sel < 0 || sel >= n) sel = 0;
          SendDlgItemMessage(d, IDC_LIST, LB_SETCURSEL, sel, 0);
          if(!edited) { SetDlgItemText(d, IDC_ADDR, found[sel].addr); SetDlgItemInt(d, IDC_PORT, found[sel].port, FALSE); }
        }
      }
      return TRUE;
    }
    case WM_COMMAND:
      if(LOWORD(wp) == IDC_LIST && HIWORD(wp) == LBN_SELCHANGE) {
        int sel = (int) SendDlgItemMessage(d, IDC_LIST, LB_GETCURSEL, 0, 0);
        if(sel >= 0 && sel < nfound) { SetDlgItemText(d, IDC_ADDR, found[sel].addr); SetDlgItemInt(d, IDC_PORT, found[sel].port, FALSE); edited = 0; }
        return TRUE;
      }
      if(LOWORD(wp) == IDC_LIST && HIWORD(wp) == LBN_DBLCLK) { PostMessage(d, WM_COMMAND, IDOK, 0); return TRUE; }
      if(LOWORD(wp) == IDC_ADDR && HIWORD(wp) == EN_CHANGE && GetFocus() == GetDlgItem(d, IDC_ADDR)) { edited = 1; return TRUE; }
      if(LOWORD(wp) == IDOK) {
        char a[64];
        GetDlgItemText(d, IDC_ADDR, a, sizeof a);
        int port = (int) GetDlgItemInt(d, IDC_PORT, NULL, FALSE);
        if(!a[0] || strchr(a, ' ') || strchr(a, '"')) {
          MessageBox(d, "Type the host's address, or wait for the game to appear in the list.", "Join a game", MB_OK);
          return TRUE;
        }
        if(port < 1 || port > 65535) { MessageBox(d, "The port must be between 1 and 65535.", "Join a game", MB_OK); return TRUE; }
        ch.mode = MP_JOIN;
        ch.port = port;
        snprintf(ch.addr, sizeof ch.addr, "%s", a);
        KillTimer(d, 1);
        lan_listen_stop();
        EndDialog(d, 1);
        return TRUE;
      }
      if(LOWORD(wp) == IDCANCEL) { KillTimer(d, 1); lan_listen_stop(); EndDialog(d, 0); return TRUE; }
      break;
  }
  return FALSE;
}

static void prepare(int port, int delay, const char* lasthost) {
  memset(&ch, 0, sizeof ch);
  ch.port = port;
  ch.delay = delay;
  snprintf(last_host, sizeof last_host, "%s", lasthost ? lasthost : "");
}

int mp_dialog(void* owner, int join, int port, int delay, const char* lasthost, mp_choice* out) {
  prepare(port, delay, lasthost);
  INT_PTR r = DialogBoxParam(GetModuleHandle(NULL), MAKEINTRESOURCE(join ? IDD_JOIN : IDD_HOST), (HWND) owner, join ? join_proc : host_proc, 0);
  if(r != 1) return 0;
  *out = ch;
  return 1;
}

static HMENU build_menu(int online) {
  HMENU bar = CreateMenu(), mp = CreatePopupMenu();
  AppendMenu(mp, MF_STRING, IDM_HOST, "&Host a game...");
  AppendMenu(mp, MF_STRING, IDM_JOIN, "&Join a game...");
  if(online) { AppendMenu(mp, MF_SEPARATOR, 0, NULL); AppendMenu(mp, MF_STRING, IDM_LEAVE, "&Leave and play offline"); }
  AppendMenu(bar, MF_POPUP, (UINT_PTR) mp, "&Multiplayer");
  ctlmenu = CreatePopupMenu();
  AppendMenu(bar, MF_POPUP, (UINT_PTR) ctlmenu, "&Controllers");
  return bar;
}

// "keyboard + Controller 1 (Xbox One Controller)" - what a player uses right now
static void describe(int player, char* out, size_t n) {
  bool kb;
  int pad;
  controls_resolve(player, &kb, &pad);
  const char* name = controls_padName(pad);
  if(name) snprintf(out, n, "%sController %d (%s)", kb ? "keyboard + " : "", pad + 1, name);
  else if(kb) snprintf(out, n, "keyboard");
  else if(g_playerInput[player].kind == SRC_PAD) snprintf(out, n, "Controller %d (not connected)", g_playerInput[player].pad + 1);
  else snprintf(out, n, "no controller");
}

void mp_refresh_controllers(void* hwnd) {
  if(!ctlmenu) return;
  while(GetMenuItemCount(ctlmenu) > 0) DeleteMenu(ctlmenu, 0, MF_BYPOSITION);   // submenus go with their item
  for(int pl = 0; pl < 2; pl++) {
    const InputSource cur = g_playerInput[pl];
    const UINT base = IDM_CTRL + pl * 32;
    HMENU sub = CreatePopupMenu();
    AppendMenu(sub, MF_STRING | (cur.kind == SRC_AUTO ? MF_CHECKED : 0), base + 0,
               pl ? "Automatic: the next free controller" : "Automatic: keyboard + the first free controller");
    AppendMenu(sub, MF_STRING | (cur.kind == SRC_KEYBOARD ? MF_CHECKED : 0), base + 1, "Keyboard");
    AppendMenu(sub, MF_SEPARATOR, 0, NULL);
    int shown = 0;
    for(int k = 0; k < CONTROLS_MAX_PADS; k++) {
      const char* name = controls_padName(k);
      bool mine = cur.kind == SRC_PAD && cur.pad == k;
      if(!name && !mine) continue;
      char t[200];
      snprintf(t, sizeof t, "Controller %d: %s", k + 1, name ? name : "(not connected)");
      AppendMenu(sub, MF_STRING | (mine ? MF_CHECKED : 0), base + 2 + k, t);
      shown++;
    }
    if(!shown) AppendMenu(sub, MF_STRING | MF_GRAYED, 0, "(no controller connected)");
    char now[160], label[200];
    describe(pl, now, sizeof now);
    snprintf(label, sizeof label, "Player &%d:  %s", pl + 1, now);
    AppendMenu(ctlmenu, MF_POPUP, (UINT_PTR) sub, label);
  }
  AppendMenu(ctlmenu, MF_SEPARATOR, 0, NULL);
  AppendMenu(ctlmenu, MF_STRING | MF_GRAYED, 0, "Online: both choices control your own player");
  if(hwnd) DrawMenuBar((HWND) hwnd);
}

void* mp_attach(SDL_Window* win, int online) {
  SDL_SysWMinfo info;
  SDL_VERSION(&info.version);
  if(!SDL_GetWindowWMInfo(win, &info) || info.subsystem != SDL_SYSWM_WINDOWS) return NULL;
  HWND hwnd = info.info.win.window;
  menubar = build_menu(online);
  mp_refresh_controllers(NULL);
  if(!SetMenu(hwnd, menubar)) return NULL;
  SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);   // menu picks arrive as WM_COMMAND through SDL's event queue
  return hwnd;
}

void mp_show_menu(void* hwnd, int show) {
  if(hwnd && menubar) SetMenu((HWND) hwnd, show ? menubar : NULL);
}

int mp_event_command(const SDL_Event* e, int* player, int* choice) {
  if(e->type != SDL_SYSWMEVENT || !e->syswm.msg || e->syswm.msg->subsystem != SDL_SYSWM_WINDOWS) return 0;
  if(e->syswm.msg->msg.win.msg != WM_COMMAND || e->syswm.msg->msg.win.lParam != 0) return 0;
  int id = LOWORD(e->syswm.msg->msg.win.wParam);
  if(id >= IDM_CTRL && id < IDM_CTRL + 64) {
    *player = (id - IDM_CTRL) / 32;
    *choice = (id - IDM_CTRL) % 32;
    return MP_CONTROLLER;
  }
  switch(id) {
    case IDM_HOST: return MP_HOST;
    case IDM_JOIN: return MP_JOIN;
    case IDM_LEAVE: return MP_LEAVE;
    case IDM_TESTCMD: return MP_TESTCMD;
  }
  return 0;
}

void mp_message(void* owner, const char* text) {
  MessageBox((HWND) owner, text, "Ultimate Mortal Kombat 3 - online play", MB_OK | MB_ICONWARNING);
}

int mp_ask_rom(char* out, int n) {
  if(MessageBox(NULL, "Ultimate Mortal Kombat 3 needs your own game ROM.\n\n"
                      "Pick your Ultimate Mortal Kombat 3 (USA) ROM file (.sfc or .smc).\n"
                      "It is checked and copied into the game folder.", "Ultimate Mortal Kombat 3", MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return 0;
  OPENFILENAME o = {sizeof o};
  out[0] = 0;
  o.lpstrFilter = "SNES ROM (*.sfc;*.smc)\0*.sfc;*.smc\0All files\0*.*\0";
  o.lpstrFile = out;
  o.nMaxFile = n;
  o.lpstrTitle = "Pick your Ultimate Mortal Kombat 3 (USA) ROM";
  o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
  return GetOpenFileName(&o) ? 1 : 0;
}

int mp_relaunch(const char* args) {
  char exe[MAX_PATH], cmd[2048];
  GetModuleFileName(NULL, exe, sizeof exe);
  snprintf(cmd, sizeof cmd, "\"%s\" %s", exe, args);
  STARTUPINFO si = {sizeof si};
  PROCESS_INFORMATION pi;
  if(!CreateProcess(NULL, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return 0;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return 1;
}

// The exe is a windows-subsystem program (no console window of its own).
static bool has_stdout(void) {   // true when output already goes to a file, pipe or console
  HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
  return h && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}

void mp_console(void) {
  if(has_stdout()) return;
  if(AttachConsole(ATTACH_PARENT_PROCESS)) {
    freopen("CONOUT$", "w", stdout);
    freopen("CONOUT$", "w", stderr);
  }
}

// play mode started by double-click: what the game prints goes to a log file
void mp_logfile(const char* path) {
  if(has_stdout()) return;
  if(freopen(path, "w", stdout)) setvbuf(stdout, NULL, _IONBF, 0);
}

// ---- tests (nothing is shown: the dialogs are created but never made visible)
static void dump_menu(HMENU m, int depth) {
  int n = GetMenuItemCount(m);
  for(int i = 0; i < n; i++) {
    char t[240] = "";
    MENUITEMINFO mi = {sizeof mi};
    mi.fMask = MIIM_STATE | MIIM_SUBMENU | MIIM_FTYPE | MIIM_STRING;
    mi.dwTypeData = t;
    mi.cch = sizeof t;
    GetMenuItemInfo(m, i, TRUE, &mi);
    if(mi.fType & MFT_SEPARATOR) continue;
    printf("  %*s%s %s%s\n", depth * 2, "", mi.fState & MFS_CHECKED ? "[x]" : "   ", t, mi.fState & MFS_GRAYED ? "  (grey)" : "");
    if(mi.hSubMenu) dump_menu(mi.hSubMenu, depth + 1);
  }
}

void mp_post_testcmd(void* hwnd, int player, int choice) {
  HMENU m = GetMenu((HWND) hwnd);
  RECT r = {0};
  GetClientRect((HWND) hwnd, &r);
  printf("window: menu bar %s, client area %ldx%ld\n", m ? "attached" : "MISSING", r.right, r.bottom);
  if(m) dump_menu(m, 0);
  PostMessage((HWND) hwnd, WM_COMMAND, IDM_TESTCMD, 0);
  if(player >= 0) PostMessage((HWND) hwnd, WM_COMMAND, IDM_CTRL + player * 32 + choice, 0);
}

int mp_selftest(int port, int delay) {
  int bad = 0;
  char a[64], note[240];
  prepare(port, delay, "");
  HWND d = CreateDialogParam(GetModuleHandle(NULL), MAKEINTRESOURCE(IDD_HOST), NULL, host_proc, 0);
  if(!d) { printf("host dialog: could not be created (error %lu)\n", GetLastError()); return 1; }
  GetDlgItemText(d, IDC_ADDR, a, sizeof a);
  GetDlgItemText(d, IDC_NOTE, note, sizeof note);
  printf("host dialog: address %s, port %u, delay %u\n  note: %s\n", a, GetDlgItemInt(d, IDC_PORT, NULL, FALSE), GetDlgItemInt(d, IDC_DELAY, NULL, FALSE), note);
  SendMessage(d, WM_COMMAND, IDOK, 0);
  printf("  Host pressed: mode %d (1 = host), port %d, delay %d\n", ch.mode, ch.port, ch.delay);
  if(ch.mode != MP_HOST || ch.port != port || ch.delay != delay || !a[0]) bad = 1;
  DestroyWindow(d);

  prepare(port, delay, "");
  d = CreateDialogParam(GetModuleHandle(NULL), MAKEINTRESOURCE(IDD_JOIN), NULL, join_proc, 0);
  if(!d) { printf("join dialog: could not be created (error %lu)\n", GetLastError()); return 1; }
  for(int t = 0; t < 10; t++) { Sleep(300); SendMessage(d, WM_TIMER, 1, 0); }
  int n = (int) SendDlgItemMessage(d, IDC_LIST, LB_GETCOUNT, 0, 0);
  printf("join dialog: %d game(s) in the list\n", n);
  for(int i = 0; i < n; i++) {
    char t[200];
    SendDlgItemMessage(d, IDC_LIST, LB_GETTEXT, i, (LPARAM) t);
    printf("  %s\n", t);
  }
  GetDlgItemText(d, IDC_ADDR, a, sizeof a);
  printf("  address field: \"%s\", port field: %u\n", a, GetDlgItemInt(d, IDC_PORT, NULL, FALSE));
  if(a[0]) {   // with an empty address the dialog would show its "type the address" box
    SendMessage(d, WM_COMMAND, IDOK, 0);
    printf("  Join pressed: mode %d (2 = join), address %s, port %d\n", ch.mode, ch.addr, ch.port);
    if(ch.mode != MP_JOIN || !ch.addr[0]) bad = 1;
  } else {
    SendMessage(d, WM_COMMAND, IDCANCEL, 0);
  }
  DestroyWindow(d);
  lan_listen_stop();
  return bad;
}
