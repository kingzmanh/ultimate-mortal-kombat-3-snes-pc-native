// Finding each other (see lan.h). A host announces its game twice a second by
// UDP broadcast on every network adapter, the Radmin VPN one included; the
// Join dialog listens for those announcements.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lan.h"

#define AMAGIC 0x334B4D55u          // "UMK3"
typedef struct { uint32_t magic; uint16_t port; uint8_t total, joined; char name[32]; } Announce;

int lan_loopback_only;   // tests: listen on 127.0.0.1 only (no firewall prompt)

static int wsa_up;
static void wsa(void) { if(!wsa_up) { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); wsa_up = 1; } }

typedef struct { uint32_t ip, mask; int radmin; } Iface;
static int ifaces(Iface* out, int max) {
  wsa();
  const ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  ULONG sz = 32768;
  IP_ADAPTER_ADDRESSES* aa = malloc(sz);
  int n = 0;
  ULONG rc = GetAdaptersAddresses(AF_INET, flags, NULL, aa, &sz);
  if(rc == ERROR_BUFFER_OVERFLOW) {
    free(aa);
    aa = malloc(sz);
    rc = GetAdaptersAddresses(AF_INET, flags, NULL, aa, &sz);
  }
  if(rc) { free(aa); return 0; }
  for(IP_ADAPTER_ADDRESSES* a = aa; a && n < max; a = a->Next) {
    if(a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
    char desc[256];
    WideCharToMultiByte(CP_UTF8, 0, a->Description, -1, desc, sizeof desc, NULL, NULL);
    for(IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u && n < max; u = u->Next) {
      struct sockaddr_in* sa = (struct sockaddr_in*) u->Address.lpSockaddr;
      if(sa->sin_family != AF_INET) continue;
      uint32_t ip = ntohl(sa->sin_addr.s_addr);
      if((ip >> 24) == 169 || (ip >> 24) == 127) continue;   // no address / loopback
      int pl = u->OnLinkPrefixLength;
      out[n].ip = ip;
      out[n].mask = pl ? 0xffffffffu << (32 - pl) : 0;
      out[n].radmin = strstr(desc, "Radmin") != NULL || (ip >> 24) == 26;
      n++;
    }
  }
  free(aa);
  return n;
}

static void ipstr(uint32_t ip, char* o, int n) {
  snprintf(o, n, "%u.%u.%u.%u", (unsigned) (ip >> 24), (unsigned) ((ip >> 16) & 255), (unsigned) ((ip >> 8) & 255), (unsigned) (ip & 255));
}

int lan_best_address(char* out, int n, int* is_radmin) {
  Iface f[16];
  int c = ifaces(f, 16), best = -1;
  for(int i = 0; i < c; i++) if(f[i].radmin) { best = i; break; }
  if(best < 0) for(int i = 0; i < c; i++) {
    uint32_t a = f[i].ip >> 24, b = (f[i].ip >> 16) & 255;
    if(a == 192 || a == 10 || (a == 172 && b >= 16 && b < 32)) { best = i; break; }
  }
  if(best < 0 && c) best = 0;
  if(best < 0) { snprintf(out, n, "127.0.0.1"); if(is_radmin) *is_radmin = 0; return 0; }
  ipstr(f[best].ip, out, n);
  if(is_radmin) *is_radmin = f[best].radmin;
  return 1;
}

// ---- host side: announce
static SOCKET as = INVALID_SOCKET;
void lan_announce(int port, int total, int joined) {
  static DWORD last, last_scan;
  static Iface f[16];
  static int c;
  static char name[32];
  DWORD now = GetTickCount();
  if(as != INVALID_SOCKET && now - last < 500) return;
  wsa();
  if(as == INVALID_SOCKET) {
    as = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    BOOL on = TRUE;
    setsockopt(as, SOL_SOCKET, SO_BROADCAST, (char*) &on, sizeof on);
    u_long nb = 1;
    ioctlsocket(as, FIONBIO, &nb);   // never hold up a game frame
    DWORD nl = sizeof name;
    GetComputerNameA(name, &nl);
    last_scan = now - 10000;
  }
  last = now;
  if(now - last_scan >= 5000) { c = ifaces(f, 16); last_scan = now; }   // adapters can come and go (VPN on / off)
  Announce a = {AMAGIC, (uint16_t) port, (uint8_t) total, (uint8_t) joined, {0}};
  snprintf(a.name, sizeof a.name, "%s", name);
  struct sockaddr_in d = {0};
  d.sin_family = AF_INET;
  d.sin_port = htons(LAN_DISCOVERY_PORT);
  d.sin_addr.s_addr = INADDR_BROADCAST;
  sendto(as, (char*) &a, sizeof a, 0, (struct sockaddr*) &d, sizeof d);
  for(int i = 0; i < c; i++) {   // each network's own broadcast address, Radmin's included
    d.sin_addr.s_addr = htonl(f[i].ip | ~f[i].mask);
    sendto(as, (char*) &a, sizeof a, 0, (struct sockaddr*) &d, sizeof d);
  }
  d.sin_addr.s_addr = htonl(0x7f000001);   // and this PC, for a second copy on the same machine
  sendto(as, (char*) &a, sizeof a, 0, (struct sockaddr*) &d, sizeof d);
}
void lan_announce_stop(void) { if(as != INVALID_SOCKET) { closesocket(as); as = INVALID_SOCKET; } }

// ---- joining side: listen
static SOCKET ls = INVALID_SOCKET;
static lan_game games[16];
static int ngames;
int lan_listen(void) {
  wsa();
  if(ls != INVALID_SOCKET) return 0;
  ls = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  BOOL on = TRUE;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (char*) &on, sizeof on);
  u_long nb = 1;
  ioctlsocket(ls, FIONBIO, &nb);
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_port = htons(LAN_DISCOVERY_PORT);
  a.sin_addr.s_addr = htonl(lan_loopback_only ? INADDR_LOOPBACK : INADDR_ANY);
  if(bind(ls, (struct sockaddr*) &a, sizeof a)) { closesocket(ls); ls = INVALID_SOCKET; return -1; }
  ngames = 0;
  return 0;
}

