#!/bin/sh
# Tests for the AI, on the Mac (nothing here runs in Crimson OS).
#   tests/ai/run.sh check   the checks between the AI and the shell, and the tools (a few seconds)
#   tests/ai/run.sh tools [model.myai] [requests] [-v]   what the trained model makes of them (half a minute)
#   tests/ai/run.sh score   the same for the old "do" (about a minute)
set -e
cd "$(dirname "$0")/../.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
case "$1" in
check)
    # The real path code: the part of security.c from "Paths" to the shell's limits.
    { printf '#include <stdint.h>\n#include <string.h>\n#include "../../fs.h"\n#include "../../security.h"\n' | sed "s#../../#$PWD/#"
      sed -n '/^\/\* -* Paths -* \*\//,/^\/\* -* The shell.s own limits/p' security.c | sed '$d'; } > "$out/paths.c"
    cc -g -O1 -Wall -Wextra -fsanitize=address,undefined -o "$out/checktest" tests/ai/checktest.c aicheck.c aiprompt.c llm.c "$out/paths.c"
    "$out/checktest"
    cc -g -O1 -Wall -Wextra -fsanitize=address,undefined -o "$out/tooltest" tests/ai/tooltest.c aitools.c aifind.c aitoolrun.c aicheck.c aiprompt.c llm.c "$out/paths.c"
    "$out/tooltest"
    cc -g -O1 -Wall -Wextra -fsanitize=address,undefined -o "$out/decodetest" tests/ai/decodetest.c aidecode.c aitools.c aiprompt.c -Wl,-undefined,dynamic_lookup
    "$out/decodetest" ;;
score)
    shift
    cc -O2 -Wall -Wextra -o "$out/score" tests/ai/score.c aiprompt.c llm.c
    "$out/score" model-src/smollm2-135m.myai tests/ai/requests.txt "$@" ;;
tools)
    model=${2:-model-src/crimson-do.myai}; asks=${3:-tests/ai/requests.txt}
    # aitools.c is only here for its list: what its checks need from the kernel is never called.
    cc -O2 -Wall -Wextra -o "$out/toolscore" tests/ai/toolscore.c aitools.c aidecode.c aiprompt.c llm.c -Wl,-undefined,dynamic_lookup
    "$out/toolscore" "$model" "$asks" $4 ;;
*) sed -n '2,5p' "$0"; exit 1 ;;
esac
