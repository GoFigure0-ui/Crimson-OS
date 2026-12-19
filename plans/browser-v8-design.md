# Edition 10 V8: each tab in its own sandboxed process (design)

Written 2026-12-16, before any code. The goal: a page that crashes the
engine takes down only its tab, and a page that finds a hole in the engine
is stuck in a strict sandbox with no files. And no slower than V7.

## What was measured (2026-12-16)

All in QEMU on the Mac (TCG, `-m 1G -cpu max`), with a throwaway probe
program (`apps/v8probe.c`, not committed) and the Browser's `about:memory`.
The Mac's load was about 4 for the timings; real hardware would be faster.

| What | Cost |
|---|---|
| A system call (`uptime`) | 1.3 µs |
| Waking another thread and being woken back (`wake_addr`/`wait_addr`) | 8 µs per round trip |
| Copying 3 MB (a 1024x768 window of pixels) with libmyos' `memcpy` | 7.1 ms |
| The same with a block copy (`rep movsq`) | 0.86 ms |
| Starting a 2 MB program (the Browser's size), 5 times | 37, 60, 60, 61, 63 ms |

| Browser memory (`about:memory`) | In use | Taken from Crimson | Scripts |
|---|---|---|---|
| Alone, showing about:memory | 2 MB | 3 MB | 0 MB |
| + Wikipedia's Dog page | 49 MB | 53 MB | 1 MB |
| + GitHub's front page | 202 MB | 236 MB | 67 MB |

(BBC News was also tried, but it didn't open in that run, most likely a
timeout while the Mac was overloaded; not measured.)

What that says:
- **Pages use far more memory than the Browser does.** Wikipedia's Dog page
  is about 47 MB, GitHub about 150 MB. A tab process adds roughly 5–6 MB on
  top of its page: the program itself (2.75 MB: 1.8 MB code, 0.9 MB zeroed
  data) plus the Browser's ~2 MB baseline. The encryption library's
  certificate list per process is **not measured yet** (first step of V8).
- **A tab process gives memory back.** Today "taken" never goes down (34 MB
  of the 236 MB above was freed but kept). When a tab process ends, Crimson
  takes back every page of it.
- **Messages are cheap; waiting is the risk.** A message costs a few µs, but
  `SYS_EVENT` checks for events every 10 ms (the timer is 100 Hz). A message
  that waits for the next check could add up to 10 ms per hop, so a message
  arriving must wake the receiver at once (as `wake_addr` already does).
- **No pixels need to cross between processes** (see Drawing), so the 3 MB
  copy isn't paid. But the Browser already pays it today: V7's scrolling
  shifts the window with the byte-by-byte `memcpy`, about 6–7 ms of each 36 ms
  scroll step (estimated from the probe, not timed in the Browser). A block-copy `memcpy` in libmyos is a quick win on its own.
- **Starting a tab costs ~40–60 ms**, once per new or woken tab: small next
  to a page load (380 ms for the Dog page in V7).

## What Crimson has today (and lacks)

Has:
- Each program in its own memory (its own page tables); a crash ends only
  that program, and the kernel takes back all its memory.
- A sandbox with levels (`L_NONE`, `L_MILD`, `L_NET`, `L_STRICT`): its own
  folder only, the internet only at some levels, no starting programs.
- Windows: a program hands its pixels to the kernel (`SYS_WIN_SHOW`/
  `SYS_WIN_PUT`), which copies them into the window. That one copy happens
  today and stays the same in V8.
- Threads and `wait_addr`/`wake_addr` (inside one program only).

Lacks:
- **Any way for two programs to talk** (no messages, no shared memory).
- A way for a program to start a child **in a sandbox**, and to learn when
  that child ends (or end it).
- A way for a child to draw into **part of its parent's window**.
- Room: at most 16 programs in all (`MAX_PROCS`), 8 children each.

## The design

### Two kinds of Browser process (one program file)

- **The Browser** (as today, trusted): the window, the tab strip, the
  address bar, the menu, settings, history, saved sites, cookies, downloads,
  the internet question. It has no page engine work of its own.
- **A tab** (`browser --tab`, sandboxed): one page. The page engine,
  scripts, pictures (its own decoder thread, as V7), and its own network
  connections. It has **no files at all**, can't start programs, can't use
  the clipboard, sound, or windows of its own.

Same program file, so nothing new to sign or install.

### New kernel pieces

1. **Channels.** When the Browser starts a tab, the kernel makes a pair of
   message queues between them. `SYS_CHAN_SEND(chan, buf, len)` copies a
   message (up to 64 KB) into the other side's queue and **wakes it at
   once**; `SYS_CHAN_RECV(chan, buf, len)` takes one. Queues have a size
   limit, so a tab can't fill the kernel's memory.
2. **One wait for everything.** `SYS_EVENT` also returns "a message
   arrived" and "a child ended", and sleeps until something happens (woken
   by the send), instead of checking every 10 ms. (The 10 ms checking for
   window events can stay, or move to the same wake-up later.)
