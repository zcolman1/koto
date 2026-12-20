#!/usr/bin/env python3
"""Live tuner for the R1 panel's colour calibration (LG35583 gamma tables, src/device/panelcal.c).

    tools/paneltune.py [--port 8766]    then open http://127.0.0.1:8766

Builds and pushes the helper (build/target/paneltune -> /tmp/paneltune on the R1) and writes the tables over adb
as the sliders move. Each channel's slider s moves its pair of tables along D = green's stock - blue's stock, the one
direction measured (table = stock - s/100 * D, rounded, clamped to 0..255 and the first value to 0..0x7f): a higher
table is a weaker colour, so + strengthens a channel and - weakens it. The sliders start at the values the built-in
tables (panelcal_calibrated) were made with. The tables are re-sent every 2 s, because a screen wake makes koto
write its built-in ones again; koto's next wake or start restores its own after the tuner stops.
"""
import argparse
import json
import re
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PANELCAL_C = ROOT / "src/device/panelcal.c"
HELPER = ROOT / "build/target/paneltune"
DEVICE_HELPER = "/tmp/paneltune"
CHANNELS = {"blue": (0, 1), "green": (2, 3), "red": (4, 5)}  # E0/E1, E2/E3, E4/E5 (BGR)
RESEND_S = 2.0


def parse_tables(src, name):
    m = re.search(r"\b" + name + r"\[PANELCAL_TABLES\]\[PANELCAL_PARAMS\]\s*=\s*\{(.*?)\};", src, re.S)
    if not m:
        sys.exit(f"paneltune: {name} not found in {PANELCAL_C}")
    rows = [[int(v, 16) for v in re.findall(r"0x([0-9a-fA-F]{2})", r)] for r in re.findall(r"\{([^{}]*)\}", m.group(1))]
    if len(rows) != 6 or any(len(r) != 18 for r in rows):
        sys.exit(f"paneltune: {name} is not 6 x 18")
    return rows


SRC = PANELCAL_C.read_text()
STOCK = parse_tables(SRC, "panelcal_stock")
BUILTIN = parse_tables(SRC, "panelcal_calibrated")
D = [[g - b for g, b in zip(STOCK[2 + k], STOCK[0 + k])] for k in (0, 1)]  # positive, negative


def channel_tables(ch, s):
    """The pair of tables for one channel at strength s, and how many values past the first hit a limit (the first
    sits at 0 or 0x7f in every table, built-in included)."""
    out, clamped = [], 0
    for k, idx in enumerate(CHANNELS[ch]):
        row = []
        for i, (v, d) in enumerate(zip(STOCK[idx], D[k])):
            x = round(v - s / 100.0 * d)
            hi = 0x7F if i == 0 else 0xFF
            if i and (x < 0 or x > hi):
                clamped += 1
            row.append(max(0, min(hi, x)))
        out.append(row)
    return out, clamped


def tables(strength):
    t = [None] * 6
    clamped = {}
    for ch, idx in CHANNELS.items():
        pair, clamped[ch] = channel_tables(ch, strength[ch])
        t[idx[0]], t[idx[1]] = pair
    return t, clamped


def fit_builtin():
    """The integer slider value per channel that reproduces the built-in tables best."""
    out = {}
    for ch, idx in CHANNELS.items():
        target = [BUILTIN[idx[0]], BUILTIN[idx[1]]]
        out[ch] = min(range(-300, 301), key=lambda s: sum(
            abs(a - b) for ra, rb in zip(channel_tables(ch, s)[0], target) for a, b in zip(ra, rb)))
    exact = tables(out)[0] == BUILTIN
    return out, exact


def c_text(t, strength):
    lines = [f"/* red {strength['red']:+d}, green {strength['green']:+d}, blue {strength['blue']:+d} (tools/paneltune.py) */",
             "const uint8_t panelcal_calibrated[PANELCAL_TABLES][PANELCAL_PARAMS] = {"]
    lines += ["\t{" + ", ".join(f"0x{v:02x}" for v in row) + "}," for row in t]
    lines.append("};")
    return "\n".join(lines)


def hexstr(t):
    return "".join(f"{v:02x}" for row in t for v in row)


