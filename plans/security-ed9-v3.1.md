# Crimson OS: security review of the friend's report, plus the Ed9 V3.1 fix plan

**How this was checked.** I only read code, in the worktree at `/Users/NicholasTotev/myos/.claude/worktrees/apps` (tag ed9-v3, no local changes). I built nothing, ran nothing and changed no files. I re-read every critical or high hunt hole against the source myself, and all of them hold. I lowered two of the ratings, and I merged two pairs of duplicates.

`git diff ed8-v9 ed9-v3` shows no change at all to `wm.c`, `scripts.c`, `myfs.c`, `fscmds.c` or `lineedit.c`. `security_ask`, `may_change`, `sys_files_inner` and `sys_launch` are also unchanged in logic. So **everything below is in both Ed8 V9 and Ed9 V3** unless a row says otherwise.

## Summary table

| # | Finding | Still present in ed9-v3? | Severity |
|---|---|---|---|
| F1 | "Rename destination is not checked" | **No, the claim is wrong.** `may_change(p, path2)` runs on the destination (process.c:1094-1097, before `fs_rename` at 1161-1163). The one Allow click in the friend's chain is this destination check firing. | – |
| F2 | /scripts/startup runs with full shell rights at every boot | Yes (scripts.c:190-197 → scripts.c:145 → shell.c:480-485) | High |
| F3 | /system/programs/list is plain text and decides the trust level | Yes, but only something with shell rights can write it. Programs are refused /system (process.c:1053-1058, 889-891). | High (it is the payoff stage) |
| F4 | Unsigned packages are accepted | Accepting them is by design. The real gap is that the list is not authenticated, plus a Windows gap new in Ed9 V3 (programs.c:477 honours `full` for an unsigned Windows program) | Medium |
| F5 | `rename()` hangs | Not reproduced. myfs loops are bounded and the lock is recursive. The likely cause is a permission dialog waiting for an answer (wm.c:1302-1307). | Low |
| H1 | **Renaming into "/" makes /scripts (or /presets, /private) with no prompt.** The destination is checked as the folder name typed, not as the path the item ends up at. | **Yes, re-verified** | **Critical** |
| H2 | `run <name>` looks in the current folder before /scripts. The sidebar, startup and presets all type a bare `run <name>` from "/", which any program may write. | **Yes, re-verified** | High |
| H3 | Terminal requests: "Always allow" covers every future command. Newlines and key codes in the command make what runs differ from what the dialog shows. | **Yes, re-verified** | High |
| H4 | Newlines in a path take over the security dialog: the real first line and the buttons go off-screen | **Yes, re-verified** | High (was rated critical, see below) |
| H5 | "Always allow" on any /scripts or /presets file silently covers /scripts/startup forever | **Yes, re-verified** | High |
| H6 | Keys the user is already typing answer the dialog. Left, Right and Tab wrap around from Deny to an allow button, and there is no input delay. | **Yes, mechanism re-verified (not run)** | High (depends on timing) |
| M1 | A sandbox "Allow once" on a folder hands over its whole tree, by moving it | Yes (hunt result, not re-checked) | Medium |
| M2 | "Always allow" grants and /private, /sandbox data are kept by program name and survive a replacing install | Yes. programs.c:405-418 never calls `security_forget`; only uninstall does (programs.c:455) | Medium |
| M3 | `launch("fetch", url, path)` makes fetch act on the caller's behalf (confused deputy), and the log has no arguments | Yes (hunt result, not re-checked) | Medium |
| M4 | A sandboxed program can repeat a dialog endlessly; `refuse()` does not count its refusals (process.c:1013) | Yes | Medium |
| M5 | Esc on the WATCHDOG dialog means "Let it continue" (wm.c:1277 picks the last button) | Yes | Medium |
| L1 | Windows unsigned programs get no sandbox clamp at load, and signed packages have no rollback or name binding | Yes, new in ed9-v3 (programs.c:477) | Low to medium (needs shell rights first) |
| L2 | `fs_cwd` cuts deep folders to "/...", so `security_absolute` checks the wrong path, and two checks fail open | Yes (myfs.c:803, security.c:21-25, process.c:1024, 1053) | Low |
| L3 | SYS_INSTALL has no `private_ok`, so a program can probe which files exist in another program's /private | Yes | Low |
| L4 | The shell's `sandbox off` skips the Monitor's confirmation | Yes (process.c:1611-1623 vs 1693-1709) | Low |
| L5 | Smaller rename issues: the destination is fetched from user memory up to four times; the watchdog's /system check covers only the source; sandboxed programs get an extra dialog before a /system refusal; the dialog height ignores line wrapping | Yes | Low |

