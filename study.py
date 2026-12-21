"""Fit only on prior sessions. No tuning or refitting on the test session."""
import subprocess
import io
import numpy as np

def session(path):
    with open(path,'rb') as src:
        raw=subprocess.run(['./features'],stdin=src,capture_output=True,check=True).stdout
    if not raw: raise ValueError('no forecasts')
    rows=np.loadtxt(io.BytesIO(raw),ndmin=2)
    data=np.loadtxt(path,ndmin=2)
    h=data[data[:,1]==2]
    return rows,h

def forward(h,t):
    index=np.searchsorted(h[:,0],t)
    q=h[index.clip(max=len(h)-1)]
    return q,(index<len(h)) & (q[:,0]-t<=100000)

def labeled(rows,h):
    q,ok=forward(h,rows[:,0]+250000)
    y=10000*((q[:,2]+q[:,3])*.5/rows[:,1]-1)
    return rows[ok],y[ok]

def train():
    old=[labeled(*session(p)) for p in ['sample.txt','native.txt']]
    x=np.vstack([r[:,3:] for r,y in old])
    y=np.concatenate([y for r,y in old])
    # Ridge shrinkage toward no change. No intercept or test normalization.
    return np.linalg.solve(x.T@x+10*np.eye(x.shape[1]),x.T@y),len(y)

def main():
    beta,n=train()
    rows,h=session('holdout.txt')
    r,y=labeled(rows,h)
    if len(y)==0: raise ValueError('no test labels')
    print('train',n,'test decisions',len(rows),'labeled',len(y))
    print('coefficients',beta)
    for name,p in [('mid',np.zeros(len(r))),('v2',10000*(r[:,2]/r[:,1]-1)),('flow',r[:,3:]@beta)]:
        print(name,'MAE bp %.6f RMSE bp %.6f'%(np.mean(abs(y-p)),np.mean((y-p)**2)**.5))
    p=rows[:,3:]@beta
    print('peak absolute forecast bp %.6f'%abs(p).max())
    for ms in (5,25,100):
        a,ok=forward(h,rows[:,0]+ms*1000)
        b,ok2=forward(h,rows[:,0]+250000+ms*1000)
        buy=p>0
        entry=np.where(buy,a[:,3],a[:,2])
        exit_px=np.where(buy,b[:,2],b[:,3])
        size=np.minimum(np.where(buy,a[:,5],a[:,4]),np.where(buy,b[:,4],b[:,5]))
        ok &= ok2 & (size>=.001) & (p!=0)
        gross=np.sign(p)*(exit_px-entry)/entry*10000
        print('latency_ms',ms,'priced',int(ok.sum()))
        for fee in (4.5,5.0):
            net=gross-fee*(1+exit_px/entry)
            signal=abs(p)>2*fee
            print('fee_bp',fee,'forced_mean_net_bp',round(float(net[ok].mean()),5) if ok.any() else 'NA',
                  'above_fee',int(signal.sum()),'priced_above_fee',int((signal&ok).sum()))
if __name__=='__main__': main()