static int rank(const lan_game* g) { return g->radmin ? 0 : !strncmp(g->addr, "127.", 4) ? 2 : 1; }

int lan_poll(lan_game* out, int max) {
  if(ls != INVALID_SOCKET) {
    char buf[256];
    for(;;) {
      struct sockaddr_in from;
      int fl = sizeof from;
      int n = recvfrom(ls, buf, sizeof buf, 0, (struct sockaddr*) &from, &fl);
      if(n == SOCKET_ERROR) break;   // nothing more waiting
      if(n < (int) sizeof(Announce)) continue;
      Announce* a = (Announce*) buf;
      if(a->magic != AMAGIC) continue;
      char ip[32];
      ipstr(ntohl(from.sin_addr.s_addr), ip, sizeof ip);
      int k = 0;
      for(; k < ngames; k++) if(!strcmp(games[k].addr, ip) && games[k].port == a->port) break;
      if(k == ngames) { if(ngames == 16) continue; ngames++; }
      snprintf(games[k].addr, sizeof games[k].addr, "%s", ip);
      games[k].port = a->port;
      a->name[31] = 0;
      snprintf(games[k].name, sizeof games[k].name, "%s", a->name);
      games[k].total = a->total;
      games[k].joined = a->joined;
      games[k].seen = GetTickCount();
      games[k].radmin = (ntohl(from.sin_addr.s_addr) >> 24) == 26;
    }
  }
  // forget games not heard from for 4 seconds
  for(int k = 0; k < ngames; k++) if(GetTickCount() - games[k].seen > 4000) { games[k] = games[--ngames]; k--; }
  int n = ngames < max ? ngames : max;
  memcpy(out, games, n * sizeof *out);
  // Radmin VPN entries first, then the home network, this PC's own loopback last
  for(int i = 0; i < n; i++) for(int j = i + 1; j < n; j++)
    if(rank(&out[j]) < rank(&out[i]) || (rank(&out[j]) == rank(&out[i]) && strcmp(out[j].addr, out[i].addr) < 0)) {
      lan_game t = out[i]; out[i] = out[j]; out[j] = t;
    }
  return n;
}
void lan_listen_stop(void) { if(ls != INVALID_SOCKET) { closesocket(ls); ls = INVALID_SOCKET; } }
