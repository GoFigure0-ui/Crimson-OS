# Code and data from outside Crimson OS

Everything else in Crimson OS was written for it. These pieces weren't.
Mbed TLS and the certificates were added in Edition 8 V4 for HTTPS,
because good encryption needs years of outside review that home-made code
can't have. stb_image was added in Edition 8 V8 for JPEG pictures (PNG
and GIF are decoded by Crimson OS's own code), and QuickJS for JavaScript.

The MIT licence in the top folder covers Crimson OS's own code only.
Each piece here keeps its own licence, listed below.

## mbedtls/ — Mbed TLS 3.6.8 (LTS)

- From: https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.8
  (`mbedtls-3.6.8.tar.bz2`, released 16 November 2026).
- SHA-256 of that archive: `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`
  (matches the release's published checksum).
- Licence: Mbed TLS is offered under Apache-2.0 *or* GPL-2.0-or-later.
  Crimson OS uses it under **Apache-2.0** (see `mbedtls/LICENSE`).
- Only `include/` and `library/` were copied, unchanged. Crimson OS's
  settings are in `apps/tls/crimson_tls_config.h`. The bits Mbed TLS
  needs from the system (random numbers, the clock, memory) are in
  `apps/tls/tls_platform.c`.

## certs/cacert.pem — the trusted root certificates

- From: https://curl.se/ca/cacert.pem (the curl project's copy of
  Mozilla's list of certificate authorities, dated 3 December 2026).
- SHA-256: `e356a5219f234da64b8589947e3a6f1ed9fc0906358c8d354d804bf3c0ff2f12`
  (matches https://curl.se/ca/cacert.pem.sha256).
- Licence: MPL-2.0, from Mozilla's certificate store.
- It's built into the `fetch` program. Crimson OS's program signing then
  covers it too, so the list can't be changed without being noticed.

## stb/stb_image.h — stb_image v2.34

- From: https://github.com/nothings/stb (`stb_image.h` from the `master`
  branch, downloaded 9 December 2026; the project publishes no checksums).
- SHA-256 of the file: `dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020`
- Licence: public domain (Unlicense) *or* MIT, the author's choice of
  either; see the end of the file.
- Used only for JPEG, in the Browser (`apps/web/image.c`), unchanged.
- Its author warns that it isn't hardened against deliberately malicious
  files. Crimson OS limits the size of pictures it will decode, and keeps
  JPEG behind one function so it can later be swapped for a hardened
  decoder (the author suggests Google's Wuffs).

## quickjs/ — QuickJS 2026-06-04

- From: https://bellard.org/quickjs/ (`quickjs-2026-06-04.tar.xz`,
  downloaded 9 December 2026; the site publishes no checksums).
- SHA-256 of that archive: `b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a`
- Licence: MIT (see `quickjs/LICENSE`), by Fabrice Bellard and Charlie Gordon.
- Only the engine was copied: `quickjs.c`, `libregexp.c`, `libunicode.c`,
  `cutils.c`, `dtoa.c` and their headers (not the command-line tools or
  `quickjs-libc`, its own operating-system layer).
- Four changes, all in `quickjs.c`: `CONFIG_ATOMICS` is left off when
  building for Crimson OS (`__CRIMSON__`), since its programs have no
  threads; an array is sorted with a merge sort (`js_array_merge`), which
  makes fewer comparisons; an interrupt handler that returns 2 stops a script with an
  error the script can catch (`interrupt_kind`); and `js_read_breathe` is
  called now and then while a script is read, so the page can be scrolled.
- Used by the Browser for pages' JavaScript (`apps/web/js.c`). The maths
  it needs is Crimson OS's own (`apps/libc/libm.c`).

## The AI models: SmolLM2-135M-Instruct

- From: https://huggingface.co/HuggingFaceTB/SmolLM2-135M-Instruct
  (`model.safetensors`, downloaded 8 December 2026), by Hugging Face.
- SHA-256 of that file, as downloaded:
  `5af571cbf074e6d21a03528d2330792e532ca608f24ac70a143f6b369968ab8c`
- Licence: **Apache-2.0**, as the model's page states (see `smollm2/LICENSE`).
- Not in git (145 MB each), but on the CD, both **changed by Crimson OS**:
  - `/boot/ai.myai`, for `ai`: converted to 8-bit numbers in Crimson OS's own
    format (`tools/export.py`, `tools/mkmodel.c`).
  - `/boot/ai-do.myai`, for `do`: first trained further on Crimson OS's own
    examples (`tools/ai-train/`), then converted the same way.
- `/boot/ai.kv` is worked out from both models (`tools/mkprompts.c`).

To update any of them: download the new version, check its published
checksum, replace the files here, and update this page.
