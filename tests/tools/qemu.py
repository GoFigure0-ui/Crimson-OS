"""Drives Crimson OS in QEMU for testing: the mouse over QMP (absolute, like
UTM's tablet), the keys over the monitor, and screenshots (PNG with macOS's sips).

  QEMU_EXTRA="-m 1G -cpu max -machine pc,i8042=off -usb -device usb-kbd -device usb-tablet" \\
    python3 -I tests/tools/qemu.py <iso> <output folder> <script>

Script lines: click X Y | dclick X Y | ctrlclick X Y | move X Y | down | up |
  drag X1 Y1 X2 Y2 | type TEXT (\\n: Enter) | key NAME (ctrl-l, esc) |
  wheel N (negative: down) | wait SECONDS | shot NAME
It waits for the desktop before the first line. The screen is 1280x720; the
Mac is 10.0.2.2 (e.g. python3 -m http.server in tests/web). Several can run at
once, each with its own output folder; time things with one at a time."""
import socket, subprocess, sys, time, os, json
iso, out, script = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(out, exist_ok=True)
W, H = 1280, 720
qs, ms, ser = out + "/q.sock", out + "/m.sock", out + "/serial.txt"
for p in (qs, ms, ser):
    if os.path.exists(p): os.remove(p)
extra = os.environ.get("QEMU_EXTRA", "-machine pc,i8042=off -usb -device usb-kbd -device usb-tablet").split()
disk = os.environ.get("DISK")
q = subprocess.Popen(["qemu-system-x86_64", "-cdrom", iso, "-boot", "d", "-display", "none", "-serial", f"file:{ser}",
    "-qmp", f"unix:{qs},server,nowait", "-monitor", f"unix:{ms},server,nowait", *extra,
    *(["-drive", f"file={disk},format=raw,if=ide,index=0"] if disk else [])])
for _ in range(100):
    if os.path.exists(qs) and os.path.exists(ms): break
    time.sleep(0.1)
qmp = socket.socket(socket.AF_UNIX); qmp.connect(qs); qmp.settimeout(5)
f = qmp.makefile("rw"); f.readline()
f.write(json.dumps({"execute": "qmp_capabilities"}) + "\n"); f.flush(); f.readline()
mon = socket.socket(socket.AF_UNIX); mon.connect(ms); mon.settimeout(0.05)
def hmp(l):
    mon.sendall((l + "\n").encode()); time.sleep(0.06)
    end = time.time() + 1
    try:
        while time.time() < end and mon.recv(4096): pass
    except socket.timeout: pass
def ev(events):
    f.write(json.dumps({"execute": "input-send-event", "arguments": {"events": events}}) + "\n"); f.flush()
    end = time.time() + 5
    while time.time() < end:
        try: r = json.loads(f.readline())
        except (socket.timeout, ValueError): return
        if "return" in r or "error" in r: return
def move(x, y):
    ev([{"type": "abs", "data": {"axis": "x", "value": int(x * 32767 / (W - 1))}},
        {"type": "abs", "data": {"axis": "y", "value": int(y * 32767 / (H - 1))}}]); time.sleep(0.15)
def btn(down, b="left"): ev([{"type": "btn", "data": {"down": down, "button": b}}]); time.sleep(0.15)
KEYS = {" ": "spc", "\n": "ret", "-": "minus", ".": "dot", "/": "slash", "_": "shift-minus", ":": "shift-semicolon",
        "=": "equal", "?": "shift-slash", "&": "shift-7", ",": "comma", "'": "apostrophe"}
def typ(s):
    for c in s:
        k = KEYS.get(c, ("shift-" + c.lower()) if c.isupper() else c)
        hmp("sendkey " + k)
def serial():
    try: return open(ser, "rb").read().decode("latin-1")
    except FileNotFoundError: return ""
end = time.time() + 40
while "Type 'help'" not in serial() and time.time() < end: time.sleep(0.2)
time.sleep(9)                                    # boot screen
for line in open(script):
    a = line.split()
    if not a: continue
    c = a[0]
    if c == "click": move(int(a[1]), int(a[2])); btn(True); btn(False); time.sleep(0.4)
    elif c == "dclick": move(int(a[1]), int(a[2])); btn(True); btn(False); btn(True); btn(False); time.sleep(0.4)
    elif c == "ctrlclick":
        move(int(a[1]), int(a[2]))
        ev([{"type": "key", "data": {"down": True, "key": {"type": "qcode", "data": "ctrl"}}}]); time.sleep(0.1)
        btn(True); btn(False)
        ev([{"type": "key", "data": {"down": False, "key": {"type": "qcode", "data": "ctrl"}}}]); time.sleep(0.4)
    elif c == "move": move(int(a[1]), int(a[2]))
    elif c == "down": btn(True)
    elif c == "up": btn(False); time.sleep(0.4)
    elif c == "drag":
        x1, y1, x2, y2 = map(int, a[1:5]); move(x1, y1); btn(True)
        for k in range(1, 9): move(x1 + (x2 - x1) * k // 8, y1 + (y2 - y1) * k // 8)
        btn(False); time.sleep(0.4)
    elif c == "type": typ(line.split(" ", 1)[1].rstrip("\n").replace("\\n", "\n")); time.sleep(0.5)
    elif c == "key": hmp("sendkey " + a[1]); time.sleep(0.3)
    elif c == "wheel":
        b = "wheel-up" if int(a[1]) > 0 else "wheel-down"
        for _ in range(abs(int(a[1]))): btn(True, b); btn(False, b)
        time.sleep(0.4)
    elif c == "wait": time.sleep(float(a[1]))
    elif c == "shot":
        time.sleep(0.3); hmp(f"screendump {out}/{a[1]}.ppm"); time.sleep(0.5)
        subprocess.run(["sips", "-s", "format", "png", f"{out}/{a[1]}.ppm", "--out", f"{out}/{a[1]}.png"], capture_output=True)
q.kill(); q.wait()
