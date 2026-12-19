# Edition 10: the Browser — plan

## Where it stands (measured 2026-12-12, QEMU on the Mac, emulating x86 like UTM)

| Page | Reading | Scripts | Styles | Layout | How it looks |
|---|---|---|---|---|---|
| Hacker News | — | — | — | — | Right, fast (0.4 s to arrive) |
| Wikipedia "Cat" (1,228 CSS rules) | 0.19 s | 0.36 s | **1.6 s** | 0.06 s | Good |
| CNN front page (11,692 rules) | 0.12 s | 1.2 s | **3.7 s** | 0.01 s | Nearly empty: a logo and a stray "Button" |
| BBC News | 0.02 s | **18.3 s** (2 scripts cut off at the 4 s limit) | 0.26 s | 0.01 s | Grey boxes, no stories |
| GitHub repo page (10,245 rules) | 0.04 s | 0.6 s (6 *module* scripts skipped) | **1.35 s** | 0.01 s | Hidden menus showing, "Skip to content" over the logo |
| minecraft.net | | | | | Not reachable from this network (blocked by the network's filter); tested by you on other wifi: pictures misplaced, the Browser sometimes shuts down |

What that says:
- **Styles are the main slowness.** Every CSS rule is tried against every element: thousands of rules × thousands of elements = seconds, every time a page changes.
- **Pages that look empty aren't laid out at all** (layout 10 ms). Their content is hidden by CSS the engine half-understands (newer selectors, `hidden`, "visually hidden" tricks, positioning), or is built by scripts that are too slow or never run (module scripts).
- **Scripts:** QuickJS is an interpreter; big framework bundles (BBC's Next.js) don't finish in 4 seconds, and `type="module"` scripts are skipped.
- **Crashes vanish.** When the Browser crashes, the message goes to its own window, which closes with it. Nobody can see what happened.

## The versions

Each version is tested in QEMU on a fixed set of pages: Wikipedia, CNN (front page and an article), BBC News, GitHub (the Crimson-OS repo), Hacker News, DuckDuckGo results, and local test pages written for each feature (`tests/web/`, served from the Mac). You test minecraft.net on your other wifi. Numbers are recorded before and after, so every version shows what it changed.

**V1: seeing what's wrong.**
- Crashes are written down: the kernel keeps the last crashes (program, what, where, when) in `/system/crashes`. The `crashes` command and the Monitor show them. So the minecraft.net shutdown can be reported precisely next time.
- The Browser's own page report (`about:page`): the timings above, how many elements are hidden and why, CSS it didn't understand (counted by feature), script errors, pictures it couldn't decode.
- `tests/web/` pages for every feature to come, plus a "before" set of measurements.

**V2: styles fast.**
- Rules are sorted into buckets by their last part (id, class, tag), so each element is tried only against rules that could match (what real browsers do).
- Computed styles shared between identical siblings; only changed parts restyled when scripts change the page.
- Goal: CNN's 3.7 s styles under 0.4 s, Wikipedia's 1.6 s under 0.2 s.

**V3: modern CSS, so pages show what they should.**
- Selectors: `:is()`, `:where()`, `:not()` with lists, `:has()` (simple), `:nth-child(an+b of …)`, all attribute operators.
- At-rules: `@layer`, `@supports`, `@media` with ranges, `prefers-color-scheme`, `hover`, `pointer`.
- The `hidden` attribute, `<details>`/`<summary>`, `display: contents`, "visually hidden" (clip, 1-pixel boxes), `calc()`/`min()`/`max()`/`clamp()`, logical properties (`margin-inline`…), `inset`.
- Goal: GitHub's hidden menus stay hidden; CNN and BBC show their text.

**V4: layout.**
- Positioning: `absolute`, `fixed`, `sticky`, `z-index` and stacking.
- Flex in full (wrap, grow/shrink/basis, gap, order, alignment) and grid in full (template areas, `repeat(auto-fill, minmax())`, spans).
- `overflow` and clipping, `text-overflow: ellipsis`, `white-space`, line height, simple `transform: translate`.
- Goal: minecraft.net's and CNN's pictures where they belong.

**V5: scripts.**
- Module scripts (`import`/`export`; QuickJS has them, they need a loader).
- Scripts run in slices so the page shows first and stays usable while big bundles run; a longer total budget per page.
- More of the web API frameworks expect: `MutationObserver`, `IntersectionObserver`, `requestAnimationFrame`, `<template>`, `dataset`, `CustomEvent`, `queueMicrotask`, `URL`/`URLSearchParams`, `TextEncoder`.
- Goal: BBC and GitHub's scripts run to the end without errors.

**V6: pictures (and controls).**
- `srcset`/`sizes` and `<picture>` (picking the right size saves time too), WebP, `background-size`/`-position`, SVG as `<img>`.
- Decoding pictures on a second thread (Ed9 V8 gave programs threads), so scrolling doesn't wait.
- (Added 2026-12-13, from testing) Controls as pages make them: `<button>` laid out from its contents and the page's CSS (GitHub's search bar is a styled button), and a click on a `<label>` (or the picture in it) ticks its box (DuckDuckGo's captcha squares).

**V7: smooth.** (Done 2026-12-16 as: compressed transfers, scrolling that moves what's drawn, pictures decoded on a thread. Pages appearing while they arrive, partial layout and parallel fetches moved to later: see the README.)
- Scrolling moves what's already drawn and paints only the new strip.
- Pages appear while they arrive (first screen first), and pictures fill in after.
- Laying out again only the part that changed.
- Several pictures fetched at once.

**V8 (optional): each tab in its own sandboxed process.** (Done 2026-12-17, see `plans/browser-v8-design.md` and the README; each tab process is also kept to one site.) A page that crashes the engine takes down only its tab, and a page that finds a hole in the engine is stuck in a strict sandbox with no files. This is what real browsers do. Large, but it's the biggest safety step left for the Browser.

## Decisions (made 2026-12-12)
- Order: as above (diagnostics, speed, looks, scripts, pictures, smoothness, then V8).
- WebP: Crimson's own decoder (no libwebp).
- Fonts: Crimson's 8x16 font stays; real fonts maybe in a later edition.
- V8 (each tab in its own sandboxed process): in this edition, at the end.

## The decisions as they were asked
1. **Order.** Recommended as above: diagnostics, speed, then looks, then scripts, then pictures, then smoothness. Speed and looks could swap.
2. **WebP pictures (V6):** written for Crimson (a few thousand lines, slower to arrive), or Google's libwebp added to `third_party/` (BSD licence; I'd ask before downloading it).
3. **Fonts:** keep Crimson's 8x16 font (fast, recognisable), or later add real fonts (TrueType, with stb_truetype: smoother text, proper sizes, much more work and slower pages). Not in this plan unless you want it.
4. **V8 (tabs in their own processes):** in this edition, or later.

## Honest limits
- Crimson's emulated x86 VM is slow: even a perfect engine will take seconds on big sites. The goal is "usable and right", not "as fast as Chrome on the Mac".
- Sites built entirely by huge scripts (YouTube, Google Docs) will stay out of reach.
- I can't test minecraft.net from this network; you'll be the tester for that one.
