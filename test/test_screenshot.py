"""Reads made-up keys from screenshots with the page's own code in Chrome.
usage: test_screenshot.py <real iPhone screenshot with blacked-out fields> <folder with Roboto woff2>"""
import base64, io, os, random, sys
from PIL import Image
from playwright.sync_api import sync_playwright
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../firmware/web")); from build_web import page
random.seed(3); real = Image.open(sys.argv[1]).convert("RGB")
real.paste((255, 255, 255), (215, 1240, 980, 1340)); real.paste((255, 255, 255), (215, 1530, 980, 1620))
def uri(im):
    b = io.BytesIO(); im.save(b, "PNG"); return "data:image/png;base64," + base64.b64encode(b.getvalue()).decode()
font = lambda w: base64.b64encode(open(f"{sys.argv[2]}/roboto-latin-{w}-normal.woff2", "rb").read()).decode()
css = "".join("@font-face{font-family:Roboto;font-weight:%d;src:url(data:font/woff2;base64,%s)}" % (w, font(w)) for w in (400, 500))
def dialog(mac, key, w, fs, dark, line):  # the Android / desktop dialog
    bg, fg = ("#2b2b2b", "#eee") if dark else ("#fff", "#212121")
    f = f"border-bottom:1px solid #888" if line else "border:2px solid #999;border-radius:6px;padding:.9em 1em"
    return f"""<style>{css}body{{margin:0;background:#6a6a6a;font:{fs}px Roboto;color:{fg}}}.d{{background:{bg};margin:4em auto;width:{w}px;padding:1.6em;box-sizing:border-box}}h3{{font-weight:500;font-size:1.2em}}.f{{{f};margin:.4em 0 1.5em}}</style>
<p style="padding:0 1em">Product info &nbsp; SmartShunt HQ2142ABCDE &nbsp; v4.17</p><div class=d><h3>Instant readout encryption data</h3><p>Only share this data with people you trust.</p><p>Please note that the Instant Readout encryption key will change when the Bluetooth PIN code is changed/reset.</p>MAC Address<div class=f>{mac}</div>Encryption Key<div class=f>{key}</div><p style="text-align:right;color:#2a78c8">OK</p></div>"""
hx = lambda n: "".join(random.choice("0123456789abcdef") for _ in range(n))
with sync_playwright() as p:
    b = p.chromium.launch(executable_path="/usr/bin/google-chrome", args=["--no-sandbox"])
    app = b.new_page(); app.set_content(page().replace("tick().then", "0&&tick().then").replace("setInterval(tick,2000)", "0"))
    read = lambda data, mime: app.evaluate("async([d,m])=>{const f=new File([Uint8Array.from(atob(d),c=>c.charCodeAt(0))],'x',{type:m});return readShot(f)}", [base64.b64encode(data).decode(), mime])
    cases = {"iPhone": None, "iPhone, WhatsApp-JPEG": None, "Android 1080": (980, 37, 0, 1, 1080), "Android 720": (640, 25, 0, 1, 720), "Android mörkt": (980, 37, 1, 1, 1080), "dator 1x": (460, 15, 0, 0, 900), "dator 2x": (920, 30, 0, 0, 1800)}
    tot = {}
    for name, c in cases.items():
        s = b.new_page(); good = mgood = inalt = 0; N = 40; qs = []
        for i in range(N):
            key, mac = hx(32), hx(12)
            if i % 4 == 3 and c: key, mac = key.upper(), mac.upper()
            if i % 5 == 4: mac = ":".join(mac[j:j+2] for j in range(0, 12, 2))
            if c is None:
                s.set_viewport_size({"width": 1179, "height": 2556})
                s.set_content(f"<style>{css}body{{margin:0;background:url({uri(real) if i == 0 else 'x'});}}p{{position:absolute;margin:0;font:42px Roboto;color:#212121;left:227px}}</style><p style='top:1266px'>{mac}<p style='top:1550px'>{key}") if i == 0 else s.evaluate("([m,k])=>{const p=document.querySelectorAll('p');p[0].textContent=m;p[1].textContent=k}", [mac, key])
            else: s.set_viewport_size({"width": c[4], "height": 1400}); s.set_content(dialog(mac, key, *c[:4]))
            s.evaluate("document.fonts.ready"); im = Image.open(io.BytesIO(s.screenshot())).convert("RGB"); mime = "image/png"; o = io.BytesIO()
            if "JPEG" in name: im = im.resize((738, 1600), Image.LANCZOS); im.save(o, "JPEG", quality=70); mime = "image/jpeg"
            else: im.save(o, "PNG")
            if i == 0: im.save(f"/tmp/shot_{name.replace(' ', '_').replace(',', '')}.png")
            r = read(o.getvalue(), mime); k, m = key.lower(), mac.lower().replace(":", "")
            if r: qs.append(r["q"]); good += r["key"] == k; mgood += r["mac"] == m
            if r and r["key"] != k:
                alt = dict((x[0], x[1]) for x in r["alt"]); inalt += all(r["key"][j] == k[j] or alt.get(j) == k[j] for j in range(32))
        print(f"{name:24} nyckel {good}/{N}  går att rätta {inalt}  MAC {mgood}/{N}  lägsta säkerhet {min(qs or [0]):.3f}", flush=True); s.close()
    # pictures without a key must not give one
    for t in ("Hello", "<h1>0123456789</h1><p>Serial number HQ2142ABCDEFGHIJKLMNOPQRSTUVWX"):
        s = b.new_page(); s.set_content(t); print("ingen nyckel:", read(s.screenshot(), "image/png"))
    b.close()