class Writer(threading.Thread):
    """Sends the newest tables (or a mode) to the R1: at once on a change, and again every RESEND_S."""

    def __init__(self):
        super().__init__(daemon=True)
        self.cv = threading.Condition()
        self.arg = None
        self.dirty = False
        self.status = {"ok": None, "ms": None, "error": None, "at": None}

    def send(self, arg):
        with self.cv:
            self.arg, self.dirty = arg, True
            self.cv.notify()

    def run(self):
        while True:
            with self.cv:
                if not self.dirty:
                    self.cv.wait(RESEND_S)
                arg, self.dirty = self.arg, False
            if arg is None:
                continue
            t0 = time.monotonic()
            try:
                r = subprocess.run(["adb", "shell", f"{DEVICE_HELPER} {arg}; echo rc=$?"], capture_output=True,
                                   text=True, timeout=5)
                out = (r.stdout + r.stderr).strip()
                ok = out.endswith("rc=0")
                err = None if ok else (out.replace("rc=", "exit ") or f"adb exit {r.returncode}")
            except Exception as e:  # adb missing, R1 unplugged, timeout
                ok, err = False, str(e)
            self.status = {"ok": ok, "ms": round((time.monotonic() - t0) * 1000), "error": err, "at": time.time()}


STATE_LOCK = threading.Lock()
START, START_EXACT = fit_builtin()
state = {"strength": dict(START), "mode": "live"}
writer = Writer()


def apply():
    """Pushes what the current state shows: the slider tables, or the stock/built-in ones while comparing."""
    mode = state["mode"]
    if mode == "stock":
        writer.send(hexstr(STOCK))
    elif mode == "builtin":
        writer.send(hexstr(BUILTIN))
    else:
        writer.send(hexstr(tables(state["strength"])[0]))


def snapshot():
    t, clamped = tables(state["strength"])
    return {"strength": state["strength"], "mode": state["mode"], "builtin": START, "builtin_exact": START_EXACT,
            "clamped": clamped, "c": c_text(t, state["strength"]), "status": writer.status}


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def reply(self, code, body, ctype="application/json"):
        data = body.encode() if isinstance(body, str) else body
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if self.path == "/":
            self.reply(200, PAGE, "text/html; charset=utf-8")
        elif self.path == "/state":
            with STATE_LOCK:
                self.reply(200, json.dumps(snapshot()))
        else:
            self.reply(404, "{}")

    def do_POST(self):
        try:
            body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", 0))) or b"{}")
        except ValueError:
            return self.reply(400, "{}")
        with STATE_LOCK:
            if self.path == "/set":
                for ch in CHANNELS:
                    if ch in body:
                        state["strength"][ch] = max(-300, min(300, int(body[ch])))
                state["mode"] = "live"
            elif self.path == "/mode" and body.get("mode") in ("live", "stock", "builtin"):
                state["mode"] = body["mode"]
            else:
                return self.reply(404, "{}")
            apply()
            self.reply(200, json.dumps(snapshot()))