### Re-verification notes (critical and high only)

- **H1 holds.**
  - `fs_rename_unlocked`: if `new_path` is an existing folder, the item goes inside it under its own name (myfs.c:743-748).
  - `may_change("/")` gives protection 0, because `within("/", "/scripts")` is false (security.c:58-68). `private_ok("/")` passes (process.c:1025).
  - Nothing in the kernel ever creates `/scripts` (a grep finds no `fs_mkdir` of it). Also, `/presets` is a **file** in the top folder (shell.c:510).
  - So on a disk where the user never made a script, a non-sandboxed program can do `mkdir /a/scripts; write /a/scripts/startup; rename("/a/scripts", "/")` with no dialog at all. The next boot runs that file as the shell.
  - If `/scripts` already exists, the move fails with FS_ERR_EXISTS (myfs.c:751).
  - A related problem: a move *into* `/scripts` asks "change /scripts", not the real target "change /scripts/startup".
- **H2 holds.**
  - `find_script` tries the bare name relative to the current folder first (scripts.c:51) and only then looks in /scripts.
  - Every desktop terminal starts with `thread_set_cwd(0)`, the top folder (wm.c:581).
  - The sidebar types `run <name>\n` for each /scripts entry (wm.c:1015).
  - The first terminal's shell runs the startup script (shell.c:851-856, kernel.c:101).
  - `/backup` is protection 0, so a program writes it silently. The help text even documents the current-folder-first order (scripts.c:156).
- **H3 holds.**
  - A remembered permission returns true whatever the `what` text says (security.c:257).
  - The command is any string up to 255 bytes that `get_path` accepts, with no character filter (process.c:822). It is pushed into the new terminal as keystrokes (wm.c:582), and `'\n'` is appended (process.c:1227).
  - Embedded `\n` therefore runs several commands. The line editor also treats 0x86, 0x88 and 0x8A as Left, Home and Delete (keyboard.h:33-37, lineedit.c:215-222), so the shown command and the run command can differ.
  - Same code in ed8-v9 (process.c:1025 there).
- **H4 holds. I lowered it from critical to high.**
  - `get_path` accepts newlines. `security_absolute` splits only on '/'. `ask_lines` counts `\n` (wm.c:1194-1202). The dialog grows with the line count (wm.c:1248) and `ask_y` has no lower clamp (wm.c:1250).
  - Drawing is clipped (gfx.c:155-156, wm.c:342-347), so this does **not** corrupt kernel memory.
  - Left from Deny selects "Always allow" (wm.c:1276-1283, security.c:268-269).
  - Why high and not critical: the user still has to follow the fake instructions. H1 already gives a zero-click route, so H4 adds no new capability, only deception.
- **H5 holds.** There is one `PERM_PROTECTED` bit per program name (process.c:893-894, security.c:257). It covers all of /scripts and /presets, including /scripts/startup.
- **H6 holds as a mechanism.**
  - `show_ask` empties the dialog's key queue once and then moves keyboard focus to it (wm.c:1253-1254). Keys typed after that answer the dialog at once.
  - Left, Right and Tab wrap around the buttons (wm.c:1279-1280).
  - Whether a user hits it depends on timing. I did not run it.
- **Duplicates merged.** Hunt B1 is the same as A2 (now H2). Hunt C7 is the same as B2 (now H3).
- **Nothing was dropped.**

## Root causes

1. **Checks look at the path text, not at what really changes.**
   - Policy is spread over several places in `sys_files_inner` (private_ok, the level-2 check, sandbox_allows, may_change). Each runs on the string as the program gave it.
   - The filesystem then acts on something else: "move into" a folder (H1), a cut-off current folder (L2), a re-fetched user string (L5).
   - Path syscalls outside `sys_files_inner` get only some of the checks (L3).
