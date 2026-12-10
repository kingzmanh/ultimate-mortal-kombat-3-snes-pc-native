// Online co-op transport and lockstep (see netplay.h).
#include <winsock2.h>
#include <ws2tcpip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "netplay.h"
#include "lan.h"

// message: type (1 byte), payload length (4 bytes, little-endian), payload
enum { MSG_HELLO = 1, MSG_STATE = 2, MSG_INPUT = 3, MSG_HASH = 4, MSG_BYE = 5 };
#define MAGIC "UMK3NET1"
#define HASH_EVERY 120   // compare game RAM every 2 seconds
#define BAD INVALID_SOCKET

uint32_t net_rom_crc;     // set by main: both sides must run the same ROM
bool net_loopback_only;   // tests: listen on 127.0.0.1 only (no firewall prompt)

bool net_startup(void) {
  WSADATA w;
  return WSAStartup(MAKEWORD(2, 2), &w) == 0;
}

static void set_mode(SOCKET s, bool nonblock, int timeout_ms) {
  int one = 1;
  setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*) &one, sizeof one);
  u_long nb = nonblock ? 1 : 0;
  ioctlsocket(s, FIONBIO, &nb);
  DWORD t = (DWORD) timeout_ms;
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*) &t, sizeof t);
}

static bool send_all(SOCKET s, const void* data, int len) {
  const char* p = data;
  while (len > 0) {
    int k = send(s, p, len, 0);
    if (k == SOCKET_ERROR) {
      if (WSAGetLastError() == WSAEWOULDBLOCK) { Sleep(1); continue; }
      return false;
    }
    p += k;
    len -= k;
  }
  return true;
}

static bool recv_all(SOCKET s, void* data, int len) {   // blocking socket with a receive timeout
  char* p = data;
  while (len > 0) {
    int k = recv(s, p, len, 0);
    if (k <= 0) return false;
    p += k;
    len -= k;
  }
  return true;
}

static bool send_msg(SOCKET s, int type, const void* payload, uint32_t len) {
  uint8_t h[5] = {(uint8_t) type, (uint8_t) len, (uint8_t) (len >> 8), (uint8_t) (len >> 16), (uint8_t) (len >> 24)};
  return send_all(s, h, 5) && (len == 0 || send_all(s, payload, (int) len));
}

// blocking read of one whole message (handshake only); payload is malloc'd
static bool recv_msg(SOCKET s, int* type, uint8_t** payload, uint32_t* len) {
  uint8_t h[5];
  if (!recv_all(s, h, 5)) return false;
  *type = h[0];
  *len = h[1] | (h[2] << 8) | (h[3] << 16) | ((uint32_t) h[4] << 24);
  if (*len > (64u << 20)) return false;
  *payload = malloc(*len ? *len : 1);
  if (*len && !recv_all(s, *payload, (int) *len)) { free(*payload); return false; }
  return true;
}

static void lose(Net* n, const char* why) {
  if (n->state == NET_PLAYING) printf("online: connection lost (%s) - continuing single-player\n", why);
  if ((SOCKET) n->sock != BAD) closesocket((SOCKET) n->sock);
  n->sock = (uintptr_t) BAD;
  n->state = n->is_host && (SOCKET) n->listen_sock != BAD ? NET_HOST_WAITING : NET_LOST;
  if (n->state == NET_HOST_WAITING) snprintf(n->status, sizeof n->status, "partner left - %s", n->wait_status);
  else snprintf(n->status, sizeof n->status, "partner disconnected");
}

// non-blocking: read whatever has arrived and handle complete messages
static void pump(Net* n) {
  if (n->state != NET_PLAYING) return;
  for (;;) {
    int space = (int) sizeof n->rx - n->rx_len;
    if (space <= 0) { lose(n, "receive buffer full"); return; }
    int k = recv((SOCKET) n->sock, (char*) n->rx + n->rx_len, space, 0);
    if (k == 0) { lose(n, "partner closed the game"); return; }
    if (k == SOCKET_ERROR) {
      if (WSAGetLastError() == WSAEWOULDBLOCK) break;
      lose(n, "network error");
      return;
    }
    n->rx_len += k;
  }
  int off = 0;
  while (n->rx_len - off >= 5) {
    const uint8_t* h = n->rx + off;
    uint32_t len = h[1] | (h[2] << 8) | (h[3] << 16) | ((uint32_t) h[4] << 24);
    if ((uint32_t) (n->rx_len - off - 5) < len) break;
    const uint8_t* p = h + 5;
    if (h[0] == MSG_INPUT && len == 6) {
      uint32_t f;
      uint16_t b;
      memcpy(&f, p, 4);
      memcpy(&b, p + 4, 2);
      n->remote[f & 255] = b;
      n->have_remote[f & 255] = true;
    } else if (h[0] == MSG_HASH && len == 8) {
      uint32_t f, v;
      memcpy(&f, p, 4);
      memcpy(&v, p + 4, 4);
      unsigned i = (f / HASH_EVERY) & 63;
      n->their_hash_frame[i] = f;
      n->their_hash[i] = v;
    } else if (h[0] == MSG_BYE) {
      lose(n, "partner left");
      return;
    }
    off += 5 + (int) len;
  }
  memmove(n->rx, n->rx + off, (size_t) (n->rx_len - off));
  n->rx_len -= off;
}

