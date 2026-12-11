/* sound.h — (Edition 9 V5) sound: Intel HD Audio, or the PC speaker for
   beeps when there's no sound card (sound.c). */
#ifndef SOUND_H
#define SOUND_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define SOUND_ERR_NO_CARD (-40)   /* no sound card Crimson can use */
#define SOUND_ERR_FORMAT  (-41)   /* a kind of sound it can't play */
#define SOUND_ERR_BUSY    (-42)   /* every voice is in use */
#define SOUND_ERR_BAD     (-43)   /* not one of this program's voices */

bool sound_init(void);                          /* at boot, after pci_init */
bool sound_ready(void);
const char *sound_card(void);                   /* e.g. "Intel HD Audio, codec 1af4:0022" */
int  sound_outputs(void);                       /* sockets it plays through */
int  sound_volume(void);                        /* 0-100 */
void sound_set_volume(int v);

/* A voice: one program's stream of samples (rate Hz, 1-2 channels, 8 or
   16 bits). owner: the program's thread. */
int  sound_open(int rate, int channels, int bits, int owner);       /* a voice >= 0, or SOUND_ERR_* */
long sound_write(int voice, const void *data, size_t len, int owner, uint32_t wait_ms);   /* bytes taken */
long sound_control(int voice, int op, int owner);    /* 0 close, 1 finish then close, 2 ms waiting */
void sound_release_owner(int owner);                 /* a program ended: its sound stops */

void sound_beep(uint32_t freq, uint32_t ms);         /* returns when it has finished */
uint64_t sound_frames_played(void);

#endif
