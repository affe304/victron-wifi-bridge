import numpy as np, base64, json, warnings; warnings.filterwarnings('ignore')
from sklearn.neural_network import MLPClassifier
d=np.load('data.npz'); X=d['X'].reshape(-1,192); Y=d['Y'].reshape(-1); Xt=d['Xt']; Yt=d['Yt']
rng=np.random.default_rng(1)
m=MLPClassifier((24,),alpha=3e-4,batch_size=512,max_iter=1,warm_start=True,learning_rate_init=2e-3,random_state=1)
for e in range(45):
    if e==25: m.set_params(learning_rate_init=5e-4)
    m.fit(np.clip(X+rng.normal(0,.04,X.shape),0,1),Y)
(a1,a2),(b1,b2)=m.coefs_,m.intercepts_; s1=np.abs(a1).max()/127; s2=np.abs(a2).max()/127
q1=np.round(a1/s1).astype(np.int8); q2=np.round(a2/s2).astype(np.int8)
P=np.maximum(Xt.reshape(-1,192)@(q1*s1)+b1,0)@(q2*s2)+b2; ok=(P.argmax(1)==Yt.reshape(-1)).reshape(-1,32)
print('glyph acc',ok.mean(),'whole key',ok.all(1).mean(),'roboto',ok[d['rob']].all(1).mean(),'roboto >=18px',ok[d['rob']&(d['small']>=18)].all(1).mean(), ok[d['rob']&(d['small']>=18)].shape)
W='const OCR_NET={a:OcrW("'+base64.b64encode(q1.T.tobytes()+q2.T.tobytes()).decode()+'"),s:[%.7g,%.7g],b1:%s,b2:%s};'%(s1,s2,json.dumps([round(float(x),4) for x in b1]),json.dumps([round(float(x),4) for x in b2]))
open('net.js','w').write(W.replace(' ','') .replace('constOCR','const OCR')); print(len(W),'bytes')
