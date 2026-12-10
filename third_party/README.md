# Code and data from outside Crimson OS

Everything else in Crimson OS was written for it. These pieces weren't.
They were added in Edition 8 V4 for HTTPS, because good encryption needs
years of outside review that home-made code can't have.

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

To update either one: download the new version, check its published
checksum, replace the files here, and update this page.