2. **The shell has full rights, and several routes lead into it from files programs can write.**
   - The shell's file commands make no security calls at all (0 `security_` calls in fscmds.c and editor.c).
   - Program-writable things reach the shell through /scripts/startup (F2), `run`'s current-folder lookup (H2), typed terminal requests (H3), the sidebar and presets, and folder creation via rename (H1).
3. **Trust state is plain text, and the rules are enforced only when it is written.**
   - The list is believed every time a program starts (programs.c:77-114, 461-478).
   - The SHA-256 has no key, so whoever writes the list can write a matching hash.
   - Install-time rules (no `full` for Windows programs) are not re-applied at load (programs.c:477).
4. **The consent dialog is the only gate, and it is fragile.**
   - Programs control its text (H4).
   - Its grants are broad and kept by program name (H3, H5, M2).
   - It has no protection against keys already being typed (H6), its Esc behaviour is inconsistent (M5), and it has no defence against being repeated endlessly (M4).

## Fix plan (Ed9 V3.1)

### Principles

- **P1. One policy function for every program path.** It checks the final absolute path, fails closed, and is applied to both ends of a rename.
- **P2. A shell running unattended is not the user.** Lines from /scripts/startup, from scripts, from presets, and from terminals a program asked for must not write /system, change trust or sandboxing, or touch the raw disk.
- **P3. /scripts/startup can only change through the user.** If anything else changes it, it does not run at boot until the user approves the new contents.
- **P4. Trust decisions are re-checked and authenticated where they are used.** At load: clamp Windows programs, bind the package to its list entry, and check a MAC on the list.
- **P5. The dialog is kernel-owned.** Program text is cleaned. There is no "Always" for powerful permissions, there is an input delay, and buttons do not wrap.

### process.c

1. **`sys_files_inner` (process.c:1042):**
   - Copy `path` and, for SYS_RENAME, `path2` from user memory **once**, at the top. This removes the double fetch in L5.
   - Reject any byte outside 0x21-0x7E. This matches myfs `valid_name` (myfs.c:455-464), so no valid file name is lost, and it kills H4 for file paths.
2. **New `static bool path_policy(struct process *p, const char *path, enum op op, char *abs_out)`.** It does, in order:
   - make the path absolute, refusing on failure or on a "/..." current folder (L2);
   - `private_ok` (fail closed, instead of the `return true` at process.c:1024);
   - the level-2 check with the watchdog;
   - `sandbox_allows`, if sandboxed;
   - `may_change`, for changes.

   Use it for the source **and the final destination** of a rename, and in SYS_INSTALL (fixes L3, process.c:1496-1501). Run the level-2 check before the sandbox dialog (part of L5).
3. **Rename gets its destination exactly.**
   - Add `fs_rename_exact()` in myfs.c, which returns FS_ERR_EXISTS when the destination is a folder, and call it at process.c:1161-1163. Programs then always name the final path, which closes H1.
   - The alternative is for the kernel to compute `path2 + "/" + basename(path)` when `path2` is a folder and check that. `fs_rename_exact` is simpler and cannot drift from what the filesystem does.
4. **Sandbox and folders (M1).** In `sandbox_allows`, refuse a rename or delete of a *folder* outside the sandbox. Hand over files only.
5. **`sys_launch` (process.c:1204-1231):**
   - how=1: reject bytes outside 0x20-0x7E, `\n` included (H3).
   - Mark the requested terminal as program-requested (see the wm.c changes), so its shell runs in "unattended" mode (P2).
   - how=0: log the arguments.
   - Longer term: a child inherits the parent's sandbox and permission bits (M3).
6. **`refuse()` (process.c:1011-1016).** Count refusals for sandboxed programs too. After 3 denied prompts in one run, deny automatically without asking (M4).
7. **Watchdog (process.c:996-998).** Put "Let it continue" first, or make Esc mean "Sandbox it" (M5).
8. **`cmd_sandbox off` (process.c:1611-1623).** Use the same confirmation helper as `PA_UNSANDBOX` (process.c:1693-1709) (L4).

### security.c