PAGE = r"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Panel tuner</title>
<style>
:root{--bg:#f4f4f2;--card:#fff;--fg:#1c1c1c;--dim:#6b6b6b;--line:#dcdcd8;--btn:#ececea;--btn-on:#1c1c1c;--btn-on-fg:#fff;
  --red:#d6403a;--green:#2f9a4c;--blue:#2f6fd6;--warn:#b26a00;--bad:#c0392b}
@media (prefers-color-scheme:dark){:root:not([data-theme="light"]){--bg:#141414;--card:#1e1e1e;--fg:#ececec;--dim:#9a9a9a;
  --line:#333;--btn:#2a2a2a;--btn-on:#ececec;--btn-on-fg:#141414;--red:#ff6b62;--green:#5cc97a;--blue:#6ea0ff;--warn:#f0a640;--bad:#ff6b62}}
:root[data-theme="dark"]{--bg:#141414;--card:#1e1e1e;--fg:#ececec;--dim:#9a9a9a;--line:#333;--btn:#2a2a2a;--btn-on:#ececec;
  --btn-on-fg:#141414;--red:#ff6b62;--green:#5cc97a;--blue:#6ea0ff;--warn:#f0a640;--bad:#ff6b62}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:15px/1.45 system-ui,-apple-system,"Segoe UI",sans-serif}
main{max-width:600px;margin:0 auto;padding:28px 16px 48px}
h1{font-size:20px;margin:0 0 4px;font-weight:650;letter-spacing:-.01em}
.sub{color:var(--dim);margin:0 0 20px;font-size:14px}
.card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:6px 16px;margin-bottom:14px}
.ch{display:grid;grid-template-columns:64px 1fr auto;align-items:center;gap:12px;padding:14px 0}
.ch+.ch{border-top:1px solid var(--line)}
.name{font-weight:600;display:flex;align-items:center;gap:8px}
.dot{width:10px;height:10px;border-radius:50%;background:var(--c)}
input[type=range]{width:100%;accent-color:var(--c);margin:0}
.val{display:flex;align-items:center;gap:4px}
.val input{width:62px;font:inherit;font-variant-numeric:tabular-nums;text-align:right;padding:6px 8px;border:1px solid var(--line);
  border-radius:8px;background:var(--bg);color:var(--fg)}
.step{width:30px;height:32px;border-radius:8px;border:1px solid var(--line);background:var(--btn);color:var(--fg);font:inherit;cursor:pointer}
.meta{grid-column:2/4;font-size:12px;color:var(--dim);margin-top:-8px;min-height:16px}
.meta .warn{color:var(--warn)}
.row{display:flex;flex-wrap:wrap;gap:8px;margin-bottom:14px}
button.b{font:inherit;padding:9px 14px;border-radius:10px;border:1px solid var(--line);background:var(--btn);color:var(--fg);
  cursor:pointer;user-select:none;-webkit-user-select:none;touch-action:none}
button.b.on{background:var(--btn-on);color:var(--btn-on-fg);border-color:var(--btn-on)}
.status{font-size:13px;color:var(--dim);display:flex;align-items:center;gap:8px;margin-bottom:14px}
.led{width:8px;height:8px;border-radius:50%;background:var(--dim)}
.led.ok{background:var(--green)}.led.bad{background:var(--bad)}
details{font-size:13px}
summary{cursor:pointer;color:var(--dim);padding:6px 0}
pre{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px;overflow:auto;font-size:11.5px;margin:6px 0 0}
.note{font-size:13px;color:var(--dim)}
@media (max-width:440px){.ch{grid-template-columns:1fr auto}.ch input[type=range]{grid-column:1/3;order:3}.meta{grid-column:1/3;margin-top:-4px}}
</style></head><body><main>
<h1>Panel tuner</h1>
<p class="sub">Moves the R1 panel's gamma tables as you drag. + strengthens a channel, − weakens it.</p>
<div class="status"><span class="led" id="led"></span><span id="stat">Connecting…</span></div>
<div class="card" id="chs"></div>
<div class="row">
  <button class="b" id="hold-stock" title="Hold to show the stock tables">Hold: stock</button>
  <button class="b" id="hold-builtin" title="Hold to show the built-in tables (panelcal.c)">Hold: built-in</button>
  <button class="b" id="reset">Reset to built-in</button>
  <button class="b" id="zero">All 0</button>
</div>
<p class="note" id="builtin"></p>
<details><summary>C tables for panelcal.c</summary><pre id="c"></pre></details>
</main>
<script>
const CH=[["red","Red","--red"],["green","Green","--green"],["blue","Blue","--blue"]];
const box=document.getElementById("chs");let S=null,timer=null,pending={};
for(const [k,label,c] of CH){
  const d=document.createElement("div");d.className="ch";d.style.setProperty("--c",`var(${c})`);
  d.innerHTML=`<div class="name"><span class="dot"></span>${label}</div>
  <input type="range" min="-300" max="300" step="1" id="r-${k}" aria-label="${label}">
  <div class="val"><button class="step" data-k="${k}" data-d="-1" aria-label="${label} down">−</button>
  <input type="number" min="-300" max="300" step="1" id="n-${k}" aria-label="${label} value">
  <button class="step" data-k="${k}" data-d="1" aria-label="${label} up">+</button></div>
  <div class="meta" id="m-${k}"></div>`;
  box.appendChild(d);
}
async function post(path,body){
  const r=await fetch(path,{method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(body)});
  render(await r.json());
}
function setCh(k,v){
  v=Math.max(-300,Math.min(300,Math.round(+v||0)));
  document.getElementById("r-"+k).value=v;document.getElementById("n-"+k).value=v;
  pending[k]=v;clearTimeout(timer);timer=setTimeout(()=>{const p=pending;pending={};post("/set",p)},25);
}
for(const [k] of CH){
  document.getElementById("r-"+k).addEventListener("input",e=>setCh(k,e.target.value));
  document.getElementById("n-"+k).addEventListener("change",e=>setCh(k,e.target.value));
}
box.addEventListener("click",e=>{const b=e.target.closest(".step");if(b)setCh(b.dataset.k,S.strength[b.dataset.k]+(+b.dataset.d))});
function hold(id,mode){
  const b=document.getElementById(id);
  const down=e=>{e.preventDefault();b.classList.add("on");post("/mode",{mode})};
  const up=()=>{if(b.classList.contains("on")){b.classList.remove("on");post("/mode",{mode:"live"})}};
  b.addEventListener("pointerdown",down);b.addEventListener("pointerup",up);b.addEventListener("pointerleave",up);b.addEventListener("pointercancel",up);
}
hold("hold-stock","stock");hold("hold-builtin","builtin");
document.getElementById("reset").onclick=()=>post("/set",S.builtin);
document.getElementById("zero").onclick=()=>post("/set",{red:0,green:0,blue:0});
function render(s){
  S=s;
  for(const [k] of CH){
    const r=document.getElementById("r-"+k),n=document.getElementById("n-"+k);
    if(!(k in pending)){if(document.activeElement!==r)r.value=s.strength[k];if(document.activeElement!==n)n.value=s.strength[k];}
    const c=s.clamped[k],diff=s.strength[k]-s.builtin[k];
    document.getElementById("m-"+k).innerHTML=(diff?`${diff>0?"+":""}${diff} from built-in`:"built-in")+
      (c?` · <span class="warn">${c} value${c>1?"s":""} at the table's limit</span>`:"");
  }
  const b=s.builtin;
  document.getElementById("builtin").textContent=`Built-in: red ${b.red>0?"+":""}${b.red}, green ${b.green>0?"+":""}${b.green}, blue ${b.blue>0?"+":""}${b.blue}`+
    (s.builtin_exact?"":" (nearest; the built-in tables are not on this scale)")+". Changes stay on the panel until koto's next wake or start.";
  document.getElementById("c").textContent=s.c;
  const st=s.status,led=document.getElementById("led"),txt=document.getElementById("stat");
  const shown=s.mode==="live"?"tuned":s.mode==="stock"?"stock":"built-in";
  if(st.ok===null){led.className="led";txt.textContent="Waiting for the first write…";}
  else if(st.ok){led.className="led ok";txt.textContent=`R1 showing ${shown} · last write ${st.ms} ms`;}
  else{led.className="led bad";txt.textContent=`Write failed: ${st.error}`;}
}
async function poll(){try{const r=await fetch("/state");render(await r.json())}catch(e){document.getElementById("led").className="led bad";
  document.getElementById("stat").textContent="Tuner server not running"}}
poll();setInterval(poll,1000);
</script></body></html>
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", type=int, default=8766)
    ap.add_argument("--no-push", action="store_true", help="the helper is already on the R1")
    args = ap.parse_args()
    if not args.no_push:
        subprocess.run(["make", "-C", str(ROOT), "build/target/paneltune"], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["adb", "push", str(HELPER), DEVICE_HELPER], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["adb", "shell", f"chmod 755 {DEVICE_HELPER}"], check=True)
    print(f"paneltune: built-in = red {START['red']:+d}, green {START['green']:+d}, blue {START['blue']:+d}"
          + ("" if START_EXACT else " (nearest)"))
    writer.start()
    with STATE_LOCK:
        apply()
    srv = ThreadingHTTPServer(("127.0.0.1", args.port), Handler)
    print(f"paneltune: http://127.0.0.1:{args.port}")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
