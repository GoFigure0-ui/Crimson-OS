# Windows .exe on Crimson: judging the three plans, and one final plan

## Spot-checks I did myself (read only, nothing changed)
- **User area:** USER_BASE is 0x8000000000 and USER_TOP is +1 GiB; the stack is 256 KiB (process.h:12-14).
- **`user_range`** only accepts the image, heap and stack (process.c:627-632).
- **Exit code:** SYS_EXIT keeps only `rdi & 0xFF` (process.c:1167).
- **Syscall count:** there are 33 syscalls (0-32), not about 40 (process.c:605-616).
- **`load_elf`:**
  - It accepts only ET_EXEC (process.c:320-323).
  - Its two-pass permissions leave a page RWX when two segments share it (process.c:338-358).
  - Today's CD apps are not affected. apps/app.ld:9 has `ALIGN(4096)` before `.data`, and `readelf` on the built browser and files shows RX and RW segments on separate pages. So fixing the RWX merge only affects foreign ELF packages and is cheap.
- **`pkg_check`** refuses anything that is not ELF (programs.c:205-206), and package.h:29 has `reserved[47]` free.
- **Start path:**
  - start_named prefers CD apps (trust = -1, so signing_check) over installed programs. It passes the verified bytes straight to start_program (process.c:510-526).
  - start_program applies CHANGED and safe-mode refusals by name (process.c:430-446).
- **GS and MSRs:** the only `wrmsr` calls are for EFER (hardening.c:79, boot.s:119). There is no `swapgs` and no GS-base code anywhere. GS gets only the kernel selector, in gdt_flush (interrupts.s:9-25).
- **Context switch:** thread_schedule switches only FXSAVE state, CR3 and rsp0, inside `if (next != current)` (thread.c:310-320). THREAD_MAX is 32 (thread.h:17).
- **Faults:** every ring-3 exception goes to process_fault (isr.c:35).
- **Build name mismatch:** tools/mkapps.py:18 strips the file extension, but tools/mksigned.py:12 keeps the basename. A CD file named `x.exe` would therefore never match the signed list. APP_BINS is derived from `apps/*.c` (Makefile:55), and both tools consume it (Makefile:112-118). PE test binaries need their own list variable fed to both tools.
- **Toolchain:** mingw-w64 is not installed (`x86_64-w64-mingw32-gcc` not found). Two claims come from a reader's scratchpad test, and I did not re-run either: that `x86_64-elf-ld -m i386pep` produces PE32+, and that gcc's `ms_abi` works.

## Scores

| | Feasibility | User value per release | Security | Architecture | Overall |
|---|---|---|---|---|---|
| **1. MVP-first** | 8 | 8 | 6 | 7 | **7.3** |
| **2. Foundation-first** | 7 | 3 | 9 | 9 | 7.0 |
| **3. UX-first** | 6 | 6 | 8 | 7 | 6.8 |

**Plan 1 (MVP-first)**
- **Strengths:**
  - The fastest real win.
  - Correct identity rules: the program runs under the .exe's name, and winrun is never the identity.
  - It caught several real traps: the mkapps/mksigned name mismatch, `ms_va_list` versus libc's SysV `vsnprintf`, the pseudo-relocator needing VirtualProtect, and MinGW's writable IAT.
- **Weaknesses:**
  - It puts the full PE parser and relocation pass in ring 0, applied to downloaded files.
  - It defers the RWX-merge fix to V5.
  - Unknown imports kill the program on first call, with no up-front list of what is missing.

**Plan 2 (foundation-first)**
- **Strengths:**
  - The cleanest kernel.
  - A region table and a seal-once W^X model.
  - The process/thread split ships separately from CreateThread so it can be reviewed on its own.
  - Native primitives that Crimson apps can use too.
- **Weaknesses:**
  - Nothing Windows-visible runs until V8 of 13, so there is no early win.
  - Too many releases. Several (GS base, time info) are too small to stand alone.

**Plan 3 (UX-first)**
- **Strengths:**
  - A missing-functions window that lists every unresolved import before running.
  - A Monitor compatibility log.
  - A private C: drive at `/sandbox/<name>/c` with a file-dialog escape through `security_ask_once`.
  - Friendly crash reports.
  - A confirmation before "Let out of sandbox".
- **Weaknesses:**
  - V1 installs .exe files that cannot run, which has low value.
  - V2 bundles VMEM, GS, the identity hand-off, the W^X fix and the loader. That is too big.
  - Its msvcrt printf "forwarding to apps/libc" does not work: a Windows `va_list` cannot be passed to the SysV `vsnprintf` (apps/libc/libc.c:141).
  - GUI comes before files and memory.

**Verdict:** use Plan 1's backbone and ordering. Change its loader split so ring 0 only reads fixed header fields (an idea from Plans 2 and 3). Graft in:
- from Plan 2: the RWX fix, the seal, the region table, and the split before CreateThread;
- from Plan 3: the missing-imports window, the compatibility log, the private C:, the friendly crash report, and the unsandbox confirmation.

## Final architecture (holds from V1 on)

1. **One signed user-space runtime, `winrun`.** It is a static ELF linked by apps/app.ld at 0x8000000000. It contains the PE loader and our own kernel32/ntdll/msvcrt (later user32/gdi32), written as C with `__attribute__((ms_abi))` and `__builtin_ms_va_list`. It has a static export table `{dll, name, fn}` plus data exports (`_fmode`, `_commode`, `__initenv`, `_acmdln`). There are no PE DLL files and no Microsoft code.
2. **Identity always belongs to the .exe.** The kernel starts winrun's ELF under the .exe's name and trust, so all of these key on the .exe:
   - `p->name`, the sandbox level (process.c:461-466) and `/sandbox/<name>`;
   - Always-allow, the Monitor and the safe-mode decision.

   Whether something may run is judged by the .exe's signature status (signing_check for CD files, programs_load SHA plus trust for installed ones), and winrun itself must also be SIGNED. winrun never opens the .exe by path. Typing `winrun` alone makes it print an explanation and exit.