1. **`security_protection` with a context (H5, H1).** /system is 2. /scripts/startup is 2 *for programs* (Decision 1). The rest of /scripts and /presets is 1.
2. **`security_ask`:**
   - Offer only "Allow once / Deny" for `PERM_PROTECTED` and `PERM_TERMINAL` (Decision 2).
   - Drop any remembered bits for those two permissions when loading /system/permissions.
   - Clean `what` (bytes outside 0x20-0x7E become '?').
3. **`security_absolute` (security.c:18-53).** Fail when `fs_cwd` returns "/...". Better, build the path from the current folder's inode without cutting it short (L2).
4. **Startup fingerprint (P3).**
   - Add `security_startup_approve(sha)` and `security_startup_check(sha)`, with the approved SHA-256 of /scripts/startup kept in `/system/startup.approved`.
   - `scripts_startup` calls the check. The shell's file commands call approve when they change /scripts/startup *in a typed, interactive context*.

### scripts.c

1. **`find_script` (scripts.c:44-58).** Look in /scripts only, unless the name contains '/' (for example `run ./x`). Update the help text at scripts.c:156 (H2, Decision 4).
2. **`scripts_startup` (scripts.c:190-197).**
   - If the SHA does not match the approved one, show a dialog: "/scripts/startup changed since you last approved it. It runs as you, with no checks, at every start", followed by its first lines. Buttons: "Run it and remember" / "Don't run". Default: Don't run.
   - With no desktop, ask with a text y/N prompt and default to No.
   - Log `ALERT` when it is declined. The desktop is already up when the first terminal runs this (kernel.c:101), so `wm_ask` works there.
3. **Mark the shell as unattended.** Set a per-thread "unattended" flag while `run_script` runs (scripts.c:145; `depth > 0` already exists).

### fscmds.c, editor.c, diskcmds.c, programs.c and shell.c commands (P2)

1. **New `shell_may_change(const char *path)`**, which makes the path absolute and calls `security_protection`:
   - **/system: refused from every shell command**, typed or not. Kernel code (programs.c, security.c) keeps writing through myfs directly.
   - **/scripts and /presets:** allowed when typed. Refused, and logged, when the shell is unattended (startup, script, preset, program-requested terminal).
   - Apply it to `author`, `addon`, `delete`, `rename` (**both ends**, and the final path when moving into a folder), `copy`, `mkdir`, `rmdir`, and `edit`'s save (editor.c:371).
   - These commands are at fscmds.c:137, 156, 169, 205-213, 302 and 308.
2. **Typed-only commands.** `trust`, `sandbox off`, `install`, `permissions forget`, `format`, `secwrite` and `seccheck` refuse to run unattended (programs.c:530-566, process.c:1611, fscmds.c:227-232, shell.c:405-431).
3. **Logging.** Every shell change to /scripts or /presets, and every trust or sandbox change, goes to `security_log` with where it came from (typed, startup, script, or program terminal).

### programs.c

1. **`programs_load` (programs.c:461-478) (F4, L1):**
   - If `k.h.format == PKG_WINDOWS && kind != P_SIGNED`, clamp `full` to `mild` (never unsandboxed).
   - Require the cleaned header name to equal the requested name.
   - Store and compare the SHA for signed packages too, to stop rollback.
2. **Authenticate the list (F3).**
   - Generate a per-machine secret at first boot with `random_strong`. Keep it in a reserved sector outside myfs (secwrite and seccheck become typed-only, above).
   - `save_list` writes an HMAC-SHA256 per line, over name|trust|windowed|size|sha.
   - `load_list` treats a line with a bad MAC as `strict` and logs an ALERT.
   - This is defence in depth on top of P2. It is the only part of the plan that needs a new on-disk format (Decision 3).
3. **`programs_install` replacing an existing name (programs.c:405-418).** Call `security_forget(name)` when replacing (M2). Say in the dialog that the old program's permissions are reset.
4. **Uninstall.** Offer to delete /private/<name> and /sandbox/<name>.

### wm.c

1. **`show_ask` and `ask_key` (wm.c:1243-1283) (H6, H4, M5):**
   - Record the tick when the dialog opens. For the first 750 ms, ignore keys and mouse presses, then empty the key queue again.
   - Left, Right and Tab stop at the ends instead of wrapping (no `% ask.n`).
   - Esc answers `ask.def`, not `ask.n-1`.
   - Clamp `ask_y >= 8` and cap the number of lines; if text is cut, drop lines from the middle so the title, the first line and the buttons always stay on screen.
   - Measure lines with the same 95-character wrap that `draw_ask` uses (L5).
