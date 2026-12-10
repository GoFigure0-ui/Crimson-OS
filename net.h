/* net.h — networking (Edition 8 V1): Ethernet, ARP, IPv4, ICMP and DHCP
   on the e1000 card, with a firewall that lets nothing in unless Crimson
   OS started the conversation. */
#ifndef NET_H
#define NET_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

/* Finds the card and starts the network thread (which asks DHCP for an
   address). Quietly does nothing if there's no card. */
void net_init(void);

/* (Ed8 V2) A name ("example.com") or "1.2.3.4" to an address. False, with
   *why saying why, if it can't be found. May wait for the name server. */
bool net_resolve(const char *name, uint32_t *ip, const char **why);

/* (Ed8 V3) TCP connections out. owner: the program's thread (0: kernel).
   Errors are negative: net_error_text() says what. */
int  net_connect(uint32_t ip, uint16_t port, int owner);         /* a handle >= 0 */
long net_send(int h, const void *data, size_t len, int owner);
long net_recv(int h, void *buf, size_t max, uint32_t wait_ms, int owner);   /* 0: closed */
void net_close(int h, int owner);
void net_release_owner(int owner);                             /* a program ended */
int  net_connections_of(int owner, uint32_t *bytes_in, uint32_t *bytes_out);
const char *net_error_text(long e);

/* Shell commands */
void cmd_net(const char *args);
void cmd_ping(const char *args);
void cmd_dhcp(const char *args);
void cmd_firewall(const char *args);
void cmd_lookup(const char *args);
void cmd_fetch(const char *args);

#endif
