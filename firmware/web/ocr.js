// Reads the MAC address and the encryption key from a screenshot of VictronConnect.
// Runs in the browser without internet: finds rows of glyphs, then a tiny neural network
// (OCR_W, trained on Roboto and similar fonts) tells 0-9 and a-f apart.
const OcrW=s=>{const b=atob(s),a=new Int8Array(b.length);for(let i=0;i<b.length;i++)a[i]=b.charCodeAt(i)<<24>>24;return a};
// im: ImageData. Returns tokens [{x,y,h,feats:[Float32Array(192)]}] of at least 8 glyphs
function ocrTokens(im,dark){
 const W=im.width,H=im.height,N=W*H,g=new Float32Array(N),d=im.data;
 for(let i=0;i<N;i++){const v=.3*d[4*i]+.59*d[4*i+1]+.11*d[4*i+2];g[i]=dark?255-v:v}
 // darker than the neighbourhood = ink
 const I=new Float64Array((W+1)*(H+1));
 for(let y=0;y<H;y++){let r=0;for(let x=0;x<W;x++){r+=g[y*W+x];I[(y+1)*(W+1)+x+1]=I[y*(W+1)+x+1]+r}}
 const R=Math.max(12,Math.round(W/40)),ink=new Uint8Array(N);
 for(let y=0;y<H;y++){const a=Math.max(0,y-R),b=Math.min(H,y+R+1);for(let x=0;x<W;x++){const l=Math.max(0,x-R),r=Math.min(W,x+R+1);
  const m=(I[b*(W+1)+r]-I[a*(W+1)+r]-I[b*(W+1)+l]+I[a*(W+1)+l])/((b-a)*(r-l));ink[y*W+x]=g[y*W+x]<m-28?1:0}}
 // connected components
 const box=[],st=new Int32Array(N);
 for(let i=0;i<N;i++)if(ink[i]==1){let n=0,x0=W,x1=0,y0=H,y1=0,c=0;st[n++]=i;ink[i]=2;
  while(n){const p=st[--n],x=p%W,y=(p-x)/W;c++;if(x<x0)x0=x;if(x>x1)x1=x;if(y<y0)y0=y;if(y>y1)y1=y;
   for(let dy=-1;dy<2;dy++)for(let dx=-1;dx<2;dx++){const X=x+dx,Y=y+dy;if(X>=0&&Y>=0&&X<W&&Y<H&&ink[Y*W+X]==1){ink[Y*W+X]=2;st[n++]=Y*W+X}}}
  const h=y1-y0+1,w=x1-x0+1;if(c>3&&h<160&&w<h*9&&w<W/3&&(h>4||w<h*3))box.push({x0,x1,y0,y1})}
 // rows: chain neighbours on the same height
 box.sort((a,b)=>a.x0-b.x0);const used=new Set(),out=[];
 for(const s of box){if(used.has(s)||s.y1-s.y0<7)continue;const t=[s];used.add(s);let y0=s.y0,y1=s.y1,xe=s.x1;
  for(let i=box.indexOf(s)+1;i<box.length;i++){const b=box[i],h=y1-y0+1;if(b.x0>xe+h*.55+2)break;if(used.has(b))continue;
   const bh=b.y1-b.y0+1,ov=Math.min(y1,b.y1)-Math.max(y0,b.y0)+1;if(ov<bh*.7||bh>h*1.75||Math.abs((b.y1+b.y0)/2-(y0+y1)/2)>h*.45)continue;
   t.push(b);used.add(b);y0=Math.min(y0,b.y0);y1=Math.max(y1,b.y1);xe=Math.max(xe,b.x1)}
  if(t.length<6)continue;
  const h=y1-y0+1,gl=[];for(const b of t){const l=gl[gl.length-1];if(l&&l.x1-b.x0+1>Math.min(b.x1-b.x0+1,l.x1-l.x0+1)*.5){l.x1=Math.max(l.x1,b.x1);l.y0=Math.min(l.y0,b.y0);l.y1=Math.max(l.y1,b.y1)}else gl.push({...b})}
  // glyphs that touch each other: cut at the lightest column
  const split=(b,k)=>{const w=b.x1-b.x0+1,o=[];let p=b.x0;for(let j=1;j<k;j++){const c=b.x0+w*j/k,q=w/k*.35;let best=1e9,bx=Math.round(c);
    for(let x=Math.ceil(c-q);x<=c+q;x++){let s=Math.abs(x-c)*2;for(let y=y0;y<=y1;y++)s+=255-g[y*W+x];if(s<best){best=s;bx=x}}o.push({x0:p,x1:bx-1});p=bx}o.push({x0:p,x1:b.x1});return o};
  let cut=[];for(const b of gl){const w=b.x1-b.x0+1;cut.push(...(w>h*.95?split(b,Math.max(2,Math.round(w/(h*.76)))):[b]))}
  while(cut.length>27&&cut.length<32){let m=0;cut.forEach((c,i)=>{if(c.x1-c.x0>cut[m].x1-cut[m].x0)m=i});cut.splice(m,1,...split(cut[m],2))}
  if(cut.length<8)continue;
  let lo=255,hi=0;for(let y=y0;y<=y1;y++)for(let x=t[0].x0;x<=xe;x++){const v=g[y*W+x];if(v<lo)lo=v;if(v>hi)hi=v}
  // 16 rows x 12 columns, the glyph centred, height common to the whole row
  const cell=h/16,feats=cut.map(b=>{const f=new Float32Array(192),ox=(b.x0+b.x1+1)/2-6*cell;
   for(let r=0;r<16;r++)for(let c=0;c<12;c++){const ya=y0+r*cell,yb=ya+cell,xa=ox+c*cell,xb=xa+cell;let s=0,A=0;
    for(let y=Math.floor(ya);y<yb;y++)for(let x=Math.floor(xa);x<xb;x++){const a=(Math.min(y+1,yb)-Math.max(y,ya))*(Math.min(x+1,xb)-Math.max(x,xa));if(a<=0)continue;A+=a;
     if(x>=b.x0-1&&x<=b.x1+1&&y>=0&&y<H&&x>=0&&x<W)s+=a*(hi-g[y*W+x])/(hi-lo+1)}f[r*12+c]=s/A}return f});
  out.push({x:t[0].x0,y:y0,h,n:cut.length,box:cut,feats})}
 return out}