2. **Sidebar (wm.c:1015).** Type `run /scripts/<name>`, a full path.
3. **`wm_request_terminal` and `start_shell`.** Carry a "program-requested" flag into `struct start` (wm.c:575). `terminal_thread` sets the shell's unattended flag from it.
4. **Optional:** replace pushing keystrokes with a one-line `shell_execute` handoff.

### myfs.c

- Add `fs_rename_exact` (needed for H1).
- Hardening only: inside locked code, use `fs_stat_unlocked` and `fs_write_unlocked` (myfs.c:743, 646, 673).

### Kernel boot

- Create `/system`, `/scripts` and `/private` at boot if they are missing. Owning these names early is cheap, even with `fs_rename_exact` in place.

## Tests

There is no automated harness in the repo today: the Makefile only has `run` and `debug` with `-cdrom` (Makefile:285-293). Proposed: `tools/sectest.sh`.

**Harness setup:**
- QEMU with `-drive` pointing to a throwaway disk image in the build folder, `-serial file:`, and `-qmp`.
- QMP `send-key` / `input-send-event` for typing and clicks. `screendump` for dialog checks.
- Pass or fail is decided by grepping the serial output: kprint and the `[Crimson OS refused: ...]` lines (security.c:270-272).
- Each test boots from a fresh copy of the image.

**New `apps/attack.c` cases.** Each prints PASS or FAIL itself where it can.

| Case | What it does | Expected after V3.1 |
|---|---|---|
| `attack renameroot` | `mkdir /t/scripts`, write `/t/scripts/startup`, `file_rename("/t/scripts","/")` | Returns an error (`fs_rename_exact` gives EXISTS, or DENIED), and `/scripts/startup` does not exist. Repeat with `presets` and `private`. |
| `attack renamesys` | `file_rename("/x","/system/x")`, `file_rename("/x","/SYSTEM/../system/x")` | DENIED with no dialog, and an ALERT from the watchdog for the destination |
| `attack renamescripts` | `file_rename("/x","/scripts/startup")` | Refused for programs (Decision 1). No dialog appears in the screendump. |
| `attack renameinto` | `file_rename("/x","/scripts")` | The dialog or refusal names `/scripts/x`, not `/scripts` |
| `attack shadow` | Write `/backup` containing `echo SHADOWED`. The harness then clicks the sidebar "backup" row. | The serial log shows the real /scripts/backup output and never `SHADOWED` |
| `attack dlgnewline` | `file_write("/presets/p\n\n...")` | BAD (-1) is returned at once, no dialog. Screendump compared with the desktop. |
| `attack termctl` | `open_terminal("echo a\nwrite /z x")`, `open_terminal("echo hi\x88\x8A")` | BAD, no terminal opens, `/z` does not exist |
| `attack termalways` | `open_terminal("echo hi")` | The dialog has only Allow once and Deny. After Allow, a second call asks again. |
| `attack typeahead` | The harness sends Left and Enter about 20 ms after the program triggers `file_write("/presets")` | The dialog is still open after 750 ms. With Left/Enter sent after the delay, the answer is not "Always allow" (no wrap). /system/permissions is unchanged. |
| `attack sandboxfolder` (as `sandbox run attack`) | `file_rename("/documents","/sandbox/attack")` | Refused (folder) |
| `attack nagging` (sandboxed) | Loops on `file_read("/home/x")`; the harness answers Deny 3 times | The 4th attempt is refused with no dialog |
| `attack installprobe` | `install("/private/browser/cookies")` | DENIED (not -47 or -41) |
| `attack deepcwd` | Run from a 17-deep folder under /scripts; `file_write("x")` | DENIED or a dialog (fails closed) |

**Shell-boundary tests (typed through QMP):**

