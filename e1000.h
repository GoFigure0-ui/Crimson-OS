/* e1000.h — the Intel 82540EM ("e1000") network card (Edition 8 V1), as
   QEMU, UTM and VirtualBox emulate it. Sends and receives Ethernet frames;
   everything above that is in net.c. */
#ifndef E1000_H
#define E1000_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

bool e1000_init(void);                         /* finds and starts the card; false if there's none */
bool e1000_present(void);
void e1000_mac(uint8_t mac[6]);
bool e1000_link_up(void);
bool e1000_send(const void *frame, size_t len);   /* one Ethernet frame (60..1514 bytes) */
/* The next frame that came in, copied into buf (up to max bytes); 0 if
   there's none waiting. Never waits. */
size_t e1000_receive(void *buf, size_t max);

#endif
