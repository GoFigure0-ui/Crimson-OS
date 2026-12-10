/* net.h — networking (Edition 8 V1): Ethernet, ARP, IPv4, ICMP and DHCP
   on the e1000 card, with a firewall that lets nothing in unless Crimson
   OS started the conversation. */
#ifndef NET_H
#define NET_H

#include <stdbool.h>
#include <stdint.h>

/* Finds the card and starts the network thread (which asks DHCP for an
   address). Quietly does nothing if there's no card. */
void net_init(void);

/* Shell commands */
void cmd_net(const char *args);
void cmd_ping(const char *args);
void cmd_dhcp(const char *args);
void cmd_firewall(const char *args);

#endif
