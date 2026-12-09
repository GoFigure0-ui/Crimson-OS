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

3. Pre-read the AI's instructions (`aiprompt.c`) into `ai.kv`. Redo this
   whenever `aiprompt.c` changes; until you do, Crimson OS notices that the file
   is out of date and reads the instructions itself, which is slow
   (`do` takes about 3 minutes instead of 10 seconds).

   ```bash
   cc -O2 -o model-src/mkprompts tools/mkprompts.c aiprompt.c llm.c && model-src/mkprompts model-src/smollm2-135m.myai model-src/ai.kv
   ```

4. `make` puts both files on the CD as `/boot/ai.myai` and `/boot/ai.kv`.
   Without them, the ISO is the usual 8 MB and `ai` says there's no model.

## Trying things on the Mac

- `tools/llmtest.c` asks the model a question:
  `model-src/llmtest model-src/smollm2-135m.myai "What is the capital of France?"`
- `mkprompts --do` shows which command `do` would choose:
  `model-src/mkprompts model-src/smollm2-135m.myai --do "show me notes.txt" "delete old.txt"`
