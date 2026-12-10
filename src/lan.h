// Finding each other for online co-op: this PC's best address (Radmin VPN
// first) and hosts that announce their game by broadcast on every adapter.
#pragma once

#define LAN_DISCOVERY_PORT 7847   // UDP

typedef struct { char addr[32], name[32]; int port, total, joined, radmin; unsigned long seen; } lan_game;

extern int lan_loopback_only;   // tests: listen on 127.0.0.1 only (no firewall prompt)

int  lan_best_address(char* out, int n, int* is_radmin);   // Radmin VPN address if there is one, else the LAN one
void lan_announce(int port, int total, int joined);         // host: call often while waiting for player 2
void lan_announce_stop(void);
int  lan_listen(void);                                      // joining side; -1 if the port is taken
int  lan_poll(lan_game* out, int max);
void lan_listen_stop(void);