function ocrGlyph(f,w){const H=24,K=16,h=new Float32Array(H);let p=0;const sc=w.s;
 for(let i=0;i<H;i++){let s=w.b1[i];for(let j=0;j<192;j++)s+=w.a[p++]*sc[0]*f[j];h[i]=s>0?s:0}
 const o=[];p=192*H;let m=-1e9;for(let k=0;k<K;k++){let s=w.b2[k];for(let i=0;i<H;i++)s+=w.a[p++]*sc[1]*h[i];o.push(s);if(s>m)m=s}
 let z=0;for(let k=0;k<K;k++)z+=o[k]=Math.exp(o[k]-m);const r=o.map((v,k)=>[v/z,'0123456789abcdef'[k]]).sort((a,b)=>b[0]-a[0]);return{c:r[0][1],p:r[0][0],alt:r[1][1]}}
// -> {key, alt:[[position,other character],...] most doubtful first, mac} or null
function ocrRead(im,w){
 for(const dark of[false,true]){const T=ocrTokens(im,dark);let keys=T.filter(t=>t.n==32);
  if(!keys.length)for(const a of T)for(const b of T)if(a!==b&&a.n+b.n==32&&b.y>a.y&&b.y-a.y<a.h*3&&Math.abs(a.x-b.x)<a.h*1.5)keys.push({...a,n:32,feats:a.feats.concat(b.feats)});
  let best=null;for(const t of keys){const G=t.feats.map(f=>ocrGlyph(f,w)),q=G.reduce((s,x)=>s+x.p,0)/32;if(q>.6&&(!best||q>best.q))best={t,G,q}}
  if(!best)continue;
  const{t,G}=best,key=G.map(x=>x.c).join(''),alt=G.map((x,i)=>[i,x.alt,x.p]).sort((a,b)=>a[2]-b[2]).slice(0,10).map(x=>[x[0],x[1]]);
  // the MAC address: of the nearby rows of the right length, the one most like hex digits
  let mac='',mq=.8;for(const m of T)if((m.n==12||m.n==17)&&m!==t&&m.y<t.y&&t.y-m.y<t.h*14&&Math.abs(m.x-t.x)<t.h*2){
   const M=m.feats.filter((_,i)=>m.n==12||i%3!=2).map(f=>ocrGlyph(f,w)),q=M.reduce((s,x)=>s+x.p,0)/12;if(q>mq){mq=q;mac=M.map(x=>x.c).join('')}}
  return{key,alt,mac,q:best.q}}
 return null}
