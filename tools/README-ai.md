# The built-in AI: making its files

Crimson OS's `ai` and `do` commands run SmolLM2-135M-Instruct (by Hugging Face,
Apache-2.0 licence) inside Crimson OS. The model isn't stored in git (it's
144 MB); these steps rebuild it. Everything here runs on the Mac.

1. Download the model (about 271 MB) into `model-src/`, which git ignores:

   ```bash
   mkdir -p model-src && cd model-src && for f in config.json tokenizer.json model.safetensors; do curl -LfO "https://huggingface.co/HuggingFaceTB/SmolLM2-135M-Instruct/resolve/main/$f"; done; cd ..
   ```

2. Convert it to Crimson OS's 8-bit "MYAI" format (`llm.h`):

   ```bash
   python3 -I tools/export.py model-src model-src/out
   ```

   ```bash
   cc -O2 -o model-src/mkmodel tools/mkmodel.c -lm && model-src/mkmodel model-src/out model-src/model.safetensors model-src/smollm2-135m.myai
   ```

3. Get the model for `do`: train it (see "Training it on the tools" below) and
   put it at `model-src/crimson-do.myai`. It's the same model, trained on
   Crimson's tools. Git ignores it, so **keep a copy**: training again gives a
   slightly different one.

4. Pre-read both models' instructions (`aiprompt.c`) into `ai.kv`. Redo this
   whenever `aiprompt.c` or a model changes; until you do, Crimson OS notices
   and reads the instructions itself, which takes some seconds longer.

   ```bash
   cc -O2 -o model-src/mkprompts tools/mkprompts.c aiprompt.c llm.c && model-src/mkprompts model-src/smollm2-135m.myai model-src/crimson-do.myai model-src/ai.kv
   ```

5. `make` puts them on the CD as `/boot/ai.myai` (`ai`), `/boot/ai-do.myai`
   (`do`) and `/boot/ai.kv`. Without a model, its command says so. The PC needs
   about 1 GB of memory for both; with 512 MB only `do` has its model.

## Trying things on the Mac

- `tools/llmtest.c` asks the model a question:
  `model-src/llmtest model-src/smollm2-135m.myai "What is the capital of France?"`
- `tests/ai/run.sh tools` shows what `do` makes of a list of requests (`-v` for
  every answer).

## Testing `do`

- `tests/ai/run.sh check` tries the checks between the AI and the shell
  (`aicheck.c`) and the tools (`aitools.c`, `aifind.c`, `aitoolrun.c`) with a
  pretend disk. It takes a few seconds.
- `tests/ai/run.sh tools` asks `do`'s model the 300 requests in
  `tests/ai/requests.txt` and says how many it got right.
  `tests/ai/run.sh tools "" tests/ai/fresh.txt` does the 150 others.
  **Never train on any of them.**
- `tests/ai/run.sh score` measures the old `do`, from before the trained model.

A shell command that a tool turns into is listed in `aiprompt.c` and needs a
check in `aicheck.c`: without one it's always refused, unless it takes no
words.

## The tools

`aitools.c` lists what an AI may use. In Crimson OS, `tool` shows the list and
`tool <name> ...` uses one by hand, with no model: `tool find_file milk`. A new
tool needs a row in `ai_tools`, a check in the same file, and a line in
`tests/ai/tooltest.c` (the tests complain if it has none).

## Training it on the tools

In `tools/ai-train/`. Results go to `model-src/train/`, which git ignores.
PyTorch lives in `model-src/venv` (delete that folder to remove it):

```bash
uv venv --python python3.14 model-src/venv && uv pip install --python model-src/venv/bin/python torch==2.16.0 numpy
```

1. `examples.py` writes the examples from patterns, holds some patterns out,
   and drops anything too close to the 300 test requests:

   ```bash
   python3 -I tools/ai-train/examples.py model-src/train 12000
   ```

2. `tokens.c` turns them into tokens with Crimson's own tokenizer:

   ```bash
   cc -O2 -o model-src/train/tokens tools/ai-train/tokens.c aitools.c aiprompt.c llm.c -Wl,-undefined,dynamic_lookup && for x in train dev; do model-src/train/tokens model-src/smollm2-135m.myai model-src/train/$x.tsv model-src/train/$x.bin; done
   ```

3. `train.py` trains (3 times through, about 14 minutes on an M1 Pro):

   ```bash
   caffeinate -i model-src/venv/bin/python -I tools/ai-train/train.py model-src/model.safetensors model-src/train/train.bin model-src/train/dev.bin model-src/train/run1.safetensors 3 1e-4
   ```

4. `pack.sh` makes the 8-bit file, and the score says how good it is:

   ```bash
   tools/ai-train/pack.sh model-src/train/run1.safetensors model-src/train/run1.myai && tests/ai/run.sh tools model-src/train/run1.myai
   ```

Look at the held-out patterns (`... run1.myai model-src/train/dev.tsv`) while
improving the examples, and at the 300 requests and `tests/ai/fresh.txt` only to score a finished run:
fixing examples because of what those get wrong would make the score lie.

To use a new model in Crimson OS, copy it to `model-src/crimson-do.myai` and do
step 4 above again.
