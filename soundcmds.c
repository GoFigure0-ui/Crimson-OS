/* soundcmds.c — (Edition 9 V5) the shell's sound commands: sound, volume
   and beep. */
#include <stdint.h>
#include "soundcmds.h"
#include "sound.h"
#include "console.h"
#include "string.h"

static const char *skip(const char *s) { while (*s == ' ') s++; return s; }
static int number(const char **s, int *out) {
    const char *p = skip(*s);
    if (*p < '0' || *p > '9') return 0;
    int v = 0;
    while (*p >= '0' && *p <= '9' && v < 1000000) v = v * 10 + (*p++ - '0');
    *s = p;
    *out = v;
    return 1;
}

void cmd_sound(const char *args) {
    args = skip(args);
    if (!sound_ready()) {
        kprint("No sound card Crimson OS can use: beeps come from the PC speaker, if there is one.\n"
               "  In UTM: Sound, \"Intel HD Audio\".\n");
        return;
    }
    if (!strcmp(args, "outputs")) { sound_show_outputs(); return; }       /* (Ed11 V2) */
    if (!strcmp(args, "test")) {
        kprint("A tone on each output by itself, on the left side: one beep on the first, two on the second...\n");
        sound_test_outputs();
        kprint("Heard one that's quiet otherwise? 'sound use <number>' plays there from now on.\n"
               "Heard this, but not 'tune'? Then it's a phone headset's plug, where left and right\n"
               "cancel out: turn R down to 0 in the Sound app.\n");
        return;
    }
    if (!strncmp(args, "use ", 4)) {
        int n;
        args += 4;
        kprint(number(&args, &n) && sound_use_output(n) ? "Playing there until the next start.\n" : "There's no output with that number: see 'sound outputs'.\n");
        return;
    }
    kprint("Sound card: "); kprint(sound_card());
    kprint(" ("); kprint_dec((uint32_t)sound_outputs()); kprint(sound_outputs() == 1 ? " output)" : " outputs)");
    kprint(". Volume "); kprint_dec((uint32_t)sound_volume()); kprint("%.\n");
    kprint("Try: beep, tune, play <file.wav>, volume <0-100>\n"
           "Nothing to hear? sound outputs, sound test\n");
}

void cmd_volume(const char *args) {
    int v;
    const char *s = args;
    if (number(&s, &v)) {
        sound_set_volume(v);
        sound_save();                                /* (Ed11 V1) */
        kprint("Volume "); kprint_dec((uint32_t)sound_volume()); kprint("%.\n");
        if (sound_volume() > 0) sound_beep(660, 120);
        return;
    }
    kprint("Volume "); kprint_dec((uint32_t)sound_volume()); kprint("%.  (volume <0-100> changes it)\n");
}

void cmd_beep(const char *args) {
    int hz = 880, ms = 200;
    const char *s = args;
    if (number(&s, &hz)) number(&s, &ms);
    if (hz < 20 || hz > 20000 || ms < 1 || ms > 10000) {
        kprint("usage: beep [20-20000 Hz] [1-10000 ms]   (beep alone: 880 Hz for 200 ms)\n");
        return;
    }
    sound_beep((uint32_t)hz, (uint32_t)ms);
}
