# Edition 10 V9: pages that come out wrong (plan)

Written 2026-12-22, before any code. The goal: pages laid out the way
their authors meant, starting with the sites we keep testing.

## What was found (V8 ISO in QEMU, and the pages' own code)

| Page | What you see | Cause | How sure |
|---|---|---|---|
| example.com | asks for more than 512 MB | its script moves the page's first element to the front. `dom_insert_before(p, c, before)` with `c == before` makes the element its own next sibling, so walking the page never ends | proven, and fixed in V8.1: example.com opens |
| BBC News | the region menu is a tall stack, then a big empty space, stories in one column | the menu is inline-blocks inside an inline-block; the stories are grids placed by line (`grid-column: 13/span 12`, `grid-row`), and we ignore the start line and rows; grey "loading" boxes sit above their pictures instead of behind them | what we ignore is certain; which piece causes what, test pages first |
| DuckDuckGo | draws now, but the search box is broken, the side menu is stuck open, a script stops | the script: `performance.clearMarks` doesn't exist. React also says the page differs from what it expected (#418) | the missing function was added in V8.1 (that error is gone); the rest not yet looked into |
| GitHub | the big heading breaks inside a word | its animation code measures words with our layout (found in V5) | the exact measurement is to be found |
| CNN | shows now (user's VM, V8.1, 2026-12-22): cards much taller than what's in them, a third of the width empty, the header a grey box | see "CNN's report" below | what's unsupported is certain; which piece causes what isn't yet |

**Corrections:** the V8 README says BBC's stories don't show. They do:
they start further down. DuckDuckGo's main site isn't blank any more.

## CNN's report (from the user's VM; this network gets HTTP 451)

- **2,035 of the 2,065 dropped selectors are `:before` and `:after`**
  (1,322 and 713). That counts rules in the stylesheets, used or not.
- 136 `@container` rules skipped, 8 `grid-area`, 59 `z-index`.
- **`box-sizing` isn't supported at all** (checked in the code): a width in
  pixels gets its padding and border added even when the page says
  `border-box`. (A width in % is already taken as the whole box.)
- **Scripts: 30.35 s, 1 error.** One script is stopped after 30 s
  (`SCRIPT_MS`), so probably one never finishes here. about:console names it.
- **Arriving: 11.6 s** for 1.4 MB packed (8 MB unpacked), nearly all of it
  after the first byte. Wikipedia's 263 KB takes 0.35 s in QEMU, so this is
  slower than its size explains. Not looked into yet.
- Styles 940 ms (15,963 rules), layout 20 ms, a scroll step 16 ms.

## Steps

1. **Quick fixes** (small; done 2026-12-22, released on their own as V8.1)
   - Moving a node before itself does nothing; `replaceChild(x, x)` too
     (now it would take x out). A test page, `tests/web/moving.html`.
   - `performance.clearMarks`, `clearMeasures` and marks that are kept.
   - Correct the README. Keep the QEMU harness in the repo
     (`tests/tools/`): the scratch folder has been wiped twice.
2. **Rows and grids** (the biggest visible change; done 2026-12-22, see below)
   - `box-sizing: border-box`.
   - Inline-blocks inside inline-blocks side by side.
   - Grid: start lines, `grid-row`, row spans, `grid-template-areas`
     (this also fixes grid tests 4 and 5).
3. **Layers** (done 2026-12-22, see below)
   - `z-index` order, `overflow: hidden` clipping, `translate()`.
   - Pictures over their grey boxes (BBC), closed side menus out of the
     way (DuckDuckGo).
4. **`::before` and `::after`** (done 2026-12-22, see below) with text or a box; `@container`.
5. **The sites:** key presses sent to scripts (DuckDuckGo's search box needs them: Enter
   does nothing useful there now), GitHub's grey panels and overlapping texts, CNN's 30-second script and its slow arrival, GitHub's heading, DuckDuckGo's search box, Wikipedia's
   infobox. Then measure against V8, the test pages, README, release.

After each step: every test page compared with V8 pixel by pixel (changes
only where meant), and Wikipedia's timing (V8: arriving 350-390 ms, a
scroll step 20-25 ms; styles 330-400 ms and layout 60-70 ms) no worse.