3. **Loader split. This is the main change to Plan 1: ring 0 reads only fixed header fields.**
   - **Kernel (about 60 lines, shared as `pe_check()` with pkg_check):**
     - Checks MZ, `e_lfanew` and `PE\0\0`, with bounds and overflow checks.
     - Requires Machine 0x8664, Magic 0x20B, EXECUTABLE set, DLL not set, RELOCS_STRIPPED not set, an empty CLR directory, SectionAlignment 0x1000, and SizeOfImage ≤ 256 MiB.
     - Maps the verified raw bytes read-only and NX.
     - Reserves SizeOfImage of zeroed RW pages at a random 64 KiB-aligned base above winrun's image (random64, hardening.c:22-40), then puts heap_lo after it (currently done at process.c:360-363).
     - Both ranges are fully mapped and are added to `user_range`.
   - **winrun (ring 3):**
     - Parses the section table, copies sections, applies DIR64 relocations (refusing any other type), and binds imports.
     - Then calls `SYS_WIN_SEAL(table of {rva, len, prot})` exactly once.
     - On that call the kernel requires each range to lie inside the image, refuses W+X, sets the PTEs and records `code_lo`/`code_hi` for fault_name. After the seal, nothing in the image can gain X.
   - This keeps the relocation and import parsing (attacker-controlled data) out of ring 0. A winrun bug only compromises the .exe's own sandboxed process.
4. **Address space.** Everything stays in PML4[1], so free_address_space (process.c:175-196) stays correct. The image's preferred base 0x140000000 lies in the kernel-shared PML4[0] and is never honoured.
5. **Syscalls.** Still `int $0x80`. New numbers are appended after 32, and apps/libmyos.c:6-14 is kept in step with them. PE-only syscalls (`WIN_INFO`, `WIN_SEAL`, `SET_GS_BASE`) return BAD for native processes.
6. **Unknown imports.** At load, winrun collects every unresolved name.
   - In a terminal it prints them all ("hello needs Windows functions Crimson doesn't have yet: …"). A GUI program gets a window instead (from V5).
   - Each unresolved name is still bound to a numbered stub (one of about 512 small asm stubs, so it stays W^X-clean). The stub names itself and exits only if it is actually called, because many imports are never called.

## Versions (Edition 9; numbering is a user decision)

### Ed9 V1: a first .exe runs (from the CD, no C runtime)
- **Goal:** typing `winhello` prints two lines through kernel32 `WriteFile` and exits with code 3. The Monitor shows "winhello", not "winrun".
- **Work:**
  - Kernel:
    - `pe_check` and the PE start branch in start_named/start_program (process.c:430-526): if the bytes start with "MZ", sign-check both the .exe and winrun, `load_elf(winrun)`, then map the raw bytes and the image reservation.
    - New struct process fields: `kind`, `pe_lo/hi`, `raw_lo/hi`, `entry`, `subsystem`, `stack_reserve`, `sealed`.
    - `SYS_WIN_INFO` and `SYS_WIN_SEAL`.
    - Fix the RWX merge in load_elf: refuse a page that ends up both W and X, with the message "its code and data share a page". This is safe for CD apps because of app.ld:9.
  - winrun:
    - `main.c` (loader and import binding), `exports.c`, `kernel32.c`.
    - kernel32 functions: `GetStdHandle`, `WriteFile`/`WriteConsoleA` (to SYS_WRITE in 64 KiB chunks), `ExitProcess`, and `Get`/`SetLastError` (a static for now).
    - `unimpl.s`.
    - The entry is called through an `ms_abi` function pointer, so the compiler provides the shadow space and alignment.
  - Build:
    - Add a `WIN_BINS` list passed to both mkapps and mksigned, with extensionless names.
    - `tests/win/hello1.c` (`-fno-ident -fno-asynchronous-unwind-tables`, plus a static table of string pointers so DIR64 relocations exist).
    - A stub `kernel32.dll` built with `x86_64-elf-ld -m i386pep --shared`, then linked with `--dynamicbase` (add `--enable-reloc-section` if `.reloc` is missing).
- **Files:** process.c, process.h, apps/libmyos.c, apps/myos.h, apps/winrun/{main,exports,kernel32}.c, apps/winrun/unimpl.s, apps/winrun/win.h, tests/win/hello1.c, tests/win/kernel32_stub.c, Makefile.
- **QEMU test:**
  - On the Mac first: `objdump -p` shows Magic 020b, the three imports, and a non-empty relocation directory.
  - Positive: type `winhello` → two lines, then exit 3. Running it twice gives different image bases (shown in a debug line).
  - Refusals, each a CD fixture with a clear message and no panic: a copy with one byte flipped (refused as changed since build), RELOCS_STRIPPED, PE32, a DLL, a truncated section table, and a huge `e_lfanew`.
  - An import of `kernel32!Foo` that is never called → the missing list is printed and the program still runs. If it is called → `unimplemented: KERNEL32!Foo`.
  - Safe mode still runs `winhello` (it is signed). `winrun` alone prints its explanation.
  - All native apps still load after the RWX fix.
- **Size:** M (about 250 lines kernel, about 350 runtime).