3. **Starting a tab.** `SYS_LAUNCH` with a new "tab" flag: starts the
   program in a new sandbox level, **`L_TAB`**: no files (not even its own
   folder), no starting programs, no clipboard, no sound, no windows; the
   internet without asking, *if* the Browser already has permission (the
   question is asked once, in the Browser's name). Returns the channel.
4. **Lending part of a window.** `SYS_WIN_LEND(window, child, x, y, w, h)`:
   the child may put pixels into that rectangle of the parent's window
   (and nowhere else; the kernel clips). Lending again moves or resizes it;
   lending a 0x0 rectangle takes it back (for menus drawn over the page).
5. **Children.** "Child ended" arrives as a message (with how: exited,
   crashed, stopped). `SYS_CHILD_STOP(chan)` ends a tab: a page stuck in a
   script loop can be stopped even if it never reads its messages. A tab's
   crash is logged in `crashes` as usual, but shown in the tab, not as a
   crash window.
6. **Room.** `MAX_PROCS` 16 → 32 (a fixed table, a few KB).

### Messages between the Browser and a tab

Small, fixed messages, nothing clever:
- Browser → tab: open this address (or show this HTML: the Browser's own
  about: pages), back/forward/reload, the lent area's size, mouse and keys
  for the page, find, stop scripts, settings that matter to pages (pictures,
  scripts, adverts, dark, big text), cookies asked for, "go to sleep".
- Tab → Browser: title, address (after redirects), status line, loading
  progress, "open this in a new tab", "download this" (the Browser saves
  it), "save this cookie" / "which cookies for this address?", the mouse
  pointer's shape, the page report (`about:page`) and memory figures,
  copied text (the Browser puts it on the clipboard), "please paste".

The Browser checks every message: a tab is never trusted (a cookie only for
its own site, addresses only http/https, sizes limited).

### Drawing and scrolling

The tab draws exactly as now, into its own picture, and hands the changed
part to the kernel through its lent rectangle: **one copy, as today**. The
Browser draws only its own parts (tab strip, address bar, menu).

A scroll step: the wheel event reaches the Browser → one message to the tab
(a few µs, plus waking it, ~8 µs) → the tab scrolls and draws as V7 does.
Expected extra: well under 0.1 ms on a 36 ms step. When the menu opens over
the page, the Browser takes the lent area back for the menu's part and
gives it back when it closes.

### Crashes and hangs

- A tab crashes → the Browser gets "child ended (crashed)" → that tab
  shows "This tab crashed" with a Reload button; other tabs carry on.
- A script runs too long → the Browser can stop the tab process outright
  (today's Esc and the 30 s limit stay, inside the tab).
- If a tab stops answering messages for several seconds, the Browser offers
  to stop it.

### Limits

- At most **8 tab processes** at once (the existing 8-children limit).
  Tabs beyond that are asleep, as today (only address and scroll position
  kept); waking one puts the least recently used tab to sleep.
- Each tab has its own 512 MB limit (the existing memory question, asked in
  the Browser's name).

## Expected costs, in short

| | Cost |
|---|---|
| Page load | Same as V7 (+ a few µs per cookie question) |
| Scroll step | +<0.1 ms, if messages wake the tab at once |
| Opening or waking a tab | +40–60 ms (starting the process) |
| Memory | +5–6 MB per awake tab, + certificate list (to measure); memory comes back when a tab ends |
| Crash in a page | Only that tab, instead of the whole Browser |

## Step 1 (the kernel): done 2026-12-17, not yet released

- `SYS_TAB_START` (a program may start only *itself* as a tab, not from a
  sandbox; at most 8 children), `SYS_CHAN_SEND`/`SYS_CHAN_RECV` (128 KB
  queue each way, messages up to 64 KB, in pages of their own),
  `SYS_TAB_STOP`, `SYS_TAB_LEND`/`SYS_TAB_SHOW` (`wm_window_put_area`), and
  `EVENT_MESSAGE`/`EVENT_TAB_ENDED` from `SYS_EVENT`, which now sleeps until
  a message arrives instead of a whole tick. `MAX_PROCS` 32.
- A tab may use only an allow-list of system calls (`tab_may`): a new
  system call is refused to tabs until it's added on purpose. This also
  keeps tabs out of `/private/browser` (the cookies), which a program named
  "browser" could otherwise read. The Monitor's "let out of the sandbox"
  doesn't lift the allow-list.
- When the parent ends (exit, crash, `stop`, the Monitor), its tabs end.
- `apps/tabtest.c`: 18 checks, all passing in QEMU. A message there and
  back: about 60 µs. Every escape attempt refused (files, cookies, launch,
  terminal, window, clipboard, sound, nested tabs, other channels). A
  crashing, stopped and exiting tab each reported correctly; the 9th tab
  refused; the last tab ended with its parent. `threadtest` unchanged.
- Not measured yet: the encryption library's memory per tab (moved to step 2).
- Found while testing, **already in V7** (same on the V7 ISO): example.com's
  script makes the Browser ask to use more than 512 MB.

## Step 2 (splitting the Browser): done 2026-12-17, not yet released

- `browser --tab` runs one page: loading, scripts, pictures (its decoder
  thread), layout, painting the page and the bottom line into the part of
  the window lent to it, and the mouse and keys on the page. The Browser
  keeps the bar, the tabs and the menu, and everything with files.
- **Each tab process is kept to one site** (`web_site_of`: www.cnn.com ->
  cnn.com). Same-site pages it loads itself; another site, a file or the
  Browser's own page starts a fresh process (a redirect to another site
  too: `web_may_follow`). So the Browser can give a tab only its own
  site's cookies (`T_COOKIE_GET`), and a hacked tab can't ask for anyone
  else's. This goes further than the design said ("its own site's
  cookies" needed it).
- The Browser's own pages are shown by a process kept to "about"; only
  that one may ask for the Browser's actions (settings, installing,
  deleting downloads, closing tabs). The page report (HTML a tab wrote) is
  shown by a "report" process, which may open only view-only pages. Files
  are read by the Browser and shown by a "file" process.
- The clipboard: a tab may read it only within 3 s of Ctrl+V being passed
  to it. A page's alert/confirm/prompt: shown by the Browser
  (`libui`'s dialogs now hand other events to `ui_other_event`, so tabs'
  messages and endings wait instead of spinning or being lost).
- A crashed tab shows "This tab stopped working" in its place (R loads it
  again); the Browser and other tabs carry on. Test aid: `about:crashtab`.
- Sleeping tabs end their process (memory back to Crimson OS); at most 8
  processes, the least recently used tab sleeps for a ninth.
- `memcpy` in libmyos: `rep movsq` for 512 bytes and up, a plain loop
  below. (All-`rep` made pages arrive 2-3 times slower: encryption and
  unpacking make very many small copies, and `rep` costs to start in QEMU.)
- New test pages: `tests/web/cookies.html`, `tests/web/dialogs.html`.
- Measured against V7, alternating, the Mac's load about 3 (Wikipedia's
  Dog page loaded again with Ctrl+R; then 10 wheel scrolls):
  arriving V8 390 / 350 ms, V7 470 / 390 ms; a scroll step V8 25 / 20 ms
  (slowest 30), V7 34 / 31 ms (slowest 50 / 60). Styles and layout the same.
