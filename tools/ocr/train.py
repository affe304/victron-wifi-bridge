"""Renders hex strings in a browser, cuts them with ocr.js itself and trains the network."""
import base64, glob, json, random, sys, numpy as np
from playwright.sync_api import sync_playwright
random.seed(1); np.random.seed(1)
F = {}
for p in sorted(glob.glob('node_modules/@fontsource/*/files/*-latin-[45]00-normal.woff2')):
    n = p.split('/')[-1].replace('-normal.woff2', ''); F[n] = base64.b64encode(open(p, 'rb').read()).decode()
css = ''.join("@font-face{font-family:'%s';src:url(data:font/woff2;base64,%s)}" % i for i in F.items())
JS = open('ocr.js').read() + r'''
async function gen(jobs){const out=[];for(const j of jobs){await document.fonts.load('20px "'+j.font+'"');
 const c=document.createElement('canvas'),x=c.getContext('2d',{willReadFrequently:true});c.width=Math.ceil(j.size*24+60);c.height=Math.ceil(j.size*3);
 x.fillStyle=j.bg;x.fillRect(0,0,c.width,c.height);x.fillStyle=j.fg;x.font=j.size+'px "'+j.font+'"';x.fillText(j.text,20+j.dx,j.size*1.8+j.dy);
 let k=c;const up=j.size*j.scale<26?2:1;if(j.scale!=1||up>1){const S=j.scale;if(S!=1){k=document.createElement('canvas');k.width=Math.round(c.width*j.scale);k.height=Math.round(c.height*j.scale);const y=k.getContext('2d');y.imageSmoothingQuality='high';y.drawImage(c,0,0,k.width,k.height)}if(up>1){const q=k;k=document.createElement('canvas');k.width=q.width*up;k.height=q.height*up;const y=k.getContext('2d');y.imageSmoothingQuality='high';y.drawImage(q,0,0,k.width,k.height)}}
 const im=k.getContext('2d').getImageData(0,0,k.width,k.height);const t=ocrTokens(im,j.dark).sort((a,b)=>b.n-a.n)[0];
 out.push(t&&t.n==j.text.length?t.feats.map(f=>Array.from(f,v=>Math.round(v*200))):t?t.n:0)}return out}'''
def job(i, font=None):
    roboto = random.random() < .55
    f = font or random.choice([k for k in F if k.startswith('roboto') == roboto])
    s = ''.join(random.choice('0123456789abcdef') for _ in range(32)); s = s.upper() if i % 4 == 0 else s
    dark = random.random() < .15
    fg, bg = random.choice([('#000', '#fff'), ('#212121', '#fff'), ('#222', '#f5f5f5'), ('#444', '#fafafa')])
    if dark: fg, bg = '#eee', '#1e1e1e'
    return dict(font=f, text=s, size=round(random.uniform(13, 64) if random.random() < .7 else random.uniform(12, 24), 1), dx=random.random(), dy=random.random(),
                scale=random.choice([1, 1, 1, .8, 1.5, 2, .65]), fg=fg, bg=bg, dark=dark)
with sync_playwright() as p:
    b = p.chromium.launch(executable_path='/usr/bin/google-chrome', args=['--no-sandbox']); g = b.new_page()
    g.set_content('<style>' + css + '</style>'); g.add_script_tag(content=JS)
    def make(n):
        X, Y, J, bad = [], [], [], []
        for a in range(0, n, 100):
            js = [job(i) for i in range(a, min(n, a + 100))]
            for j, r in zip(js, g.evaluate('gen', js)):
                if isinstance(r, list):
                    X.append(r); Y.append(['0123456789abcdef'.index(c) for c in j['text'].lower()]); J.append(j)
                else: bad.append((r, j['font'], j['size'], j['scale']))
        return np.array(X, np.float32) / 200, np.array(Y), J, bad
    X, Y, J, bad = make(int(sys.argv[1])); Xt, Yt, Jt, badt = make(1500)
    b.close()
print('segmented', len(X), 'missed', len(bad), bad[:25])
np.savez_compressed('data.npz', X=X, Y=Y, Xt=Xt, Yt=Yt, small=np.array([j['size'] * j['scale'] for j in Jt]), rob=np.array([j['font'].startswith('roboto') for j in Jt]))
