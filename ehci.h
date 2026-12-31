/* ehci.h — USB 2.0 (EHCI) controllers. MyOS doesn't drive them; it hands
   their ports over to their USB 1.1 "companion" controllers instead. */
#ifndef EHCI_H
#define EHCI_H

/* Takes each EHCI controller from the BIOS, stops it, and routes all its
   ports to its companion controllers, so devices plugged into them show up
   on the UHCI controllers at USB 1.1 speed. Call before uhci_init_all().
   Returns how many controllers were handed over. */
int ehci_hand_over_to_companions(void);

/* How many EHCI controllers couldn't be handed over (no companions). */
int ehci_without_companions(void);

void ehci_hand_over_again(void);      /* (Ed11 V2) ports it took back; usb_watch calls this */

void ehci_give_back(void);            /* (Ed11 V2) to the BIOS, before a restart */

#endif