static void begin_lockstep(Net* n) {
  n->state = NET_PLAYING;
  n->frame = 0;
  n->rx_len = 0;
  n->desyncs = 0;
  memset(n->have_remote, 0, sizeof n->have_remote);
  memset(n->their_hash_frame, 0xFF, sizeof n->their_hash_frame);
  memset(n->my_hash_frame, 0xFF, sizeof n->my_hash_frame);
  // nobody has input for the first `delay` frames yet: both sides use 0 there
  for (int f = 0; f < n->delay; f++) {
    n->local[f & 255] = 0;
    n->remote[f & 255] = 0;
    n->have_remote[f & 255] = true;
  }
  n->sent_upto = (uint32_t) n->delay;
  set_mode((SOCKET) n->sock, true, 0);
  if (n->is_host) lan_announce_stop();   // the game is full: leave the Join lists
  snprintf(n->status, sizeof n->status, "online %s - player %d", n->is_host ? "host" : "guest", n->is_host ? 1 : 2);
  printf("online: connected, playing as player %d (input delay %d frames)\n", n->is_host ? 1 : 2, n->delay);
}

// ---- host
bool net_host_listen(Net* n, int port, int delay) {
  memset(n, 0, sizeof *n);
  n->sock = n->listen_sock = (uintptr_t) BAD;
  n->is_host = true;
  n->delay = delay;
  n->port = port;
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (s == BAD) return false;
  int one = 1;
  setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*) &one, sizeof one);
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_port = htons((u_short) port);
  a.sin_addr.s_addr = htonl(net_loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
  if (bind(s, (struct sockaddr*) &a, sizeof a) || listen(s, 1)) {
    printf("online: cannot listen on port %d (error %d)\n", port, WSAGetLastError());
    closesocket(s);
    return false;
  }
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  n->listen_sock = (uintptr_t) s;
  n->state = NET_HOST_WAITING;
  char me[64];
  lan_best_address(me, sizeof me, NULL);
  snprintf(n->wait_status, sizeof n->wait_status, "hosting at %s:%d - waiting for player 2", me, port);
  snprintf(n->status, sizeof n->status, "%s", n->wait_status);
  printf("online: hosting on port %d, waiting for player 2\n", port);
  return true;
}

bool net_host_poll(Net* n, Snes* snes) {
  if (n->state == NET_PLAYING) return true;
  if (n->state != NET_HOST_WAITING) return false;
  lan_announce(n->port, 2, 1);   // lets the partner's Join dialog find this game
  SOCKET c = accept((SOCKET) n->listen_sock, NULL, NULL);
  if (c == BAD) return false;
  set_mode(c, false, 5000);
  int type;
  uint8_t* p = NULL;
  uint32_t len;
  bool ok = recv_msg(c, &type, &p, &len) && type == MSG_HELLO && len == 12 && !memcmp(p, MAGIC, 8);
  uint32_t crc = 0;
  if (ok) memcpy(&crc, p + 8, 4);
  free(p);
  if (!ok || crc != net_rom_crc) {
    printf("online: rejected a connection (%s)\n", ok ? "different ROM" : "not this game");
    closesocket(c);
    return false;
  }
  // the guest gets our exact machine state (save memory included) and the input delay
  int size = snes_saveState(snes, NULL);
  uint8_t* st = malloc((size_t) size + 1);
  snes_saveState(snes, st + 1);
  st[0] = (uint8_t) n->delay;
  ok = send_msg(c, MSG_STATE, st, (uint32_t) size + 1);
  free(st);
  if (!ok) { closesocket(c); return false; }
  n->sock = (uintptr_t) c;
  begin_lockstep(n);
  return true;
}