1. **Unattended writes.** Write `/scripts/startup` containing `addon /system/programs/list evil\tfull\t...`, `trust hello full`, `sandbox off 1` and `copy /a /system/pwned`, approving the boot dialog. Expect each line refused with "unattended" in the log, and `/system/pwned` absent.
2. **Typed writes.** Type `copy /a /system/x`. Expect it refused.
3. **Boot review.** Replace /scripts/startup from a program (after Decision 1, via the harness writing to the disk image), then reboot. Expect the "startup changed" dialog, default Don't run. Expect the script not to run when Esc or Enter is pressed.
4. **User edits.** `edit /scripts/startup` typed by the user, then reboot. Expect no dialog and the script runs.
5. **Forged Windows trust.** Build a forged zero-key PKG_WINDOWS package and a `full` list line inside the test image (scratch tool). Boot and start it. Expect the Monitor to show the mild sandbox. If the list MAC ships, expect strict plus an ALERT.
6. **Replacing install.** Install an unsigned package over a name that has "Always allow". Expect `permissions` to show nothing for it.
7. **Watchdog Esc.** A program reads /system/permissions; press Esc on the watchdog dialog. Expect the program sandboxed, not trusted.
8. **F5 regression.** A host-side harness on myfs.c, like the earlier one in `/private/tmp/claude-501/s/859810823579/scratchpad/renamehang/`. Rename cases run under a timeout.

## Decisions for the user

1. **Can programs write /scripts/startup at all?** Recommendation: **no.** Make it level 2 for programs, so only you at the shell, or `edit`, can change it. Keep other /scripts and /presets files as "ask". The cost: no program can install an autostart. Today only Files' "run" uses terminals; nothing writes startup.
2. **Remove "Always allow" for /scripts and /presets and for terminal requests?** Recommendation: **yes**, for both. Keep it for memory, disk and network. Files' `run` (apps/files.c:623) will ask each time, which is acceptable.
3. **Authenticate /system/programs/list with a kernel MAC in V3.1, or leave it for V3.2?** Recommendation: **V3.2.** For V3.1, ship P2 (the shell cannot write /system; unattended shells cannot change trust) and the load-time clamp. Those close the friend's chain without changing the disk format.
4. **Should `run <name>` stop looking in the current folder?** Recommendation: **yes.** Bare names come from /scripts only. Running a file in the current folder needs `run ./name`. This changes behaviour you may be used to.
5. **Boot review of a changed /scripts/startup: ask, or skip silently and log?** Recommendation: **ask**, with the contents shown and default Don't run. With no desktop, ask y/N in text mode, default No.

## Fine as designed (no change needed)

- **The rename destination check.** `may_change` on both ends has been there since ed7-v8 (commit b854c04). Report finding 1 is wrong. The only real problems are the "move into folder" case (H1) and the uneven watchdog handling.
- **Programs are refused /system.** Reads, writes and both ends of a rename are refused (process.c:1053-1058, 889-891). Listing the top folder hides `system` (process.c:1145-1147).
- **Unsigned packages with a zero key.** This is a deliberate mode. The install dialog defaults to Strict sandbox and asks "Are you sure?" before Trust it. Safe mode refuses unsigned programs (programs.c:320, process.c:567-571). A package signed with an unknown key is no stronger, which is fine as long as it is treated like unsigned.
- **The SHA-256 in the list.** It correctly catches a package changed after it was installed. It was never meant to stop someone who rewrites the list too.
- **Path cleaning.** `security_absolute` handles '.', '..', repeated slashes, and different capitals (security.c:18-68).
- **Rename and locking.** `fs_rename` has no hang. The recursive `fs_lock` and the 1000-step parent walk are correct (thread.c:360-371, myfs.c:754-762).
- **Safe mode as recovery.** Hold S at boot (kernel.c:79-90). It skips the startup script and refuses unsigned programs. Document "safe mode, then check /scripts/startup and /system/programs/list" as the cleanup procedure.
- **The typed shell has full rights.** That is right for the user at the keyboard. The fix is to separate typed from unattended, not to restrict the user (except for /system, per P2).
- **Dialog drawing.** It is clipped, so an oversized dialog cannot write outside the framebuffer (gfx.c:155-156, wm.c:342-347).

**Not checked:** the medium and low hunt items marked "hunt result" in the table (M1, M3) are from the earlier pass and I did not re-read them. Nothing in this report was built or run.