### Ed9 V2: a real MinGW `hello.exe` (TEB/GS, TLS, msvcrt)
- **Goal:** an unmodified program built with `x86_64-w64-mingw32-gcc hello.c` runs: printf, argv with quotes, and its exit code.
- **Prerequisite:** user approval for `brew install mingw-w64`. Then run `objdump -p` and save `tests/win/hello.imports`. That list decides the work, and it also settles msvcrt versus UCRT; add `api-ms-win-crt-*` aliases if the build defaults to UCRT.
- **Work:**
  - Kernel:
    - A `gs_base` field per thread. thread_schedule writes MSR 0xC0000101 inside the `next != current` block (thread.c:310-320). Kernel threads get 0.
    - `SYS_SET_GS_BASE`, PE-only: the address must be canonical and inside a committed page that the process owns, because a bad value raises #GP in ring 0 and panics.
    - Keep the raw argument string in struct process and return it in `WIN_INFO`.
    - 32-bit exit codes for PE processes (process.c:1167).
    - `SYS_SLEEP(0)` yields.
    - A small `SYS_WIN_PROTECT(addr, len, prot)` that works only on image pages and never adds X. MinGW's pseudo-relocator needs this.
  - winrun:
    - TEB/PEB at offsets 0x08, 0x10, 0x30, 0x40, 0x48, 0x58, 0x60 and 0x68; PEB 0x10 and 0x30. These offsets are from memory.
    - TLS directory and callbacks.
    - kernel32: critical sections, Sleep, GetTickCount, QPC (rdtsc works because CR4.TSD is not set), GetSystemTimeAsFileTime, Tls*, VirtualQuery/VirtualProtect, and the rest of the hello.imports set.
    - msvcrt: `__getmainargs` with Windows quoting rules, `_initterm`, atexit/exit, `__iob_func`, malloc, string functions, and our own printf core over `ms_va_list`.
  - Build: an optional `make win-tests` that copies results to extensionless names.
  - Decide whether to commit the built test binaries.