- Checked in QEMU: the start page, test pages, links, Back, Ctrl+click,
  another site, the menu over the page, cookies (kept across a reload),
  a page's confirm(), about:page and its links, about:memory per tab, a
  crashed tab, closing a tab, Wikipedia over https; tabtest 18/18 and
  threadtest. Not yet: GitHub, BBC, the regression pages, a tab that stops
  answering (step 3), downloads and installing.

## Step 3 (crashes, hangs, sleep, limits): done 2026-12-17, not yet released

- A tab that stops answering: whenever the Browser passes it a click, a
  key or the wheel, it also asks it to answer (`M_PING`); a tab answers
  wherever it looks at its messages (`tab_pump`: while loading and while
  scripts run too). No answer in 8 s: "This page isn't answering:
  Wait / Stop it". Stopping ends only that tab ("This tab was stopped").
  Test aid: `about:hangtab`.
- Checked in QEMU: the offer after 8 s and stopping; a tab asleep after
  1 minute (`about:set?sleep=1`) and loaded again at the same scroll
  position; 11 tabs open, 8 awake; `about:memory` per tab (a tab with
  the Browser's own page: 3 MB in use, plus the 2.75 MB program: about
  6 MB, as estimated).

## Steps

1. **Kernel:** channels, the single wait, launching as a tab (`L_TAB`),
   lent window areas, child ended/stop, `MAX_PROCS` 32. A small test program
   for each (and an attack test: a tab trying files, launching, drawing
   outside its area, flooding the queue). Measure the certificate list.
2. **Split the Browser:** `--tab` mode with the page engine; the Browser
   keeps the UI; the messages above; cookies, history, downloads and
   settings move behind messages.
3. **Crashes, hangs, sleep, limits, `about:memory` per tab.**
4. **Measure against V7** (back to back, on a quiet Mac): Dog page load,
   GitHub, scroll step, memory; the regression pages; then the README and
   the release.

## Questions for you

1. **Networking:** the tab makes its own connections (recommended: simple,
   fast; a hacked tab could still reach any website, as a page can today),
   or the Browser makes every connection for the tabs (stricter, more
   work, and every byte passes through a message).
2. **The block-copy `memcpy`:** do it as part of V8 (recommended: a few
   lines, an estimated 6 ms off every scroll step), or as a separate small release.
3. **Tab processes at once:** 8 (recommended, the existing limit), or fewer
   to save memory.

## Risks and honest limits

- Step 2 touches most of `apps/browser.c` (2,800 lines); it's the largest
  change of the edition.
- Cookies stay in the Browser, but a hacked tab can still ask for its own
  site's cookies, and can still send what it sees on its own page anywhere.
  Real browsers go further (a process per site); that's out of scope.
- QEMU numbers, measured once each; the start time grew from 37 to 63 ms
  over five starts, not yet explained (worth a look in step 1).
