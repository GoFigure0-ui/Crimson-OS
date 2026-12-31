# The Desktop edition (plan)

Written 2026-12-26, before any code. The three ideas and the drawings
(`plans/desktop-ideas/`) are the user's:

1. **A Sound app:** proper control over all of Crimson's sound.
2. **Project states:** several desktops, grouped into projects, that can be put
   away and brought back.
3. **The Dynamic Desktop:** files on the desktop in layers, turned with the
   mouse wheel.

Suggested name: Edition 11. "Checked" means read in the code; nothing below has
been built, and no time or speed has been measured unless it says so.

## The order

| Version | What you get | Size |
|---|---|---|
| V1 (done) | The Sound app: speaker dial, 7-band equalizer with level blocks, left/right; settings remembered | large |
| V2 (done) | Crimson OS from a USB stick (asked for by the user after V1; it isn't part of the desktop) | small |
| V3 (done) | https on processors without a random number generator, like the real PC's; `date` | small |
| V4 | The player: music that keeps playing, the taskbar buttons, the cassette, song titles, MP3 | large |
| V5 | Several desktops, the arrow at the top edge, the panel with small pictures | large |
| V6 | Projects while the computer is on; hidden ones sleep | large |
| V7 | The Dynamic Desktop | large |
| V8 | Logged projects: put away on the disk, back after a restart | large |
| V9 | Crimson's own programs remember their place exactly | large |

Sound comes first: it stands by itself and closes a security hole. The
Dynamic Desktop needs nothing from V5 and V6 and can come before them; after
them it can give each project its own files from the start.

## 1. Sound (V1, V4)

**Today:** every sound goes through one mixer in the kernel (`sound.c`), with one
volume that goes back to 70 at each start. `play` plays WAV files in a terminal.

**First, a bug** (checked by reading, not tried): a sound voice has no lock. If one thread of
a program waits in `sound_write` while another closes that voice, the mixer
frees its memory, and the first thread then writes the program's own bytes
through a null pointer, in the kernel. Sandboxed programs may use sound too.

**V1**
1. Voices made safe; 8 instead of 4; a real pause (now up to a second goes on).
2. In the mixer, so for every program: 7 bands (63 Hz to 16 kHz, -12 to +12 dB),
   left/right, a soft limiter (all bands up together make about +17 dB), and
   levels. Whole-number maths. A trial of the equalizer counted about 34
   million instructions a second with the levels: a few percent of the
   emulated processor, to be measured.
3. New system calls. Only the Sound app may change the settings; a sandboxed
   program can neither change nor read them. The kernel keeps them in
   `/system/sound`.
4. The app (`apps/mixer.c`, titled "Sound"): the dial is a speaker, a ring and a
   centre. Drag outwards from the middle for louder; ring and centre swap
   colours from 0% to 100%. Click the percentage to type it. The vinyl on the
   taskbar opens it.

**V4**
1. `play` becomes a player without a window: it goes on when the Sound app, the
   terminal or Files is closed. The songs in the same folder are its list.
2. Previous, play/pause and next on the taskbar and in the app. The cassette
   turns only while something plays.
3. **Big downloads.** The Browser and `fetch` keep only the first 4 MB of a file, and a file cut
   there is saved as if it were whole (checked). Saved to disk as they arrive
   instead. A 4-minute song is about 42 MB as WAV, 4 to 6 MB as MP3.
4. MP3, decoded in the player, never in the kernel. It needs an outside
   decoder: its licence is to be checked, and the user asked, before it is
   downloaded. Its speed under emulation is unknown: measured first.

## 2. Project states (V5, V6, V8, V9)

**Today:** one desktop, 16 windows, 32 programs, 64 threads. Hidden (minimized)
programs already go on drawing into their own pictures, so small pictures of
hidden desktops need nothing from the programs.

**V5, several desktops.** Each window belongs to a desktop; the taskbar shows the
current one's. A window opened by a program appears on that program's desktop,
not on the one you're looking at. More windows, programs and threads. The
mouse at the top edge for about 0.3 s shows the arrow; the arrow opens the panel.

**V6, projects.** A project is a name and its desktops. Switching is instant,
and the hidden project is put to sleep as soon as that's safe (the user's
idea, 2026-12-26: projects are there to save the computer's power too):

1. **It runs on until it can stop safely.** A program is stopped only while it runs
   its own code, never inside the kernel, where it could hold a lock the
   whole system needs. One that is downloading or playing sound finishes first.
2. **Then it's frozen:** no processor time, its memory stays. Coming back is
   instant and exact, since nothing was closed. A program and the ones it
   started (the Browser and its tabs) freeze together, and their clocks leave
   the pause out. Servers may hang up meanwhile; pages then connect again.
3. **If memory runs short,** a frozen program's memory moves to the disk and is
   read back on return. The rest (windows, open files) stays in the kernel, so
   it's still exact. How fast that is depends on the disk: to be measured.
4. **"Keep running"** can be set for a project that shouldn't sleep.

This works as long as the computer is on. After switching it off, V8 and V9
below apply. Closing or saving a frozen program wakes it first. Also here: a
question before shutting down with unsaved work, and a fix for two Browsers
overwriting each other's cookies (checked).

**V8 and V9, logged projects.** Three ways were compared:

| Way | What comes back | Choice |
|---|---|---|
| Copy every program's memory to the disk | the exact moment, in theory | not now: connections are lost anyway, a new Crimson version couldn't read it, passwords would lie on the disk, hundreds of MB |
| Remember what was open | programs, windows, places, files, terminal text | V8, for every program |
| Each program saves its own place | also unsaved text, pictures, tabs, scroll | V9, for Crimson's own |

What a resumed project would bring back:

| Program | Comes back | Doesn't |
|---|---|---|
| Editor, Paint | the file, unsaved changes, cursor, zoom (V9) | undo |
| Browser | every tab, its history and place (V9) | typed forms; pages load again |
| Files, Calendar | where you were (V9) | |
| Terminal | its text, folder and history (V8) | a running command |
| Installed and Windows programs | open again, same place and size (V8) | anything they didn't save |

Never: downloads on their way, half-sent messages, a game that doesn't save
itself. The panel says so, by name, before a project is put away. What's logged
isn't encrypted. If anything goes wrong while saving, the project stays open.
A sandboxed program comes back sandboxed.

## 3. The Dynamic Desktop (V7)

**Today:** the desktop is plain black, and clicks and the wheel on it do nothing.

- **Layers are ordinary folders:** `/desktop/1`, `/desktop/2`, ... So Files, the
  terminal and scripts just work, and moving a card is moving a file.
- **The window manager draws the cards;** a helper thread does the disk work, so
  the desktop never waits for the disk. (A program in a special bottom window
  was the other way; it wins only if picture previews or wallpaper are wanted.)
- **The wheel:** the first turn dims the files and shows the slider beside the
  mouse, the next ones change layer, and the chosen files come into focus when
  you stop. The effect is a dimming in three steps with soft edges, not a real
  blur, which would be slow. Over a window, the wheel stays the window's.
- **Without a wheel:** a small slider in the corner, and Page Up and Page Down.
- **Cards:** double-click opens, drag to another layer, right-click to rename,
  move or delete (always asks: there is no trash can yet).
- Each project gets its own folder of layers.

## To decide

| Question | Suggestion | Needed for |
|---|---|---|
| The arrows: next song, or forward in the song? | click for the next song, hold to move in it | V4 |
| An outside MP3 decoder? | yes, after a look at its licence | V4 |
| Own files on the desktop for each project? | yes, shared by its desktops | V7 |
| Is "the same programs, windows, files and unsaved work" enough for a logged project? | yes | V8 |
| Own Browser sign-ins for each project? | shared first | V8 |

## Decided (by the user, 2026-12-26)

- Left and right follow the first drawing: two sliders, R and L, and the
  "Absolute" switch. "Mix" in the second drawing was left over from an older one.
- Music goes on when the Sound app is closed; the app is for precise
  adjustment, the taskbar for the rest.
- A hidden project runs until it can be put to sleep safely, then sleeps and
  comes back almost at once. "Keep running" is a choice for each project.
