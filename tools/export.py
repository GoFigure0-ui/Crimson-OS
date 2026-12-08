#!/usr/bin/env python3
"""export.py — first half of turning a Hugging Face model into MyOS's
"MYAI" file. Reads config.json, tokenizer.json and the safetensors header,
and writes three small files for tools/mkmodel.c, which does the number
crunching:
  config.txt   dim hidden layers heads kv_heads vocab eps rope_theta bos eos
  tensors.txt  one line per tensor: name file_offset dtype rows cols
  tokenizer.bin  vocab size, merge count, each token's bytes, merge triples
Usage: python3 -I tools/export.py <model folder> <output folder>"""
import json, struct, sys, os

src, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)

cfg = json.load(open(os.path.join(src, "config.json")))
assert cfg["model_type"] == "llama" and cfg["tie_word_embeddings"] and not cfg.get("rope_scaling")
tok = json.load(open(os.path.join(src, "tokenizer.json")))
vocab = tok["model"]["vocab"]
n = cfg["vocab_size"]
added = {a["content"]: a["id"] for a in tok["added_tokens"]}
bos, eos = added["<|im_start|>"], added["<|im_end|>"]
with open(os.path.join(out, "config.txt"), "w") as f:
    f.write("%d %d %d %d %d %d %g %g %d %d\n" % (cfg["hidden_size"], cfg["intermediate_size"],
        cfg["num_hidden_layers"], cfg["num_attention_heads"], cfg["num_key_value_heads"], n,
        cfg["rms_norm_eps"], cfg["rope_theta"], bos, eos))

# GPT-2's byte-level trick: each byte 0..255 is written as some printable
# Unicode character in the vocabulary. Undo it to get the real bytes.
bs = list(range(ord("!"), ord("~") + 1)) + list(range(ord("¡"), ord("¬") + 1)) + list(range(ord("®"), ord("ÿ") + 1))
cs = bs[:]
k = 0
for b in range(256):
    if b not in bs:
        bs.append(b); cs.append(256 + k); k += 1
unbyte = {chr(c): b for b, c in zip(bs, cs)}

texts = [None] * n
for s, i in vocab.items():
    texts[i] = s.encode("utf-8") if s in added else bytes(unbyte[ch] for ch in s)
for s, i in added.items():
    texts[i] = s.encode("utf-8")
assert all(t is not None for t in texts)
assert max(len(t) for t in texts) <= 255
singles = {t for t in texts if len(t) == 1}
# A few bytes never occur in text (some control characters, bytes that
# can't appear in UTF-8) and have no token; MyOS skips them. Everything
# you can type must have one.
assert all(bytes([b]) in singles for b in list(range(32, 127)) + [9, 10]), "typable byte without a token"

merges = []
for m in tok["model"]["merges"]:
    a, b = m.split(" ") if isinstance(m, str) else m
    merges.append((vocab[a], vocab[b], vocab[a + b]))

with open(os.path.join(out, "tokenizer.bin"), "wb") as f:
    f.write(struct.pack("<II", n, len(merges)))
    for t in texts:
        f.write(bytes([len(t)]) + t)
    for m in merges:
        f.write(struct.pack("<III", *m))

st = os.path.join(src, "model.safetensors")
with open(st, "rb") as f:
    hlen = struct.unpack("<Q", f.read(8))[0]
    hdr = json.loads(f.read(hlen))
with open(os.path.join(out, "tensors.txt"), "w") as f:
    for name, t in hdr.items():
        if name == "__metadata__":
            continue
        shape = t["shape"] + [1] * (2 - len(t["shape"]))
        f.write("%s %d %s %d %d\n" % (name, 8 + hlen + t["data_offsets"][0], t["dtype"], shape[0], shape[1]))
print("vocab", n, "merges", len(merges), "tensors", len(hdr) - 1)
