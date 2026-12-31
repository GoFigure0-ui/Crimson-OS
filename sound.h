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
void sound_show_outputs(void);                       /* (Ed11 V2) the shell's `sound outputs`, `sound test`, `sound use <n>` */
void sound_test_outputs(void);
bool sound_use_output(int n);
int  sound_volume(void);                        /* 0-100 */
void sound_set_volume(int v);

/* A voice: one program's stream of samples (rate Hz, 1-2 channels, 8 or
   16 bits). owner: the program's thread. */
int  sound_open(int rate, int channels, int bits, int owner);       /* a voice >= 0, or SOUND_ERR_* */
long sound_write(int voice, const void *data, size_t len, int owner, uint32_t wait_ms);   /* bytes taken */
long sound_control(int voice, int op, int owner);    /* 0 close, 1 finish then close, 2 ms waiting, 3 pause, 4 go on, 5 forget what's waiting */
void sound_release_owner(int owner);                 /* a program ended: its sound stops */

/* (Ed11 V1) The Sound app (apps/mixer.c). The same struct is in apps/myos.h. */
#define SOUND_BANDS 7                                /* 63, 160, 400 Hz, 1, 2.5, 6.3 and 16 kHz */
#define SOUND_TITLE 80
struct sound_state {
    int  card;                                       /* 0: no sound card */
    int  volume, left, right;                        /* 0-100 */
    int  linked;                                     /* left and right move together (0: "Absolute", each by itself) */
    int  band[SOUND_BANDS];                          /* dB, -12 to 12 */
    int  level[SOUND_BANDS];                         /* how loud each band is now: 0 to 32767, or more */
    int  playing;                                    /* what's playing: 0 nothing, PLAYER_PLAYING, PLAYER_PAUSED */
    long at_ms, long_ms;
    char title[SOUND_TITLE];
};
enum { SOUND_VOLUME, SOUND_LEFT, SOUND_RIGHT, SOUND_LINKED, SOUND_BAND };   /* SOUND_BAND + 0..6 */
void sound_get(struct sound_state *s);
bool sound_set(int what, int value);
void sound_save(void);                               /* to the disk (not from the sound thread) */
void sound_load(void);                               /* at boot, once there are files */

enum { PLAYER_PLAYING = 1, PLAYER_PAUSED };
enum { PLAYER_TOGGLE = 1, PLAYER_NEXT, PLAYER_BACK, PLAYER_PAUSE };         /* what the buttons ask for (PAUSE: only Crimson OS) */
int  sound_player_report(int owner, const char *title, int playing, long at_ms, long long_ms);   /* what was asked, or 0 */
bool sound_player_ask(int want);                     /* false: nothing is playing */
int  sound_player_state(void);

void sound_beep(uint32_t freq, uint32_t ms);         /* returns when it has finished */
uint64_t sound_frames_played(void);

#endif