## Step 2, as done (2026-12-22, not released)

- `box-sizing: border-box` (and `inherit`).
- Inline-blocks are laid out as wide as their content (they were laid out
  as wide as the line: BBC's stacked menu). `inline-flex` is a flex box.
- Grids: start and end lines, rows, spans, named areas,
  `grid-auto-flow: column`, `align-items`; 24 columns (it was 16).
- **Found on the way: pictures and form controls right inside a flex box
  were never drawn** (since V4). They are now: Wikipedia's logo and search
  box, DuckDuckGo's search box, GitHub's search icon.
- Flex: `min-height` counts, sizes in % no longer measured against an
  imaginary 2,000 pixels, inline elements are items like any other.
- `@media` rules are read again when the window's width changes.
- Checked: `sizes.html` (14) and `grid2.html` (14) all green, grid tests 4
  and 5 pass for the first time; nine other test pages identical to V8.1
  pixel by pixel; about 4,800 random pages laid out natively with memory
  checking, no errors. Wikipedia: styles 340 ms, layout 60 ms, a scroll
  step 20 ms (no slower). Making the window narrower wasn't tried.
- Left for step 3: BBC's grey boxes above its pictures, DuckDuckGo's open
  side menu and black bar. For step 5: GitHub's heading. CNN needs a look
  from the user's VM.

## Step 3, as done (2026-12-22, not released)

- Layers: every positioned box (or one with a z-index, or moved by
  transform) is a layer; `layers_order` in `layout.c` puts everything in
  drawing order once the page is laid out. Clicks go to what's on top.
- `overflow: hidden` / `clip` cut off (with `height` and `max-height`);
  what's wholly cut off isn't drawn, clicked or loaded.
- `transform: translate()` (and X, Y, 3d, `translate:`, a matrix's last two).
- Boxes pinned to all four sides are stretched (they had no height); a
  link pinned over a card can be clicked. `pointer-events: none`.
- Negative margins.
- See-through colours (rgba, #rrggbbaa, and opacity for a box's
  background): they were solid, which made the black bars on DuckDuckGo and
  GitHub and hid the text on them.
- Pictures send `load` and `error` to scripts, with `complete` and
  `naturalWidth`; a grey stand-in goes under its picture (BBC).
- Checked: `layers.html` (17 squares) all green; `position` 3, 4 and 5 and
  `values` 9, old failures, pass; the other older test pages as in V8.1;
  about 3,000 random pages laid out and painted natively with memory
  checking, no errors. Wikipedia, V9 and V8.1 in turn: a scroll step 26 and
  27 ms (V8.1: 28 and 27), styles 370 and 380 ms (350 and 360), layout 80
  and 80 ms (80 and 60).
- Not done: opacity for text and pictures, `scale()` and `rotate()`,
  scrolling inside a box (`overflow: auto` shows everything).

## Step 4, as done (2026-12-22, not released)

- `::before` and `::after` (and `:before`, `:after`): each is an element of
  its own, kept beside its owner (`gen[2]` in `dom.h`) and put in the tree
  only while the page is laid out, so scripts never see it. A click on one
  is a click on its owner.
- `content:` takes strings (with `\201C` escapes), `attr()`, `var()` and
  quotes. Letters from icon fonts are left out (we don't load fonts; they
  would show as "?"). Not done: `counter()`, `url()`.
- `@container`, with names, one inside another, `container-type` and
  `container`: the first layout uses the window's width; if a container's
  real width changes an answer, styles and layout are done again (twice at
  most). Not done: `style()` queries, `cqw` units.
- An empty `style="opacity: 0"` cover left a trace (1 in 255); now nothing.
- Checked: `generated.html` (13 lines) right; 13 older test pages as before;
  1,800 random pages with such rules natively, no memory errors and the
  page's own tree intact after each layout. BBC drops 0 of 558 selectors
  (still one empty advert space at the top); GitHub's sign-up box and button
  are side by side. CNN not tried (it can't be reached from here).
- Cost: Wikipedia's Dog page has 1,152 of these boxes; its styles take 490 ms
  (V8.1: 420, one pair of runs on a busy Mac), about 20% more measured
  natively. Scrolling the same (21 ms).

## Step 5, as done (2026-12-22, not released; CNN not yet tried)

CNN can't be reached from here (HTTP 451), so what is said about CNN is
worked out from the user's screenshots and reports. The faults themselves
were reproduced on test pages; that they are CNN's is likely, not proven.

- **Dark sheet:** `opacity: 0` with a `transition` counted as shown, so what
  was inside a closed pop-up was drawn. A transition now changes nothing
  about what shows. Pictures inside something invisible are still loaded
  (many pages wait for that to fade them in).
- **Missing caption, tall cards:** padding in % was taken of the window's
  width. Now of the box around it, worked out in layout.
- **Order of layers:** the same z-index goes by place in the page; a fixed
  box with a negative z-index is under the page.
- **Hidden things that showed:** popovers (`showPopover()` works),
  `scale(0)`, `clip-path` with no area, `content-visibility: hidden`,
  `visibility: inherit`, rules nested in rules (skipped, not read as the
  outer rule's), elements with more than about 9 classes.
- **Arriving:** TCP lets 256 KB be on its way (it was 32 KB, about 16 KB
  per round trip), keeps what comes after a lost piece, and states its
  segment size; an answer ends where it says it ends; waiting for the
  internet prompt is counted on its own. On a line with 70 ms of delay an
  8 MB page (1.2 MB packed) takes 1.1 s (before: 6.6 s).
- **`@container`:** only what's inside the containers that moved is styled
  again.
- **The 30 s script:** `children`, `childNodes` and `getElementsBy...` are
  live; `outerHTML` can be set; an empty box has a size, and a script that
  measures what it just changed gets a new layout (about 1 s a page at
  most, so perhaps not on CNN). A stopped script's own text is shown in
  about:console, to see the loop if CNN's is still there.
- **Memory:** each restyle kept what it made (11 MB each on GitHub's page).
- **GitHub:** svg colours from styles, `background: 0 0`, words that touch,
  text loose in a flex box, `::placeholder`, `max-content`.
- **DuckDuckGo:** keys, `beforeinput`, focus, `requestSubmit`, comments in
  the page (React finds its place by them). Enter searches and suggestions
  show. Letters typed for the address bar never reach the page's scripts.

- **A review of all this** (four areas, each finding then checked by a
  second reader) found 19 mistakes, all fixed: `mended.html` shows most of
  them. The worst: Enter on a link whose script moves the focus crashed the
  tab; % padding wasn't known when flex items were measured, so words were
  chopped; React's comments split text into pieces; pictures in closed menus
  caught clicks; tabs could use up all 16 connections by keeping idle ones
  (closed after 5 s now).

### After the second CNN test (2026-12-23)

The user's VM: arriving 2.7 s (it was 11.6), scripts 7.7 s and finished (the
30 s one is gone), layout 60 ms. Still wrong: the 40% dark sheet, and a
heading one letter a line.

- **One letter a line:** in a grid, an `auto` column took all the room and an
  `fr` one beside it got 1 pixel. Columns are now sized as CSS says (a least
  and a most for each; `min-content`, `max-content`, `fit-content()` and both
  halves of `minmax()`). And a word is never cut in a box under 10 letters
  wide: it sticks out. Found by laying out 480 random pages here and in a
  real browser: text cut there and whole in the real one went from 433
  pieces to 0.
- **Dark sheet:** three ways to hide one weren't followed (`max-width: 0`; a
  pop-up faded out in its own `style=""`; a fixed box inside one moved off
  the screen). Which is CNN's isn't known, so an empty see-through sheet over
  the whole window is now left out whatever the reason.
- **about:page, "Things that look wrong"**, names such sheets and boxes
  narrower than their words, with the rules that made them so.
- `EventSource` exists, and says it can't connect (CNN's live updates
  stopped with an error).
- A review of these changes found twelve mistakes in them, all mended:
  among others, words of neighbouring table cells printed over each other,
  strips of cards piled up, one wide card squeezed the others, and a fixed
  box inside moved words was lost. `tests/web/squeeze.html` checks them (a
  real browser also says 0 wrong there), `tests/web/narrow.html` the rest.

### After the third CNN test (2026-12-24)

White is white: the sheet was a `<div>` with `rgba(0, 0, 0, 0.4)` in its own
`style=""`, left out by the safety net. Further down, headlines lay over the
pictures in boxes 8 pixels wide, and a "403 Forbidden" page stood in the
middle. "Things that look wrong" named the boxes, and from their rules the
same could be built here:

- **`display: contents`** was taken for a block. Now such an element has no
  box, and what's in it counts as its parent's (CNN's first headline: its
  words in one column, its picture in the other).
- **`var(--a)minmax(0,1fr)`** with no space between is two columns, not none.
- **A container (`container-type: inline-size`) in a box as wide as its
  content** measured as nothing, so the box was 8 pixels wide. It gets the
  room there is.
- **Flex boxes ignored `margin: auto` and `max-width`**: a page centred that
  way sat at the left, and a "Sign in" didn't go to the right.
- **`minmax(0,1fr)` beside `auto`** keeps its longest word.
- **Requests say which page they're for** (`Referer`, and `Origin` for a
  script's), by the rules other browsers follow, and a script's own headers
  go to the page's own site. Some sites answer 403 without. Whether that's
  CNN's 403 isn't known: the report now lists what scripts asked for and
  didn't get.
- The report says each rule once (CNN sends the same ones a dozen times), and
  "How wide it is": which box makes the page narrower than the window.
- A review found 14 mistakes in these changes, all mended: a later
  `margin: 0` didn't undo `margin: auto`, absolute boxes in a
  `display: contents` element were lost, pages that ask not to be named
  (`no-referrer`) still were, and one older hole: an address with a line's
  end in it could smuggle a second request to another site.
- `tests/web/cards.html` checks CNN's patterns (a real browser says 0 wrong
  there too). 840 random pages against a real browser: closer in all 14 sets.

A script's own headers go only to the page's own site: another one would
have to be asked first (a CORS "preflight"), which isn't there yet. The
report says which were left out.

### After the fourth CNN test (2026-12-24)

No "403" any more, and whole headlines; but headlines lay over the stories
beside them, a third of the page on the right stayed empty, and there were
big grey boxes with nothing in them.

- **Only a rule's first 128 settings were read.** Found on DuckDuckGo, whose
  `:root` has 287: its spaces and sizes were all missing. Sites keep hundreds
  of custom properties in one such rule, so this touched most big sites.
  Now there's no limit (and none on how long such a name is).
- **`minmax(0,1fr)max(340px,...)`** with no space between is two columns:
  CNN's main column and its rail.
- **A `var()` that isn't set** makes its whole declaration count as "unset",
  as CSS says; `@property`'s `initial-value` and `--x: initial` count.
- **`min(100%, 640px)`, `max()` and `clamp()`** with a % went by the window's
  width, not the box's: in a box of 300 the first came out 640 wide. CNN
  gives its cards' pictures their width that way.
- **`min-width: fit-content`** counts, and a `max-width` in % leaves the
  padding out unless the box says `border-box` (both BBC's columns).
- **The report** also names words over other words (and both boxes), text off
  the side of the window, big empty boxes with a colour, and what each
  `var()` comes to.
- The review of this round stopped halfway (a spending limit), so it had only
  my own checks: 840 random pages, the memory checks, and
  `tests/web/vars.html`, where a real browser says 0 wrong too.

### After the fifth CNN test (2026-12-24)

The page fills the window, nothing overlaps. The user saved the whole page
from their own browser ("Webpage, Single File"), so for the first time every
box could be compared with a real browser's: 65% had the same width, now 96%
(2694 of 2814; the rest is mostly our wider letters). What was missing:

- `round()`; `repeat(auto-fit, minmax(25%, 1fr))`; `display: -webkit-box`
  and `inherit`; hundredths of a percent (33.33% counted as 33%).
- A flex row shares what's left again when an item stops at its least or most
  size; a `min-width` of its own counts, whatever wide thing is in it.
- A width that follows from the height and `aspect-ratio`.
- `position: relative` with offsets; `height: 100%` of a known height;
  `height: 0` with nothing cut off; a tall `line-height` (a word in the
  middle of a bar).
- `<video>`: its poster, or a box that says what it is.
- The report also says what scripts' last errors were.

`tests/web/nudges.html` checks these (a real browser says 0 wrong too). The
saved page isn't kept here: it's CNN's.

Still open: the header's links and "Sign in" are shown by a script, and the
`lazy` parts (grey boxes) fetched by one; both stopped working between tests
3 and 4. `fetch()` threw where it should refuse, and took headers from
`Object.prototype`: mended, not known to be the cause.

Not done:
- Strips of cards that scroll sideways are wrapped into rows.
- An absolute box with no positioned box around it stays at its place in
  the page, whatever `left` and `top` say (on purpose since Edition 9).
- A focused button that a page hides but doesn't blur still answers Enter.
- The empty third of CNN's card row: the cards should run off the side, and
  we can't scroll a box sideways yet; cutting them off would lose them.
- DuckDuckGo's own results page: header and no errors, but no results.
- A set height never makes a box shorter than its content (our lines are
  taller than pages expect).
- Wikipedia's infobox sticks out.

### After the sixth CNN test (2026-12-24)

"What scripts said" named it: CNN's main script was stopped by our 30 s
limit while it started the page's parts one after another, so all the parts
after that one never started (the header's buttons, the grey boxes' text).

- **Why it never ended:** its menu hides entries until the rest fit, and
  measures after each. A script got a new layout for that only if working
  out all the styles took under 1 s; since test 4 it takes 1.3 s on CNN, so
  it read the old sizes for ever. (Worked out from the two stacks, the
  saved page's header and a copy of such a menu; CNN's own code can't be
  seen from here.)
- **Only what changed is styled again** (`css_touch_...`, `struct reach` in
  `css.c`): each change a script makes marks what it can reach; for each
  sheet it's known which names stand in `:has()`, left of `+` or `~`, or
  with `:nth-child()`. One menu step on CNN's page: about 80 ms, layout
  and all (it was 1,460). Scripts' measurements are never older than three
  times what a new one costs.
- **The limit:** the first three times, the error can be caught by the
  script (a 2-line change in QuickJS), so one stuck part doesn't take the
  others with it. The report shows the code it was in.
- **The window's size:** pages now hear `resize`, `matchMedia` listeners and
  `ResizeObserver` work, and a `<body>` that a pop-up keeps at its width in
  pixels no longer stays that wide. The page that stayed 903 pixels wide
  after maximizing couldn't be made to happen here: the pop-up is a guess.
  The report now says how wide `<body>` is in the window.
- **`-webkit-line-clamp`:** headlines are cut to their two lines.
- **A review** (three areas) found 16 mistakes, all fixed. The worst: a
  crash with 16 or more `@property` rules (from round 5); `resize` came
  before the wide window's `@media` rules were in; building a long list row
  by row took time that grew with its square; a ResizeObserver was told the
  size with padding, so a box set to its own size grew for ever; a stuck
  regular expression still took everything down.
- Checked: quick against whole styling after about 350,000 random changes
  on random pages with such selectors, and on CNN's page: no difference.
- A new window size: the page is laid out in it at once; its `@media` rules
  are read a quarter of a second after the last change, then pages hear it.
- Seen, not done: in Large text, scripts are told sizes twice as big as the
  window's units.
  Test pages: `menu.html`, `stuck.html`, one more line in `nudges.html`.

### After the seventh CNN test (2026-12-25)

The user: "everything other than the 403 errors looked to be rendered
properly". The header, "Sign in" and maximizing work on the real page
(maximizing "took a little minute").

- **The 403s:** CNN's script sends `x-client-id` and
  `x-unique-deployment-key` to `content.api.cnn.com`; the Browser left out
  a script's own headers to another site. Now it does what every browser
  does (CORS): asks that site first (`OPTIONS`), sends only what it allows,
  and hands the script the answer only if the site says so. No cookies
  unless asked for and agreed. PUT, DELETE, PATCH and HEAD are sent as
  what they are (they went out as GET). Whether CNN's site says yes to
  Crimson can only be seen there; the report says why something is refused.
- **A sort that ran into the 30 s limit** (from "What scripts said"):
  probably parts of the page sorted by their places. Measuring one element
  looked at everything drawn; now it's worked out for all at once after a
  layout. 300 rows sorted, 4,248 measurements: 120 ms.
- **Timers** give way after 100 ms, so sections show as they arrive, and
  those due at once run in the order they were set.
- `XMLHttpRequest` called `onload` twice.
- The report shows a stopped script's code for timers and events too.
- **A review** found 10 mistakes, all fixed; three were holes, all about
  requests that are sent on elsewhere (redirects): cookies went along to a
  site that hadn't agreed, a redirect's own text could be read, and a yes
  given to one site was used by another in the same tab. Now a script's
  request is taken a step at a time, and each step is decided anew.
- Checked natively: 31 cases (redirects, cookies, refusals, odd headers),
  and the new measuring against the old on 6,839 elements: no difference.
- Test page: `cors.html`, with `tests/web/tools/cors.py`.

### After the eighth CNN test (2026-12-25)

The 403s are gone: CNN's site said yes. Maximizing took a few seconds. New:
"I cant scroll when the page is loading, and then ... the momentum ...
tosses me down the screen."

- **Scrolling while a script runs:** the wheel's turns waited until the
  script was done, then came all at once. Now the page scrolls meanwhile
  (as it was last laid out), also while a script waits for the network;
  and turns that did pile up go no further than one screen.
- **What took 30 s** (the report showed the code; the guess about places
  was wrong): "Your economy" sorts lists of dates with `localeCompare`,
  which built four new words for each comparison, and the engine's sort
  made 7,096 comparisons for 900 dates that were in order already. Now a
  merge sort (899), and a comparison without new words. The order is also
  that of other browsers (a, A, b, not A, B, a): of 24,000 comparisons, 40
  differ from the Mac's own, all with a Turkish dotless i.
- The half-covered box in "Your economy" is that script's, stopped half-way;
  whether it's whole now can only be seen on CNN.
- **The see-through sheet** in the report is the backdrop of a pop-up whose
  box is in an iframe (V10), most likely a subscription offer: in the saved
  page, the offers' boxes have the same z-index (999999). Not certain.
- **A review** found 9 mistakes, all fixed. The worst, a crash: an icon a
  script had taken out of the page was drawn from styles long gone. Others:
  a click could land on what had scrolled under it; the picture could mix
  two layouts; scripts saw the page move while they measured (they see it
  still now, as in other browsers); words with accents written apart, and
  capitals in Greek and Cyrillic.
- Test page: `busy.html`.

### After the ninth CNN test (2026-12-25)

"Your economy" is whole. But the page still couldn't be scrolled while its
scripts loaded, and maximizing took over 30 s. No saved copy has CNN's own
scripts, so both were looked for on a stand-in: the saved page, 7.7 MB of
scripts, styles that components bring, a card that flips.

- **First a meter:** about:page now says when the page couldn't answer you
  and what it was doing, how long the wheel's turns waited, how often styles
  were worked out, and what became of the window's last new size.
- **What it showed:** the wheel was heard only while a script *ran*, not
  while styles were worked out (up to 3 s at a time), a script was read, or
  the page laid out; and after two whole restylings in a row not even then.
  Now all of these stop for the wheel every 40 ms or so (`breathe`). The old
  layout and its styles are kept until the new one is there. On the stand-in
  the slowest turn waited 1,460 ms before, 40 to 70 ms now.
- **Maximizing:** a page still loading was told its new size only once all
  its scripts had run. Now between two of them, and a new size is heard in
  the middle of a script: right after 4 to 6 s while loading, on the stand-in.
- **Styles, over and over:** each `<style>` or `<link>` a script put in had
  all sheets read and all elements worked out again. Now only what's new is
  read (`css_update`), and only the elements its rules could be about are
  worked out. And a change reaches less: a class on `<html>` or a `<div>` put
  in `<body>` had 7,000 elements worked out again (60 ms on the Mac, over a
  second in the VM), because some rule somewhere says `[class*="x"]` or
  `:last-child`; now 1 to 3 elements (under 1 ms).
- **The gas prices' chart** never showed: CNN shows it once the card has slid
  in, and `element.animate()` never said it was over. It does now (nothing
  moves yet, but it takes its time and ends).
- **The left arrow pointed right:** `transform: rotate(180deg)` on an icon.
  Quarter turns and mirroring of an `<svg>` are done now.
- Also: `document.head` in a page that has none; text put in a `<style>`
  that's already there.
- **`color: inherit`** (and `unset`, `initial`, `currentColor`, and the same
  for a text's size, weight, slant and side, and `all: unset`) did nothing:
  links written as `a { color: inherit }` were blue, headings big and bold.
  Found by BBC's blue logo. On the saved CNN page 2,621 of 7,631 elements
  have another colour now.
- Maximizing a loaded page: shown after 0.14 s, right after 1.7 s, all done
  after 3.9 s (it first worked out all the old styles for the new width, for
  nothing).
- **`el.style`** lost the capitals of `--columnGap` and cut
  `url(data:...;base64,...)` at its ";" whenever a script changed any style of
  that element; and `setProperty(..., "important")` wasn't important.
- **A review** (three reviewers) found 19 mistakes, all fixed; most were in
  that day's work. The worst: maximizing in the middle of a script could lay
  out with styles already freed; scrolling during a new size showed memory
  never drawn; Esc during a stylesheet's fetch dropped the ones after it. An
  old one: an apostrophe in a comment ("don't") swallowed the rules after it.
- Checked: quick styling against whole, about two million random changes, 0
  differences; 7,239 turnings against matrices, 0 wrong.
- Test page: `turned.html`.

### After the tenth CNN test (2026-12-25)

The window widens at once, while loading and after; the gas prices' charts
show and the arrows work; the links are black. Nothing left that looks wrong
but the sheet (V10). The new meter still told of two things: a turn of the
wheel that waited 17.7 s, and a new size in its own styles after 57 s.

- **Every place the mouse passed** waited its turn, with the page's timers
  run between each two; a click waited behind them all, and the wheel behind
  the click. Reproduced with `queue.html`: a click answered after 12 s, the
  wide window's styles never. Now only the newest place counts, a click or a
  key goes before the timers, and what waited for a quiet moment comes
  without one. There: the click at once, the styles after 0.1 to 0.4 s.
- **Silences of 1.2 s "waiting for the network"**: between the steps of
  making a secure connection the wheel is heard now.
- That these were CNN's two waits was worked out from the report, and it was
  wrong, or not all of it: see below.

### The release, tried on CNN (2026-12-26)

The user is happy with it: "the browser does work, as long as you wait". But
the longest turn of the wheel waited 48 s (567 of 1,985 over 1/4 s), and the
window's new size was heard after 31.6 s.

- **What the code shows:** a click or a key made while a script runs waits for
  the script's end, and the wheel and a new size that come after it wait
  behind it, on purpose (`is_first_wheel`, `is_window`: the click is for the
  page as it stood). With scripts that go on for half a minute, that's half a
  minute. That it's what happened here is likely, not proven.
- **For a later version:** let the wheel and a new size pass a waiting click
  (and remember what it was on), and find which scripts run so long. Still
  silent for 1 s at a time: something in "waiting for the network".

## Risks

- Steps 2 and 3 change `layout.c` and `paint.c`, which every page uses.
- Clipping and layers add work to each scroll step.
- V7's scrolling moves pixels already drawn: a page with fixed or sticky
  layers must still be drawn whole.

## Not in V9

Iframes (planned for V10, which became the AI's; a later version: each in a process of its own, on V8's tabs), pages showing
while they arrive, partial layout, several pictures at once, real fonts.
