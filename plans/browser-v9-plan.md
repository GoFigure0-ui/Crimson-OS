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
| CNN | nearly empty when last checked | not known: CNN refuses this network (HTTP 451), and we don't work around that | needs a look from your VM |

**Corrections:** the V8 README says BBC's stories don't show. They do:
they start further down. DuckDuckGo's main site isn't blank any more.

## Steps

1. **Quick fixes** (small; done 2026-12-22, released on their own as V8.1)
   - Moving a node before itself does nothing; `replaceChild(x, x)` too
     (now it would take x out). A test page, `tests/web/moving.html`.
   - `performance.clearMarks`, `clearMeasures` and marks that are kept.
   - Correct the README. Keep the QEMU harness in the repo
     (`tests/tools/`): the scratch folder has been wiped twice.
2. **Rows and grids** (the biggest visible change)
   - Inline-blocks inside inline-blocks side by side.
   - Grid: start lines, `grid-row`, row spans, `grid-template-areas`
     (this also fixes grid tests 4 and 5).
3. **Layers**
   - `z-index` order, `overflow: hidden` clipping, `translate()`.
   - Pictures over their grey boxes (BBC), closed side menus out of the
     way (DuckDuckGo).
4. **`::before` and `::after`** with text or a box.
5. **The sites:** GitHub's heading, DuckDuckGo's search box, Wikipedia's
   infobox. Then measure against V8, the test pages, README, release.

After each step: every test page compared with V8 pixel by pixel (changes
only where meant), and Wikipedia's timing (V8: arriving 350-390 ms, a
scroll step 20-25 ms; styles 330-400 ms and layout 60-70 ms) no worse.

## Risks

- Steps 2 and 3 change `layout.c` and `paint.c`, which every page uses.
- Clipping and layers add work to each scroll step.
- V7's scrolling moves pixels already drawn: a page with fixed or sticky
  layers must still be drawn whole.

## Not in V9

Iframes (V10: each in a process of its own, on V8's tabs), pages showing
while they arrive, partial layout, several pictures at once, real fonts.