// ---- guest
bool net_join(Net* n, const char* address, Snes* snes, int timeout_ms) {
  memset(n, 0, sizeof *n);
  n->sock = n->listen_sock = (uintptr_t) BAD;
  char host[256];
  snprintf(host, sizeof host, "%s", address);
  char port[16];
  snprintf(port, sizeof port, "%d", NET_DEFAULT_PORT);
  char* colon = strrchr(host, ':');
  if (colon) { *colon = 0; snprintf(port, sizeof port, "%s", colon + 1); }
  struct addrinfo hints = {0}, * res = NULL;
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, port, &hints, &res) || !res) { printf("online: cannot find %s\n", host); return false; }
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  printf("online: connecting to %s:%s ...\n", host, port);
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  connect(s, res->ai_addr, (int) res->ai_addrlen);
  freeaddrinfo(res);
  fd_set w;
  FD_ZERO(&w);
  FD_SET(s, &w);
  struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
  if (select(0, NULL, &w, NULL, &tv) != 1) { printf("online: no answer from %s:%s\n", host, port); closesocket(s); return false; }
  set_mode(s, false, 15000);
  uint8_t hello[12];
  memcpy(hello, MAGIC, 8);
  memcpy(hello + 8, &net_rom_crc, 4);
  int type;
  uint8_t* p = NULL;
  uint32_t len;
  if (!send_msg(s, MSG_HELLO, hello, 12) || !recv_msg(s, &type, &p, &len) || type != MSG_STATE || len < 2) {
    printf("online: the host did not send the game (is it running this same ROM?)\n");
    free(p);
    closesocket(s);
    return false;
  }
  bool loaded = snes_loadState(snes, p + 1, (int) len - 1);
  n->delay = p[0];
  free(p);
  if (!loaded) { printf("online: could not load the host's game state\n"); closesocket(s); return false; }
  n->sock = (uintptr_t) s;
  n->is_host = false;
  begin_lockstep(n);
  return true;
}

// ---- lockstep
bool net_next_frame(Net* n, uint16_t local_buttons, uint16_t* p1, uint16_t* p2) {
  pump(n);
  if (n->state != NET_PLAYING) return false;
  // our input for frame + delay is sampled now and sent once
  if (n->sent_upto <= n->frame + (uint32_t) n->delay) {
    uint32_t f = n->sent_upto++;
    n->local[f & 255] = local_buttons;
    uint8_t m[6];
    memcpy(m, &f, 4);
    memcpy(m + 4, &local_buttons, 2);
    if (!send_msg((SOCKET) n->sock, MSG_INPUT, m, 6)) { lose(n, "send failed"); return false; }
  }
  uint32_t f = n->frame;
  if (!n->have_remote[f & 255]) return false;   // partner's input not here yet
  uint16_t mine = n->local[f & 255], theirs = n->remote[f & 255];
  n->have_remote[f & 255] = false;
  *p1 = n->is_host ? mine : theirs;
  *p2 = n->is_host ? theirs : mine;
  n->frame++;
  return true;
}

static uint32_t ram_hash(Snes* snes) {
  uint32_t h = 2166136261u;   // FNV-1a over work RAM
  for (int i = 0; i < 0x20000; i++) h = (h ^ snes->ram[i]) * 16777619u;
  return h;
}

void net_after_frame(Net* n, Snes* snes) {
  if (n->state != NET_PLAYING) return;
  uint32_t f = n->frame - 1;   // the frame that just ran
  if (f % HASH_EVERY == 0) {
    uint32_t h = ram_hash(snes);
    unsigned i = (f / HASH_EVERY) & 63;
    n->my_hash_frame[i] = f;
    n->my_hash[i] = h;
    uint8_t m[8];
    memcpy(m, &f, 4);
    memcpy(m + 4, &h, 4);
    send_msg((SOCKET) n->sock, MSG_HASH, m, 8);
  }
  for (unsigned i = 0; i < 64; i++) {
    if (n->my_hash_frame[i] == 0xFFFFFFFFu || n->my_hash_frame[i] != n->their_hash_frame[i]) continue;
    if (n->my_hash[i] != n->their_hash[i]) {
      n->desyncs++;
      printf("online: DESYNC at frame %u (game RAM differs between the two PCs)\n", n->my_hash_frame[i]);
      snprintf(n->status, sizeof n->status, "online - DESYNC at frame %u", n->my_hash_frame[i]);
    }
    n->hash_frame = n->my_hash_frame[i];
    n->my_hash_frame[i] = n->their_hash_frame[i] = 0xFFFFFFFFu;
  }
}

void net_close(Net* n) {
  if ((SOCKET) n->sock != BAD && n->state == NET_PLAYING) {
    set_mode((SOCKET) n->sock, false, 1000);
    send_msg((SOCKET) n->sock, MSG_BYE, NULL, 0);
  }
  if ((SOCKET) n->sock != BAD) closesocket((SOCKET) n->sock);
  if ((SOCKET) n->listen_sock != BAD) closesocket((SOCKET) n->listen_sock);
  n->sock = n->listen_sock = (uintptr_t) BAD;
  n->state = NET_OFF;
  lan_announce_stop();
}
