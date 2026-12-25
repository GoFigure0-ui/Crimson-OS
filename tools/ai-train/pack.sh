#!/bin/sh
# Turns a trained model into Crimson OS's 8-bit file: pack.sh <in.safetensors> <out.myai>
set -e
cd "$(dirname "$0")/../.."
src=${MODEL_SRC:-model-src}
d=$(mktemp -d); trap 'rm -rf "$d"' EXIT
python3 -I tools/export.py "$src" "$d/out" 
cc -O2 -o "$d/mkmodel" tools/mkmodel.c -lm
"$d/mkmodel" "$d/out" "$1" "$2"
