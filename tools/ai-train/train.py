#!/usr/bin/env python3
"""train.py — fine-tunes SmolLM2-135M-Instruct on Crimson's tools.
  venv/bin/python -I tools/ai-train/train.py <model.safetensors> <train.bin> <dev.bin> <out.safetensors> [epochs] [lr] [max steps]
The output has the same shape and format (BF16), so tools/mkmodel.c takes it.
With max steps 0 it only checks that the model is read correctly."""
import json, math, struct, sys, time
import numpy as np, torch, torch.nn.functional as T
src, tr, dv, out = sys.argv[1:5]
EPOCHS = float(sys.argv[5]) if len(sys.argv) > 5 else 3
LR = float(sys.argv[6]) if len(sys.argv) > 6 else 1e-4
MAX = int(sys.argv[7]) if len(sys.argv) > 7 else 10**9
torch.manual_seed(1); rng = np.random.default_rng(1)
dev = "mps" if torch.backends.mps.is_available() else "cpu"
DIM, LAYERS, HEADS, KV, HD, EPS, THETA = 576, 30, 9, 3, 64, 1e-5, 100000.0

raw = open(src, "rb").read(); hl = struct.unpack("<Q", raw[:8])[0]; head = json.loads(raw[8:8 + hl])
P = {}
for k, v in head.items():
    if k == "__metadata__": continue
    assert v["dtype"] == "BF16", k
    a, b = v["data_offsets"]
    P[k] = torch.frombuffer(bytearray(raw[8 + hl + a:8 + hl + b]), dtype=torch.bfloat16).reshape(v["shape"]).float().to(dev).requires_grad_(True)
assert len(P) == 2 + 9 * LAYERS, len(P)
pos = torch.arange(512, device=dev).float(); inv = 1.0 / THETA ** (torch.arange(0, HD, 2, device=dev).float() / HD)
COS, SIN = torch.cos(pos[:, None] * inv), torch.sin(pos[:, None] * inv)
def rope(x):                                     # Hugging Face's layout: first half, second half
    c, s = COS[:x.shape[2]], SIN[:x.shape[2]]; a, b = x[..., :HD // 2], x[..., HD // 2:]
    return torch.cat((a * c - b * s, b * c + a * s), -1)
def norm(x, w): return x * torch.rsqrt(x.pow(2).mean(-1, keepdim=True) + EPS) * w
def model(ids):
    B, N = ids.shape; x = T.embedding(ids, P["model.embed_tokens.weight"])
    for i in range(LAYERS):
        g = lambda n: P[f"model.layers.{i}.{n}.weight"]
        h = norm(x, g("input_layernorm"))
        q = rope(T.linear(h, g("self_attn.q_proj")).view(B, N, HEADS, HD).transpose(1, 2))
        k = rope(T.linear(h, g("self_attn.k_proj")).view(B, N, KV, HD).transpose(1, 2)).repeat_interleave(HEADS // KV, 1)
        v = T.linear(h, g("self_attn.v_proj")).view(B, N, KV, HD).transpose(1, 2).repeat_interleave(HEADS // KV, 1)
        a = T.scaled_dot_product_attention(q, k, v, is_causal=True).transpose(1, 2).reshape(B, N, DIM)
        x = x + T.linear(a, g("self_attn.o_proj"))
        h = norm(x, g("post_attention_layernorm"))
        x = x + T.linear(T.silu(T.linear(h, g("mlp.gate_proj"))) * T.linear(h, g("mlp.up_proj")), g("mlp.down_proj"))
    return norm(x, P["model.norm.weight"])

def load(p):
    d = np.fromfile(p, dtype=np.int32); i = 0; r = []
    while i < len(d): n, s = int(d[i]), int(d[i + 1]); r.append((d[i + 2:i + 2 + n], s)); i += 2 + n
    return r
def batch(ex):
    n = max(len(e[0]) for e in ex); n = (n + 7) // 8 * 8                 # few different shapes: quicker on the GPU
    ids = np.full((len(ex), n), 2); want = np.full((len(ex), n), -100)
    for j, (t, s) in enumerate(ex): ids[j, :len(t)] = t; want[j, s - 1:len(t) - 1] = t[s:]
    return torch.tensor(ids, device=dev), torch.tensor(want, device=dev)
def loss_of(ex, red="mean"):
    ids, want = batch(ex); h = model(ids); m = want != -100
    lg = h[m] @ P["model.embed_tokens.weight"].T                        # scores only where an answer is
    return T.cross_entropy(lg, want[m], reduction=red), lg, want[m], m
def check(data):
    tot = n = right = 0
    with torch.no_grad():
        for i in range(0, len(data), 50):
            l, lg, w, m = loss_of(data[i:i + 50], "sum"); tot += l.item(); n += len(w)
            ok = torch.zeros(m.shape, device=dev); ok[m] = (lg.argmax(-1) != w).float(); right += (ok.sum(1) == 0).sum().item()
    return tot / n, right / len(data)
train, held = load(tr), load(dv)
l, r = check(held[:200]); print(f"before training: held-out loss {l:.3f}, whole answers right {r:.1%}", flush=True)
if MAX == 0: sys.exit()

BS = 32; steps = min(MAX, int(len(train) * EPOCHS / BS)); warm = max(1, steps // 20)
opt = torch.optim.AdamW([{"params": [p for k, p in P.items() if "norm" not in k], "weight_decay": 0.01}, {"params": [p for k, p in P.items() if "norm" in k], "weight_decay": 0}], lr=LR, betas=(0.9, 0.99))
order = []; t0 = time.time(); run = 0.0
for s in range(steps):
    if not order:                                                        # each time through: mixed, then grouped by length
        idx = rng.permutation(len(train)); idx = np.concatenate([sorted(c, key=lambda i: len(train[i][0])) for c in np.array_split(idx, max(1, len(idx) // (BS * 40)))])
        order = [idx[i:i + BS] for i in range(0, len(idx) - BS + 1, BS)]; rng.shuffle(order)
    lr = LR * min((s + 1) / warm, 0.5 * (1 + math.cos(math.pi * max(0, s - warm) / max(1, steps - warm))) + 0.02)
    for g in opt.param_groups: g["lr"] = lr
    loss = loss_of([train[i] for i in order.pop()])[0]; loss.backward()
    torch.nn.utils.clip_grad_norm_(P.values(), 1.0); opt.step(); opt.zero_grad(set_to_none=True)
    run += loss.detach()
    if (s + 1) % 50 == 0 or s + 1 == steps:
        e = time.time() - t0; print(f"step {s + 1}/{steps}  loss {run.item() / ((s % 50) + 1):.3f}  {e:.0f} s, {e / (s + 1) * (steps - s - 1):.0f} s left", flush=True); run = 0.0
        assert math.isfinite(e)
    if (s + 1) % 400 == 0: l, r = check(held[:200]); print(f"   held-out loss {l:.3f}, whole answers right {r:.1%}", flush=True)
l, r = check(held); print(f"after: held-out loss {l:.3f}, whole answers right {r:.1%}", flush=True)
buf = bytearray(raw)
for k, p in P.items():
    a, b = head[k]["data_offsets"]; d = p.detach().cpu().to(torch.bfloat16).contiguous().view(torch.uint8).numpy().tobytes(); assert len(d) == b - a
    assert torch.isfinite(p).all(), k; buf[8 + hl + a:8 + hl + b] = d
open(out, "wb").write(buf); print("saved", out)
