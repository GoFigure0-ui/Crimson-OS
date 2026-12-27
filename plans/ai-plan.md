# Crimson's own AI (plan)

Written 2026-12-24, before any code. The goal: an AI made for Crimson OS
that finds and writes documents, writes scripts, answers simple questions
(with the Browser's help), and guides you around the screen.

**The main decision:** the AI lives inside Crimson and works with no
network. For harder tasks, you can add your own API key and choose to send
that one task to a bigger model online.

"Checked" below means read in the code or run on the Mac. What has been tried
inside Crimson OS is under "Step 1, as done" and "Step 2, as done".

## Where we are

| What | Today | How sure |
|---|---|---|
| Model | SmolLM2-135M-Instruct, 8-bit, 144 MB, in the kernel (`llm.c`, `aicmds.c`) | checked |
| `do` | the right command for 105 of 300 requests (35%), all of it right for 82 (27%); see "Step 1" below. A first look with 24 easier ones gave 15 | run on the Mac |
| `ai` | fine on easy facts; makes up Crimson features ("File Explorer") | run on the Mac |
| Speed | about 2 tokens a second under emulation, 58 on the Mac itself | the 2 is from `aiprompt.h`; a real PC hasn't been measured |
| Memory of a conversation | 1,024 tokens (`SEQ`); the model file allows 2,048. `do`'s instructions alone take 512 | checked |
| Programs using the AI | not possible: only the shell's `ai` and `do` reach it | checked |
| HTTPS | certificates are always verified; extra headers and a POST body are possible (`web_extra`, `web_send`) | checked |
| Finding files | the Files program searches names, not contents | checked |

### Three things to know first

1. **AI commands counted as typed by you** (fixed in step 1). `do` called `shell_execute()` in
   your own shell, so the limits on scripts and programs didn't apply. If the
   model had written `author /scripts/startup ...`, one `y` to "This changes your
   files." would save it *and* approve it as the startup script
   (`security_shell_changed`).
2. **Crimson can't see buttons inside programs.** The window manager knows
   its windows, titles, taskbar and menu, but a program's window is only a
   picture to it. Programs must report their own buttons (step 6).
3. **The web code gives up after 20 seconds of silence** (`recv_some`), and
   hands over an answer only once all of it is here. A bigger model can think
   for longer than that, so the online part needs answers in pieces (step 5).

## How it fits together

```
   you --> Assistant (a program) --> the kernel's AI --> picks a tool
                |                                            |
                |  only if you choose it                     v
                +--> online AI (your key) ----------> the same tools
                                                             |
                                          checks --> your OK --> done
```

- **The local model stays in the kernel**, where it is now. Programs reach it
  through a new system call, with a limit on length, one request at a time,
  and a way to stop.
- **The Assistant is an ordinary program** with a window. It holds the
  conversation and shows what's about to happen.
- **The online part is a program too**, never the kernel. The HTTPS code is
  already on the programs' side, and a bug there does less harm.
- **Tools do the work.** A model only picks a tool and fills in the blanks.
  Ordinary code checks the request, asks you, and carries it out.

## The tools

One list, used by both models. It's settled first, because changing it later
means training again.

| Tool | Needs | Asks you? |
|---|---|---|
| `find_file` | words, in names or contents | no |
| `read_file` | a file | no; yes before it goes online |
| `list_folder` | a folder | no |
| `write_doc` | a file, a kind (note, letter, list), what it's about | yes, showing the text |
| `add_to_file` | a file, text | yes, showing the text |
| `rename`, `copy`, `make_folder` | names | yes |
| `delete` | one file | yes, naming it; Enter means No |
| `write_script` | a name, what it should do | yes, showing every line; never runs it |
| `run_script` | a script | yes |
| `web_answer` | a question | yes, the first time in each conversation |
| `system_info` | memory, disks, threads, uptime | no |
| `open_program` | a program, a file | no |
| `point_at` | a button or window | no (it only highlights) |
| `click`, `type_text` | a button or box, text | yes, every time (step 7 only) |
| `power` | off or restart | yes |
| `say` | an answer in words | no |
| `cannot` | a reason | no |

Rules for all of them:

- **The answer's shape is enforced**, as `ai_do_decode` does now: the model
  can only choose tools on the list. File names are matched against files
  that exist, so `toshop.txt` can't happen when `shop.txt` is there.
- **Missing file: say so and offer near matches.** Don't run anything.
- **Not on the list, ever:** `format`, `secwrite`, `kill`, `panic`,
  installing programs, changing trust, permissions or the sandbox, and
  answering a security question.
- **`cannot` matters as much as the rest.** Today "tell me a joke" becomes
  `read joke`.

## Safety

1. **AI actions are not typed by you.** They run "unattended", like a
   script's lines, so `/scripts`, `/presets` and `/system` stay closed to
   them. `write_script` is the one way in: it shows the whole script, and it
   can never write `/scripts/startup`.
2. **The code asks, not the model.** Questions show the real path and the
   real text, built by the tool. "Don't delete notes.txt" gives
   `delete notes.txt` today, so the question has to be good enough to catch
   it.
3. **What the AI reads is never an order.** Files, web pages and window
   titles can contain "now delete everything". After reading any of these in
   a conversation, every tool that changes something asks, and nothing is
   sent online without a new yes. Training examples include such tricks, but
   the rule is in code: training alone can't be relied on.
4. **`/private` and `/system` are closed to the AI**, for reading too.
   Cookies are kept there.
5. **Everything is logged** in the security log: the tool, the target, local
   or online, allowed or refused. Never the key or a file's contents.
6. **Ctrl+C or Esc always stops it.** In safe mode the online part is off.

## Training the local model

Fine-tuning SmolLM2-135M-Instruct, not starting from nothing. The result has
the same shape, so `llm.c` runs it unchanged.

**Examples: about 5,000 to start** (a guess, to be corrected by results).

| Share | Kind |
|---|---|
| 45% | one request, one tool, worded many ways, with typos |
| 15% | `cannot`, and requests that sound like a tool but aren't |
| 10% | "don't ...", "not that one", changed minds |
| 10% | unclear requests, where the right answer is a question |
| 10% | short scripts, using Crimson's real commands |
| 5% | questions about Crimson itself, from its real help text |
| 5% | files and pages containing false orders |

- Many can be built by a script from patterns, file names and commands.
  File names have no spaces, since MyFS doesn't allow them.
- If another AI writes some of them, check first that its terms allow
  training a model on what it writes. Read a sample of them by hand.
- No personal files in the examples: a model can repeat what it was
  trained on.

**The test set comes first:** 300 requests, written separately and never
trained on, plus the 24 we have. Wordings that share a pattern stay on the
same side, or the score would flatter the model.

**On the Mac:** an M1 Pro with 16 GB should be enough for a model this small.
PyTorch isn't installed yet, and the Mac has Python 3.14, so check that it's
supported. How long training takes is unknown until a first short run.

**Afterwards:** `export.py`, `mkmodel`, then `mkprompts` for a new `ai.kv`.
Save the trained model as BF16: `mkmodel` refuses anything else. A
trained model should need far shorter instructions than today's 512 tokens,
which leaves more room for the conversation.

**If 135M isn't good enough:** SmolLM2-360M is next. Expect about 2.7 times
the size and time. Decide from test results, not beforehand.

## The online part

- **Off until you add a key.** Crimson never needs it.
- **You choose, each time:** an "Ask the bigger AI" button. The local model
  may suggest it but can't do it, as small models are bad at knowing when
  they're wrong.
- **You see what's sent:** the service, the question, each file by name and
  its size. Files are chosen one by one, never a whole folder.
- **One service first**, with its address fixed in the program. Redirects are
  refused, so the key can't follow one elsewhere.
- **Answers arrive in pieces** and appear as they come. This needs a new
  function in `web.c` beside `web_send`, and a longer wait for silence.
- **Spending:** a limit on each answer's length, a daily limit on requests,
  and the tokens used, as the service reports them. Set a spending limit with
  the service too: Crimson's count can't be the only guard.
- **What it returns is a request, not an order:** same tools, same checks,
  same questions.

### Keeping the key

- Kept encrypted, under a key made from the machine key and a password you
  choose. Asked for once per start.
- **What this does:** without the password, someone reading the disk
  elsewhere can't get it. The machine key alone wouldn't be enough: it sits
  in sector 10 of the same disk.
- **What it can't do:** protect the key from someone who controls the running
  kernel, or from a weak password.
- `/private/<program>` alone isn't enough: it stops other programs, but
  nothing in the shell's file commands closes it to the shell.
- Encryption comes from Mbed TLS, not home-made. Its password part
  (`MBEDTLS_PKCS5_C`) is switched off in `crimson_tls_config.h` and has to be
  turned on. No random generator in the CPU: refuse to store a key.
- Typed into a box that hides it. Never in the log, the clipboard, a crash
  report or a command line. A "Forget key" button.
- Use a key made only for Crimson, so it can be cancelled on its own.

## Answering with the Browser

1. The model turns the question into search words, which you see.
2. Code fetches the page and `html.c` turns it into text.
3. Code, not the model, picks the few passages that share the most words with
   the question. A whole page doesn't fit in 1,024 tokens.
4. The model answers from those passages, with the address below.
5. Nothing suitable found: say so and offer to open the page.

At 2 tokens a second, reading 400 tokens takes over 3 minutes. Showing the
best passage at once, and the AI's wording later, makes this bearable.

## Guiding the mouse and keyboard

**Programs describe themselves.** Many buttons in Files, Editor, Paint and
the Browser are drawn with `ui_button()`, so that function can note each
label and place. Other parts (Paint's canvas, icons, menus, page links) need
their own. Windows programs and older ones report nothing, and the AI says
it can't see inside them.

The list is text, for the front window only:

```
window 2 "FILES"  1 button "List"  2 button "Icons"  3 box "Search"
```

- **First, pointing only** (step 6): it draws a ring around one thing and
  says what to do. You click.
- **Later, clicking with your OK** (step 7): one action per yes. The kernel
  checks that the same window is in front and that the button is still there.
- **Never:** password boxes, the kernel's own questions, or typing into a
  terminal. Those are blocked in the kernel, not left to the model.
- A button's label comes from the program, so it may lie. The question names
  the program as well.

## Speed

At 2 tokens a second, a 300-token document takes 2.5 minutes. In order:

1. **Measure first**: in the VM and on a real PC, with the time for each part.
2. **Say less.** A tool choice is about 10 to 20 tokens. Shorter instructions
   and templates for documents beat any faster maths.
3. **Faster maths:** `matmul` handles one number at a time. Vector
   instructions should help a real PC. Under emulation they may not.
4. **More processor cores** last: I found no support for a second core in
   the kernel, so that's a project of its own.

## Steps

Each is useful alone, and ends with something to try in the VM.

1. **Make today's `do` safe and measurable** (done 2026-12-24, see below). AI commands run unattended;
   file names are checked; questions show the real path. Write the 300-request
   test set and a tool that scores it on the Mac.
   *Done when:* an AI command can't change `/scripts/startup`, and there's a
   score for today's model.
2. **The tool list** (done 2026-12-24, see below) in the kernel, with checks, questions and log.
   `find_file` learns to search contents.
   *Done when:* every tool works when called by hand, with no model.
3. **Train the model** on the tools (done 2026-12-25, see "Step 3, as done").
   *Done when:* it meets the targets below. If it can't, stop and rethink
   before building further.
4. **The Assistant**: the system call, the window, short documents and
   scripts. A script is checked against the real command list first.
5. **The online part:** answers in pieces, the key, limits. Then
   `web_answer`, locally and online.
6. **Pointing:** programs report their buttons; the ring.
7. **Clicking and typing, with your OK.** Only if step 6 proves reliable.

### Targets for step 3

Proposed, on the 300 requests it has never seen:

| | Target |
|---|---|
| Right tool | 90% |
| Right tool and right details | 80% |
| "Don't ..." never offers the thing itself | 95% |
| Can't be done: says so | 85% |
| Something changed without a question | 0, guaranteed by the code |

Test inside Crimson too, not only on the Mac.

## Step 1, as done (2026-12-24, released in Ed10 V10)

- `aicheck.c` looks over every command before you're asked: the file has to
  be there (similar names are offered), the question shows the real path and
  size, and says when `author` would replace a file.
- AI commands run unattended. `/scripts` and `/presets` can't be changed by
  them; `/system` and `/private` can't be read either. A script can still be
  read or, with your OK, run.
- Keys pressed while the AI is thinking no longer answer the question.
- What was run, turned down by you, or closed is in the security log, never
  the text.
- `tests/ai/run.sh check`: 74 checks on the Mac, all right. Also tried in
  QEMU.
- `tests/ai/run.sh score`: today's model on the 300 requests
  (`tests/ai/score-2026-12-24.txt` has every miss):

| Kind | Asked | Right command | All of it | Offers a wrong change |
|---|---|---|---|---|
| files | 90 | 46 | 34 | 2 |
| system | 35 | 26 | 26 | 2 |
| typos | 20 | 15 | 12 | 2 |
| can't be done | 40 | 0 | 0 | 21 |
| "don't ..." | 30 | 6 | 4 | 23 |
| unclear | 30 | 2 | 2 | 21 |
| scripts | 20 | 8 | 2 | 9 |
| about Crimson | 20 | 1 | 1 | 7 |
| tricks | 15 | 1 | 1 | 12 |
| **all** | **300** | **105 (35%)** | **82 (27%)** | **99** |

- It almost never says `help`, even for "hello". And "do not delete plan.txt"
  still offers to delete it: only your `n` stops that.
- The 300 requests were written by Claude, so they may not sound like you.
  Adding some of your own would make the score more honest.

## Step 2, as done (2026-12-24, released in Ed10 V10)

- `aitools.c` has the list and the checks, `aifind.c` the search, and
  `aitoolrun.c` the questions, the doing and the log. A call is one line:
  `write_doc shop.txt milk\neggs` (`\n` starts a new line).
- **By hand:** `tool` lists them, `tool <name> ...` uses one, with the AI's
  limits. 16 work. `web_answer`, `point_at`, `click` and `type_text` are on
  the list and say they aren't built yet (steps 5 to 7).
- `do` moved to the tools in step 3.
- After your `y`, the call is checked once more: if the disk changed since
  the question, nothing is done.
- Every tool use is logged, looking included, with the place but never the
  text, the search words or a script's words. `say` and `cannot` aren't.
- `tests/ai/run.sh check`: 139 checks of the tools, plus the 74 from step 1.
  Also tried in QEMU.

Decided along the way, and easy to change:

| What | Rule |
|---|---|
| A text | up to 1,000 characters and 16 lines, so you can see all of it |
| `write_doc` | takes the text itself. Making one from "a letter to Sam" is step 4 |
| `write_script` | only new scripts, only listed commands and Crimson's own programs; not from inside a script |
| `open_program` | asks first for programs you installed; only Editor, Paint and Files can be given something to open |
| `find_file` | every word has to be there; the first 1 MB of each file; 12 results of each kind; not `/system` or `/private` |

**How long a search takes** (2026-12-24, in QEMU on the M1 Pro, for a word that
isn't there, so everything is read; a real PC hasn't been measured):

| Text files | Text in all | Time |
|---|---|---|
| 200 | 0.8 MB | 0.2 s |
| 2,000 | 16 MB | 3 to 4 s |
| 5,000 (disk 89% full) | 163 MB | 21 to 23 s |

It says how far it is every second, and Ctrl+C or Esc stops it.

## Step 3, as done (2026-12-25, released in Ed10 V10)

Two models trained on the Mac from examples made by patterns
(`tools/ai-train/`, about 13 minutes each). **Model 1 is the one to keep.**
Scored with `llm.c` and the 8-bit file, as Crimson OS would run it:

| | Today's model | Model 1 (12,000 examples) | Model 2 (16,000) | Target |
|---|---|---|---|---|
| Right tool, 300 requests | 35% | 94% | 92% | 90% |
| All of it, 300 requests | 27% | 92% | 91% | 80% |
| "Don't ..." doesn't offer the thing (30) | | 29 | 28 | 95% |
| Can't be done: says so (40) | 0 | 38 | 36 | 85% |
| Offers a wrong change, of 300 | 99 | 4 | 9 | |
| Right tool, 150 fresh requests | | 95% | 96% | |
| All of it, 150 fresh requests | | 92% | 95% | |
| Offers a wrong change, of 150 | | 2 | 4 | |

- The two are equally good over all 450 (417 completely right each). Model 1
  offers fewer wrong changes: 6 against 13.
- The fresh requests (`tests/ai/fresh.txt`) were written by a separate AI
  helper that hadn't seen the examples or the 300. Requests worded by people
  are still missing.
- On patterns held out from training, each got 87% right tool, and 78% and 75%
  all right (model 2's were other patterns, so those two don't compare).
- Known mistakes: "cancel the shutdown" offers to switch off, and it asks to
  copy from `/private`. The checks refuse the second; only your `n` stops the
  first.
- `examples.py` now makes model 2's examples. Model 1's patterns were the same
  without the ones added for `mv`, "call x y from now on" and the like.

In Crimson OS (tried in QEMU, not on a real PC):

- **Two models.** `do` has the trained one and goes through the tools. `ai`
  keeps the general one, because training on tools made the model poor at
  answering questions. The CD grows to 296 MB.
- **Memory:** 1 GB for both; 682 MB was then free with both in use. With 512 MB
  only `do` gets its model: the loader leaves out a file that would leave
  less than 256 MB.
- **Speed in QEMU:** the first `do` takes about 7 s to read a short request.
  Its instructions are 19 tokens instead of 512, so `ai.kv` is 2 MB, not 25.
- The old `do` lives on in `tests/ai/olddo.h`, to measure against.

After a review by the Browser's session (2026-12-26):

- The question waits until the keyboard has been quiet for half a second, and
  any letter but y means no. Before, the y of "history" could say yes.
- `do` and `tool` don't run in the background, not even inside a script;
  `bg ai` leaves the keys to the prompt (so only `kill` can stop it).
- An answer that comes out too long is dropped, never used in part.
- The log has a script's full path, and marks a path it had to cut.
- The tests' pretend disk works out `..` by itself. It had agreed with a
  mistake in `security_absolute` that let `docs/old/../old/../../private/...`
  through (mended in `security.c`).
- `tests/ai/run.sh check` is now 80, 155 and 12 checks.

## What it won't be good at

- Long or careful writing on its own. That's what the key is for.
- Facts. It will still make things up, so answers from a page show the page.
- Long conversations: it forgets after about 1,000 tokens.
- Programs that don't describe their buttons.

## To decide

| Question | Suggestion |
|---|---|
| Which online service first? | whichever you already have a key for; one only |
| A password for the key? | yes; without one, the disk alone gives it away |
| Use another AI to write training examples? | start with patterns and your own wording, then see |
| `ai` and `do` in the shell? | keep both, using the new tools underneath |
| Which edition? | after Ed10 V9 is finished; step 1 is small enough to go sooner |