- **Files:** thread.c, thread.h, process.c, apps/libmyos.c, apps/winrun/{ntdll,kernel32,msvcrt,printf,main,exports}.c, tests/win/*, Makefile.
- **QEMU test:**
  - `hello-win` prints its text.
  - `args-win a "b c" d` prints 4 entries, with the quoted one intact.
  - A program returning 300 reports 300.
  - A `thread_local` plus TLS-callback marker prints before main.
  - GS isolation: two copies plus a native app run at once, and each reads `gs:[0x30]` equal to its own TEB.
  - `SET_GS_BASE` with 0xFFFF800000000000 → BAD, with no panic.
  - V1 tests run again for regressions.
- **Size:** M-L (about 120 lines kernel, about 1300 runtime).

### Ed9 V3: getting .exe files onto Crimson (install, trust, Files, Browser, Monitor)
- **Goal:** download `hello.exe` in the Browser, or open it from Files → the kernel install prompt (with Strict as the default) → run it by name. Safe mode refuses it.
- **Work:**
  - package.h: `reserved[0]` becomes a `format` byte (0 = ELF, 1 = PE). `pkg_check` (programs.c:201-221) uses `pe_check` when `format == 1`.
  - programs_install (programs.c:229-333):
    - A raw MZ file is wrapped in an unsigned header in memory.
    - Its name becomes a sanitised lowercase stem: at most 30 characters, valid_name, and no clash with built-ins.
    - publisher is "Windows program (unverified)"; about is the original filename.
    - The prompt adds a line saying this is a Windows program. Strict stays the default (programs.c:286).
  - start_named handles `format == 1`.
  - Uninstall also forgets entries in `/system/permissions` (security.c:176-232).
  - Files (apps/files.c:118-126, :601-614):
    - Detect programs by sniffing content (`CRIMSON1`, or MZ with PE).
    - Show the kind as "Windows program", with an "Install…" action that calls SYS_INSTALL. Never run the file directly.
  - Browser:
    - `is_program` recognises `.exe`, the MIME types `application/vnd.microsoft.portable-executable`, `application/x-msdownload` and `application/x-dosexec`, and an MZ body (apps/browser.c:949-1000).
    - An "(install)" link for .exe files, still limited to `/downloads` (apps/browser.c:1038-1056).
  - Monitor: process_info gains the kind and the install trust level (process.c:1385-1388), shown in monitor.c:186-211. "Let out of sandbox" for an installed STRICT or NET program needs a kernel confirmation through `wm_ask` (process.c:1404).
- **Files:** package.h, programs.c, programs.h, process.c, security.c, monitor.c, apps/files.c, apps/browser.c, apps/myos.h, plus crimson-sign so signed PE packages can be made.
- **QEMU test:**
  - Serve `hello.exe` over user networking: download it, install, run.
  - The Monitor shows "Windows program, strict sandbox".
  - Tampering with the stored package → refused (SHA mismatch).
  - Safe mode refuses both install and start; a Crimson-signed PE package does run there.
  - `My App+.exe` installs as `my-app-`.
  - A renamed `x.exe` text file → "not a program".
  - Reinstalling under the same name does not inherit Always-allow.
  - A web page still cannot trigger `about:install` (apps/browser.c:1585).
- **Size:** M.

### Ed9 V4: console programs that do real work
- **Goal:** MinGW tools such as wc, copy and a line reader work with files, stdin, the environment and a private C: drive.
- **Work:**
  - Kernel:
    - `fs_write_at` and `fs_truncate` over myfs inode_write.
    - `SYS_FILE_WRITE_AT` and `SYS_FILE_TRUNCATE`, with the same sandbox, watchdog and PERM_DISK checks as SYS_FILE_WRITE (process.c:713-770, :898-938).
  - winrun:
    - A user-space handle table.
    - CreateFile with every disposition, Read/WriteFile, SetFilePointerEx, GetFileSize, SetEndOfFile, Find* with wildcards, Delete/Move/CreateDirectory, GetFileAttributes.
    - msvcrt `fopen` family, stdin line input over GETKEY, GetCommandLine/Environment, MultiByte/WideChar conversion, WriteConsoleW, SetConsoleTextAttribute.
    - Path layer: `C:\` maps to `/sandbox/<name>/c` (with a fake `C:\Windows` and TEMP), backslashes become slashes, names are case-folded, and spaces are mangled (myfs valid_name refuses spaces, myfs.c:455-463).
  - Real Crimson files are reached only through the existing `security_ask_once` (Mild).
- **Files:** myfs.c, fs.h, process.c, apps/libmyos.c, apps/winrun/{file,path,kernel32,msvcrt}.c, tests/win/{wc,copy,readline}.c.
- **QEMU test:**
  - Counts from `wc-win` on a 1 MB file match the native `wc`.
  - Seek, write in the middle, truncate, then check the file in Editor.
  - Under Strict, writing `C:\out.txt` lands in `/sandbox/<name>/c` with no prompt.
  - A walk over 200 files does not trigger the watchdog.
  - fs_check is clean after a reboot.
- **Size:** M-L.

### Ed9 V5: first GUI .exe (user32/gdi32 over one Crimson window)
This comes early because it is the most visible win, and a basic WinMain program needs no new memory or thread work.
- **Goal:** a `-mwindows` hello and a click counter open a Crimson window, paint, respond to the mouse and close.
- **Work:**
  - When Subsystem is 2, start windowed: set the `windowed` byte at install, or treat it like WINDOW_APPS.
  - user32 builds Windows messages from `wait_event` (process.c:1049-1072):
    - Mouse button bits and the Ctrl flag (0x100) become MK_*; the wheel becomes `-key*120`.
    - RESIZE becomes WM_SIZE plus WM_PAINT. CLOSE runs the chain WM_CLOSE → WM_DESTROY → WM_QUIT.
    - Keys become synthetic KEYDOWN/CHAR/KEYUP messages, with codes 0x80-0x8A mapped to VK_* values.
    - SetTimer is driven by the wait timeout.
  - user32 also covers BeginPaint/EndPaint (through `window_show_part`) and MessageBox (through libui `ask_choice`/`tell`). The missing-functions list appears in a window.
  - gdi32: an HDC over a picture, with the COLORREF BGR→RGB swap at every entry point. FillRect, TextOut (8x16 font), brushes, Rectangle, LineTo, SetDIBitsToDevice.
  - A second top-level window is logged and returns NULL; the one-window rule stays (process.c:996-1006).
- **Files:** process.c, programs.c, apps/winrun/{user32,gdi32,msgq}.c, tests/win/{gui_hello,clicker}.c.
- **QEMU test:**
  - A red rectangle comes out red, not blue.
  - Resizing repaints the window.
  - The close box exits with 0.
  - A WM_TIMER clock ticks.
  - MessageBox returns IDOK or IDCANCEL correctly.
  - Under Strict the window still opens and the network is denied.
- **Size:** L.

### Ed9 V6: Windows memory (region table, VirtualAlloc, heaps, stacks)
- **Goal:** programs using VirtualAlloc, HeapAlloc or a 1 MiB stack work, W^X still holds, and the Monitor counts all memory.
- **Work:**
  - Kernel:
    - A per-process region table. `user_range` becomes a region lookup plus a PTE check (present + user, and writable for output buffers).
    - Raise USER_TOP to 64 GiB inside PML4[1], deriving the load limit (process.c:326), the stack window (:373) and HEAP_LIMIT (:621) from it.
    - `unmap_page` and `set_page_prot` with `invlpg` (single CPU, so no shootdown). sbrk shrink then really frees pages (process.c:678).
    - `SYS_VMEM_ALLOC`, `SYS_VMEM_PROTECT` and `SYS_VMEM_FREE`, using 64 KiB reservations. Commits go through `reserve_pages` and MEM_LIMIT (process.c:651-682) and are counted in memory_kb.
    - No W+X ever, and nothing gains X after the seal (exception at full Trust is a user decision).
    - These generalise `WIN_PROTECT`.
  - winrun:
    - Virtual*, Heap*, and malloc moved onto the process heap.
    - A SizeOfStackReserve stack (fully committed at first, with a guard page) and a switch to it before the entry point, so `__chkstk` works.
- **QEMU test:**
  - Reserve 1 GiB, commit 64 MiB, free it, and the Monitor figure rises and falls.
  - Committing past 512 MiB triggers the prompt.
  - Read-only memory then a write → killed.
  - Requests for RWX, or for X after the seal → refused.
  - A 600 KB local array works.
  - The Browser's heavy sbrk use still works.
  - The free-page count returns to its baseline after 20 runs.
- **Size:** L.

### Ed9 V7: processes own several threads (kernel only, native API)
Taken from Plan 2: split the security-sensitive process/thread refactor from the Win32 work.
- **Work:**
  - A thread list per process, and a process index per thread used by current_process (process.c:420-424).
  - Reaping waits until every thread is dead (process.c:199-212). Exit kills every thread, using `kill_pending` for lock holders (thread.c:156-161).
  - Net ownership (process.c:1159, net.c:710), watchdog counters and the Monitor move from thread ids to process ids.
  - A per-process lock, because syscalls can be pre-empted (the gate is a trap gate, idt.c:49-53).
  - `SYS_THREAD_CREATE`: `rip` must be in code and `rsp` in an owned RW region; an `enter_user` variant puts `arg` in both rdi and rcx (interrupts.s:105-134).
  - `SYS_THREAD_EXIT`, `SYS_WAIT_THREAD`, and futex-style `SYS_WAIT_ADDR`/`SYS_WAKE_ADDR` over `thread_wait`/`thread_wake` (thread.c:245-269).
  - THREAD_MAX goes to 64, with at most 8 threads per process.
  - A thread-safe libc malloc.
- **QEMU test:**
  - A native CD test with 4 threads × 100000 increments under a futex gives exactly 400000.
  - A 9th thread is refused.
  - A thread whose `rip` is in the heap is refused.
  - Monitor Quit, the watchdog and Ctrl+C end every thread.
  - The second thread of a sandboxed program is still denied the network.
- **Size:** M-L.

### Ed9 V8: Win32 threads and waits
- **Work:**
  - CreateThread (per-thread TEB and TLS, and TLS callbacks with THREAD_ATTACH), ExitThread, GetExitCodeThread.
  - Real CRITICAL_SECTION, SRWLOCK and condition variables; events, mutexes and semaphores; WaitForSingleObject, and WaitForMultipleObjects through a generation word; `_beginthreadex`.
- **QEMU test:**
  - A critical-section counter, an event ping-pong of 10000 rounds, producer/consumer, and per-thread TLS.
  - ExitProcess from a worker ends everything.
- **Size:** M.

### Ed9 V9: crashes explained, then SEH and C++ exceptions
- **Work:**
  - Kernel: for PE processes, a ring-3 fault (isr.c:35) is delivered to a registered winrun handler, with a CONTEXT and EXCEPTION_RECORD pushed on the user stack. A fault inside the handler, or a bad stack, still kills the program.
  - winrun:
    - A friendly crash window: "hello crashed at hello.exe+0x1234 (code 0xC0000005)", or "…in KERNEL32!X (not fully supported)".
    - A Monitor compatibility log that can be saved to `/downloads/<name>-compat.txt`.
    - Then `.pdata` unwinding: RtlLookupFunctionEntry, RtlVirtualUnwind, RtlUnwindEx, RaiseException, `__C_specific_handler`, and vectored handlers.
- **QEMU test:**
  - A null write, `int3` and a jump into NX memory each give the correct offset.
  - `throw.exe` (built with `-static-libgcc -static-libstdc++`) catches through 3 frames.
  - `__try`/`__except` recovers from an access violation.
  - A broken handler is killed cleanly.
  - Native ELF fault messages are unchanged.
- **Size:** L. Can be split into V9a (crash reports) and V9b (unwinding).

### Ed9 V10: a wider GUI
- **Work:**
  - Key-up events and Shift/Alt state in EVENT (process.c:1051-1071, keyboard.h), so GetKeyState works.
  - Child controls BUTTON, EDIT, STATIC and LISTBOX, drawn with `ui_button`/`text_box`.
  - Dialog and string resources (DataDirectory[2]).
  - The clipboard as CF_TEXT and CF_UNICODETEXT.
  - Either several windows per process (wm.c, process.c:996-1006) or owned popups composited into one window (user decision).
  - comdlg32 GetOpenFileName as a Crimson picker that goes through `security_ask_once`.
- **QEMU test:**
  - A notepad-like program edits and saves a file.
  - A dialog calculator works with Shift+digits.
  - Two windows each close independently.
- **Size:** L.

## Decisions for the user
1. **Numbering:** is this "Edition 9, V1-V10" (the latest commit is ed8-v9), or does Ed8 continue?
2. **Our own Win32 layer, or porting LGPL Wine parts?** I recommend writing our own subset. Wine's DLLs assume an ELF dynamic loader, `wineserver` and POSIX, so porting them would bring in the LGPL plus a large surface. Wine source could still serve as a behaviour reference later.
3. **Where PE parsing lives:** I recommend that the kernel reads only the fixed header fields while relocations and imports are handled in winrun (the plan above). Plan 1's alternative does a full `load_pe` in ring 0: about the same effort, but more ring-0 attack surface.
4. **May I install mingw-w64 with Homebrew from V2 on?** It is a third-party download of unknown size, probably hundreds of MB. V1 needs nothing new.
5. **msvcrt or UCRT?** I recommend whatever `objdump -p` shows on the first real `hello.exe`, with aliases for the other added later.
6. **Built test .exe files in git?** Committing them means the CD builds without mingw installed.
7. **Offer "Trust it" for Windows programs?** I recommend only the sandbox levels at first, with Strict as the default.
8. **C: drive:** should `/sandbox/<name>/c` apply to trusted programs too? And should names with spaces or different capitals be mangled in winrun (I recommend this) or should myfs valid_name be relaxed (an on-disk format change)?
9. **Executable memory after the seal (JITs, UPX):** never (I recommend this), or allowed at full Trust with a log entry? And should the rule apply to all programs or only Windows ones?
10. **Size of USER_TOP in V6:** 64 GiB (my recommendation), 256 GiB, or keep 1 GiB?
11. **32-bit .exe files:** I recommend never in Ed9. They need a 32-bit code segment, a WoW64-style thunk layer and a separate PE32 loader, all sizeable for little gain.
12. **Should winrun be hidden** from the sidebar and the `apps` list?
13. **Several top-level windows per process (V10):** lift the kernel's one-window limit, or composite inside one window?

## What will and won't run (honest limits)
- **Will run:**
  - Small 64-bit console tools built with MinGW (or MSVC with `/DYNAMICBASE`) that use the C runtime, files and threads.
  - Simple single-window Win32 GUI programs drawn with the 8x16 font.
- **Will not run:**
  - 32-bit, ARM64 or .NET executables.
  - Images with relocations stripped (`/FIXED`).
  - Packed or self-modifying executables and JITs (W^X).
  - Programs built for AVX or x86-64-v3: there is no XSAVE, only FXSAVE (thread.c:310-312), so they die with #UD. This will likely be the most common failure.
  - Anything needing COM/OLE, DirectX/OpenGL, the registry (beyond a stub), Winsock, TrueType fonts, CreateProcess, services or installers (MSI).
  - Most commercial software, which depends on many APIs.
- **Memory:** physical memory is capped below 4 GiB (pmm.c:13, 22), and packages at 16 MB (package.h:19).

## Main risks
- **Identity laundering:** winrun running under its own signed identity would bypass the trust prompt, safe mode and the SHA re-check. The design forbids this, and V1 and V3 test it explicitly.
- **GS base:** a missed `wrmsr` on some switch path leaks one program's TEB into another. A non-canonical value raises #GP in ring 0 and panics, so every value must be validated.
- **Process/thread split (V7):** it touches net ownership, the watchdog and sandbox accounting.
- **Facts from memory:** the TEB/PEB offsets, the MinGW import lists, the UCRT default and pseudo-relocator behaviour all come from memory, because web search was off. V2 makes `objdump -p` on real binaries the source of truth.
- **Pseudo-relocations in `.text`** would need X re-added after the seal. If they occur, they are refused with a clear message.
- **The `ld -m i386pep` route** for V1 test files is lightly used. It may omit `.reloc`, and it warns about `.comment`.
- **Leftover folders:** `/sandbox/<name>` survives uninstall (programs.c:336-362), so a different .exe that sanitises to the same name sees the old contents. Decide in V3 whether to ask about this or clear the folder on uninstall.

Files referenced are in /Users/NicholasTotev/myos/.claude/worktrees/apps. Nothing was modified.

---

# Appendix: fact-check of this plan against the code (corrections to apply)

Also checked by hand: CR0.WP is never set (boot.s:120-122, thread.c:130-132; boot/stage2.s only toggles PE), so finding B1 below is real.

# Fact-check: Windows .exe plan against the code in /Users/NicholasTotev/myos/.claude/worktrees/apps

I only read files and changed nothing. My attempt to link a test PE in the scratchpad was blocked by worktree isolation, so every toolchain claim below that I did not run is marked UNSURE.

## A. Claims about the existing code

### CONFIRMED
- **User area:** USER_BASE is 0x8000000000, USER_TOP is +1 GiB, and the stack is 256 KiB (process.h:12-14).
- **`user_range`:** it accepts only the image, the heap and the stack (process.c:627-632). It checks neither whether a page is present nor whether it is writable. See B1.
- **Exit code:** SYS_EXIT keeps only `rdi & 0xFF` (process.c:1167).
- **Syscall count:** there are 33 syscalls, numbered 0-32 (process.c:605-616). apps/libmyos.c:6-14 matches.
- **`load_elf` type check:** it accepts only ELF64 ET_EXEC for x86-64 (process.c:322).
- **RWX merge:** the two-pass permissions leave a page RWX when two segments share it (comment at process.c:341-343, loop at :345-358).
- **CD apps are not affected by the merge:** apps/app.ld:9 has ALIGN(4096). `readelf -lW` on all 15 binaries in apps/build shows the RX and RW segments on separate pages (browser: RX ends at 0x80001891dc, RW starts at 0x800018a000).
- **Heap placement:** heap_lo is placed at random after the image (process.c:362-363). random64 is at hardening.c:25-40.
- **`free_address_space`:** it walks only PML4[1] (process.c:176-196).
- **Preferred base 0x140000000:** it falls in PML4[0]. new_address_space copies the kernel's top-level table (process.c:167-173), so PML4[0] is shared with the kernel, which identity-maps 4 GiB (boot.s:102-108).
- **`pkg_check`:** it refuses anything that is not ELF (programs.c:206).
- **Package header:** `reserved[47]` is at package.h:29 and PACKAGE_MAX is 16 MB (package.h:19). tools/crimson-sign.c:100 memsets the header, so existing packages have reserved bytes of 0. That makes `format = 0` (ELF) backward compatible.
- **`start_named`:** it prefers CD apps (trust = -1) and passes the verified bytes on (process.c:508-527).
- **`start_program`:** it applies the CHANGED and safe-mode refusals by name (process.c:431-446). The sandbox level comes from trust (process.c:462-466).
- **MSRs:** the only `wrmsr` calls are for EFER (hardening.c:79, boot.s:119). There is no swapgs, no GS-base code and no FSGSBASE anywhere.
- **Context switch:** thread_schedule switches FXSAVE state, CR3 and rsp0 only inside `next != current` (thread.c:310-320).
- **Thread limit:** THREAD_MAX is 32 (thread.h:17).
- **No AVX support:** there is no XSAVE and CR4.OSXSAVE is never set. The only CR4 writes are boot.s:113-115, hardening.c:81-85 and thread.c:133-135.
- **rdtsc works in ring 3:** CR4.TSD is never set (same CR4 writes as above).
- **Faults:** every ring-3 exception goes to process_fault (isr.c:35).
- **Syscall gate:** it is a trap gate, so interrupts stay on and syscalls can be pre-empted (idt.c:49-53).
- **`enter_user`:** it is at interrupts.s:105-134.
- **Thread waits:** thread_wait and thread_wake are at thread.c:245-269.
- **`current_process`:** it is a scan by thread id (process.c:420-424).
- **Reaping:** process_reap is at process.c:199-212.
- **Net ownership by thread id:** process.c:1159 passes `p->thread`, and net.c:710 compares owners.
- **Build name mismatch:** mkapps.py:18 strips the extension, but mksigned.py:12 keeps the basename. APP_BINS is defined at Makefile:55 and both tools consume it at Makefile:112-118.
- **Toolchain:** mingw-w64 is not installed. x86_64-elf-ld 2.47 does list the `i386pep` and `i386pe` emulations.
- **libc `vsnprintf`:** it takes a SysV va_list (apps/libc/libc.c:141), so a Windows va_list cannot be passed to it.
- **Install flow:**
  - programs_install is at programs.c:229-333.
  - Strict is the default choice (`wm_ask(..., 5, 3)` at programs.c:286).
  - Safe mode refuses install at programs.c:246.
  - Name clashes are checked with apps_builtin and shell_is_command (programs.c:244).
  - The SHA re-check is at programs.c:378.
  - Uninstall keeps `/sandbox/<name>` (programs.c:346-347).
  - Remembered permissions are keyed by name and never forgotten (security.c:176-232). There is no function to forget them yet.
- **Files:** kind_of is at apps/files.c:120-126 and open_item at :601-614. Files has no install action today, not even for `.crimson` files.
- **Browser:**
  - is_program checks only the URL and the MIME type (apps/browser.c:953-959).
  - install_file is limited to /downloads (apps/browser.c:1038-1058).
  - The "(install)" link on the downloads page is only for `.crimson` files (apps/browser.c:733).
- **Monitor:** the status and buttons are at monitor.c:186-211. process_snapshot fills its fields at process.c:1379-1388. PA_UNSANDBOX drops the sandbox with no confirmation (process.c:1404).
- **Events:**
  - sys_event is at process.c:1050-1072.
  - A mouse-down carries `buttons | 0x100` when Ctrl is held (wm.c:1435).
  - Resize events carry the new size (wm.c:892).
  - KEY_PAGE_UP through KEY_DELETE are 0x80-0x8A (keyboard.h:25-37).
  - The one-window rule is at process.c:996.
  - window_show_part is at apps/libmyos.c:246, and wait_event at :258.
- **myfs names:** valid_name refuses spaces (myfs.c:455-463). FS_NAME_MAX is 60 and FS_PATH_MAX is 256 (fs.h:11-12). inode_write exists at myfs.c:431.
- **Physical memory:** it is capped below 4 GiB (pmm.c:13, 22).
- **Raw arguments:** the shell passes the raw rest of the line (shell.c:476), but setup_stack splits on spaces only (process.c:384-390). So keeping the raw string for `__getmainargs` is justified.
- **SYS_WRITE:** it is capped at 65536 bytes (process.c:1171).
- **Watchdog:** it counts an "open" only for SYS_FILE_READ at offset 0 (process.c:876-883). The limits are W_OPENED 300 and W_LISTED 200 per 10 s (process.c:778-779).

### WRONG
- **kill_pending citation:** "kill_pending … (thread.c:156-161)" is wrong. Lines 156-161 are `thread_exit`/`alive`. kill_pending is the field at thread.c:31, is set in thread_kill at :208-221, and is acted on in mutex_unlock at :364.
- **`about:install` citation:** "(apps/browser.c:1585)" should be :1586. Line 1585 is a closing brace.
- **Where GS is loaded:** "GS gets only the kernel selector, in gdt_flush (interrupts.s:9-25)" is incomplete. boot.s:150-155 also loads 0x10 into GS. More importantly, enter_user never loads user selectors into DS/ES/FS/GS (interrupts.s:110-134), so the CPU nulls them on the iretq to ring 3. See B5.
- **Process info citation:** "process_info gains … (process.c:1385-1388)" is a loose citation. The struct is at process.h:30-41 and is filled at process.c:1376-1388.
- **SYS_SLEEP(0) premise:** "SYS_SLEEP(0) yields" is listed as work, which is correct. But the plan never notes that today SYS_SLEEP(0) sleeps a full tick, because `ticks ? ticks : 1` (thread.c:232-243). Any `Sleep(0)` spin loop will run at 100 Hz until V2.

### UNSURE (not run, or depends on hardware or firmware)
- **ld route for test binaries:** that `x86_64-elf-ld -m i386pep` turns ELF objects into a correct PE32+ with `.reloc` and auto-generated import thunks from a stub DLL. The emulation exists, but I could not run a test.
- **CR0.WP:** the kernel never sets it. The only CR0 writes are boot.s:120-122 (PG) and thread.c:130-132 (EM/MP), so its value comes from GRUB or firmware. This decides whether B1 is a W^X bypass or a kernel panic.
- **Wheel sign:** `-key*120` matches the PS/2 convention, where positive means down (ps2mouse.c:66), but I did not test it.
- **AVX failures:** calling AVX "likely the most common failure" is overstated. MinGW and MSVC default to baseline SSE2, and well-behaved code checks OSXSAVE/XGETBV before using AVX. Missing APIs will dominate.
- **Facts from memory:**
  - The TEB/PEB offsets match my own knowledge: TEB 0x08 StackBase, 0x10 StackLimit, 0x30 Self, 0x40/0x48 ClientId, 0x58 TLS pointer, 0x60 PEB, 0x68 LastError; PEB 0x10 ImageBase, 0x30 ProcessHeap.
  - Whether Homebrew's mingw-w64 defaults to UCRT is not known.
  - The install size of mingw-w64 is not known.

## B. Technical errors, missing prerequisites, and ordering problems

1. **`user_range` lets the kernel write into read-only and code pages (pre-existing bug; the plan makes it worse in V1, not V6).**
   - SYS_FILE_READ, EVENT, DATE_TIME, RANDOM and NET_RECV write to any address `user_range` accepts. That includes code pages (process.c:629, 930, 1069, 1241).
   - If CR0.WP is 0, a program can write into its own executable pages through syscalls. That defeats "nothing in the image can gain X after the seal" and W^X in general.
   - If CR0.WP is 1, the same call causes a ring-0 #PF, which is a kernel panic (isr.c:43-58).
   - V1 adds the read-only raw-bytes mapping to `user_range`, which makes this worse.
   - **Fix in V1:** set CR0.WP, and have output buffers check present + user + writable PTEs. The plan defers this to V6.
2. **PE headers are not mapped.**
   - winrun must copy SizeOfHeaders to the image base, read-only.
   - The MinGW CRT walks `__ImageBase` headers: `_pei386_runtime_relocator`, `__mingw_GetSectionForAddress`, `_IsNonwritableInCurrentImage`.
   - GetModuleHandle(NULL) and resource lookup need the headers too.
3. **Relocation type 0 must be skipped.** "Refusing any other type" than DIR64 would reject almost every valid image, because blocks are padded with IMAGE_REL_BASED_ABSOLUTE (type 0) entries. Skip type 0, apply type 10, refuse everything else.
4. **More header and import checks are needed.**
   - Check SizeOfOptionalHeader and NumberOfRvaAndSizes before reading the CLR directory (index 14). Treat it as absent if it is beyond the count.
   - Imports by ordinal, and delay-load imports (directory 13, used by MSVC), are not mentioned.
5. **The GS selector state is undefined.**
   - Segment registers are never context-switched, and the first iretq nulls GS because the selector has DPL 0 and the new CPL is 3.
   - Whether nulling the selector (on iret, or a ring-3 `mov gs`) also clears the hidden base differs between vendors.
   - **Fix:** load a null GS once at boot. Write IA32_GS_BASE (0xC0000101) in the switch path and also immediately in SET_GS_BASE. Consider also writing it just before enter_user.
6. **Carriage returns print as glyphs.** screen_putc handles only `\n` and `\b` (console.c:313-329), so `\r` and `\t` become stray characters. winrun's WriteFile/WriteConsole must translate `\r\n`, or the V1 "two lines" test output will be wrong.
7. **LLP64 and 16-bit wchar_t are not addressed.**
   - Windows LONG/DWORD are 32-bit, while `long` in winrun is 64-bit.
   - Windows wchar_t is 16-bit, while x86_64-elf-gcc's is 32-bit. Use uint16_t or `-fshort-wchar` for all *W functions.
   - The printf core must treat `%ld` as 32-bit and support `%I64d`.
8. **The image commit bypasses the memory limits.**
   - Committing up to 256 MiB of SizeOfImage eagerly through map_page skips reserve_pages and MEM_LIMIT (process.c:657-675). A downloaded file could take most of physical memory without any prompt.
   - That memory also doesn't show in the Monitor's memory_kb (process.c:1382) until V6.
   - **Fix:** apply the reserve check and count the memory in V1.
9. **winrun has no build rule.** APP_SOURCES is `wildcard apps/*.c` and the pattern rule takes a single source file (Makefile:54-61). The multi-file `apps/winrun/` needs its own rule and must be added to the lists fed to mkapps and mksigned. Otherwise winrun is neither on the CD nor signed.
10. **The pseudo-relocator always asks for RWX.** MinGW's `mark_section_writable` requests PAGE_EXECUTE_READWRITE regardless of the section. WIN_PROTECT must downgrade the request to RW on non-code pages and report success, not refuse it. Only code pages should be refused.
11. **`int3` from ring 3 arrives as #GP.** The IDT gates use flags 0x8E, which means DPL 0 (idt.c:37). So ring-3 `int3` raises #GP with error code 0x1A, not #BP. The V9 test expecting `int3` to report the right offset needs either DPL 3 on vector 3 or a translation in winrun.
12. **V9 also needs RtlCaptureContext and a real RaiseException dispatcher.** libgcc's SEH unwinder uses both.
13. **The unsandbox confirmation would block under a lock.**
    - process_action holds proc_lock at process.c:1404. Calling wm_ask there would block every process operation. Ask first, then take the lock.
    - Separately, it is unconfirmed whether wm_ask works on the Monitor's own thread.
14. **Files sniffing can trip the watchdog.** Sniffing the content of every listed file is a SYS_FILE_READ at offset 0 per file, and each one counts toward W_OPENED = 300 per 10 s (process.c:876-883). Opening a large folder could trigger the watchdog. Sniff only on select or open, or classify by extension when listing.
15. **V6/V7 have a race on user buffers.** user_range is checked before blocking (sys_event waits up to 600 s, process.c:1050-1072). With VMEM_FREE and several threads, another thread can unmap the buffer in the meantime, causing a ring-0 #PF and a panic. A per-process lock cannot be held across a 600 s wait. Use copy-out with fault recovery, or check the range again after waking.
16. **Smaller gaps:**
    - Installed PE start should dispatch on the verified header `format` byte, but `loaded_program` (programs.h:56) carries no format field.
    - fs_truncate must free blocks; it is not just "over inode_write".
    - For trusted .exe programs, winrun has to create `/sandbox/<name>/c` itself, because make_sandbox_folder runs only when the program is sandboxed (process.c:493).
    - myfs also refuses non-ASCII names (myfs.c:461), and paths are capped at 255 characters.
    - Allocate the full TEB (about 0x1838 bytes, which includes TlsSlots at 0x1480).
17. **Realism:**
    - "MSVC with /DYNAMICBASE will run" is optimistic before V6/V9. /MD needs vcruntime140 plus the api-ms-win-crt aliases, and /MT needs Heap*, Fls* and more.
    - V3 touches about 10 files across kernel, apps and tools, so M-L is more accurate than M.
    - V9 should be split as proposed.
    - V10 is too big for one release. Split it into controls+dialogs, then clipboard/comdlg, then several windows.
18. **Ordering:** no version depends on something built later, with one exception: the `user_range` writability check (B1) is needed in V1 for the seal to mean anything, not in V6.

## C. Required corrections to the plan text
1. Fix the citations: kill_pending is at thread.c:31, :208-221 and :364; the `about:install` guard is at browser.c:1586; GS is also loaded at boot.s:155; the "(install)" link is at browser.c:733.
2. V1, kernel: set CR0.WP and make `user_range` check present, user and writable for output buffers. Apply reserve_pages and MEM_LIMIT to the SizeOfImage commit, and count it in memory_kb. Load a null GS at boot.
3. V1, winrun:
   - Map the PE headers.
   - Skip type-0 relocations.
   - Check NumberOfRvaAndSizes before reading the CLR directory.
   - Handle imports by ordinal.
   - Translate `\r` and `\t` in console output.
   - Use 32-bit LONG/DWORD and 16-bit WCHAR.
4. V1, build: add a winrun build rule and put winrun in the lists fed to mkapps and mksigned.
5. V2: WIN_PROTECT downgrades EXECUTE_READWRITE requests to RW on non-code pages and refuses only on code pages. Write GS_BASE on SET_GS_BASE and on the switch path. Note that SYS_SLEEP(0) currently sleeps for one tick.
6. V3: carry `format` in `loaded_program`. Call wm_ask outside proc_lock. Sniff files only on select or open in Files. Resize V3 to M-L.
7. V6/V7: plan fault-safe copy to user memory, or re-validation, for blocking syscalls.
8. V9: give vector 3 DPL 3, or map #GP with error 0x1A to a breakpoint. Add RtlCaptureContext and a real RaiseException dispatcher.
9. Limits section:
   - Tone down the AVX claim.
   - Qualify the MSVC claim: needs vcruntime/UCRT and Heap*.
   - Add non-ASCII names and the 255-character path limit.
   - Mark the i386pep route as unverified. The emulation is present in ld 2.47, but no PE has been produced with it yet.
10. Split V10 into at least two releases.
