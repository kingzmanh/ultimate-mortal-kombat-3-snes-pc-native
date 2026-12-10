// Online co-op: delay-based lockstep over TCP.
//
// Both PCs run the whole game. The emulation is deterministic, so if both
// start from the same state and feed the same controller inputs every frame,
// they stay identical. Each side sends its local input for frame f + delay;
// frame f runs once both inputs for it have arrived. The host is SNES player 1,
// the guest player 2 (the game's own 2-player fights).
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "snes.h"

#define NET_DEFAULT_PORT 7845
#define NET_DEFAULT_DELAY 3   // frames of input delay (~50 ms)

typedef enum { NET_OFF, NET_HOST_WAITING, NET_PLAYING, NET_LOST } NetState;

typedef struct Net {
  NetState state;
  bool is_host;
  int delay;
  uint32_t frame;            // next frame to run in lockstep
  uint32_t sent_upto;        // local inputs sent for frames < sent_upto
  uint16_t local[256], remote[256];
  bool have_remote[256];
  uint32_t desyncs;          // RAM hash mismatches seen
  uint32_t hash_frame;       // frame of the last hash we compared
  char status[128];          // short text for the window title
  char wait_status[96];      // host: "hosting at ADDRESS:PORT - waiting for player 2"
  int port;                  // host: the TCP port it listens on
  // internals
  uintptr_t listen_sock, sock;
  uint8_t rx[1 << 16];
  int rx_len;
  uint32_t my_hash[64], their_hash[64];
  uint32_t my_hash_frame[64], their_hash_frame[64];
} Net;

bool net_startup(void);
// host: start listening; the game keeps running solo until a guest connects
bool net_host_listen(Net* n, int port, int delay);
// host: call between frames; when a guest has connected, sends it the game state
// and switches to lockstep. Returns true while a guest is connected.
bool net_host_poll(Net* n, Snes* snes);
// guest: connect, receive the host's state into snes, start lockstep
bool net_join(Net* n, const char* address, Snes* snes, int timeout_ms);
// lockstep step: give the local player's buttons for this moment. Returns
// false if the remote input for the next frame has not arrived yet (try again
// later); otherwise fills the SNES port 1 / port 2 buttons for the frame.
bool net_next_frame(Net* n, uint16_t local_buttons, uint16_t* p1, uint16_t* p2);
// after running a frame: compare game RAM with the peer every couple of seconds
void net_after_frame(Net* n, Snes* snes);
void net_close(Net* n);
