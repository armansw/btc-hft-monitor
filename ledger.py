"""Reconcile completed maker simulations against an independent decimal ledger."""
from decimal import Decimal as D
from pathlib import Path
import sys, subprocess, sqlite3, hashlib, json

def require(ok):
    if not ok:
        raise ValueError('order or accounting mismatch')

def verify(data,events,summary):
    orders={}
    canceled={}
    last=quotes=hedges=fills=0
    perp=spot=cash=fees=peak=D(0)
    pending=None
    longest=0
    for row in events.decode().splitlines():
        t,op,key,q,px=row.split()
        t,key,q,px=int(t),int(key),D(q),D(px)
        require(t>=last and px>0 and q.is_finite())
        last=t
        if op=='NEW':
            quotes+=1
            require(key==quotes and abs(q)==D('.001') and pending is None)
            require(all(o[0]*q<0 for o in orders.values()))
            orders[key]=(q,px,t)
        elif op=='HEDGE':
            hedges+=1
            require(key==hedges and pending is not None and 10000<=t-pending<=510000)
            longest=max(longest,t-pending)
            require(abs(perp+spot+q)<D('1e-12'))
            pending=None
            spot+=q
        else:
            left,limit,start=orders[key]
            require(limit==px)
            if op=='CANCEL':
                require(key not in canceled and not q)
                canceled[key]=t
            elif op=='CANCELED':
                require(t>=canceled.pop(key)+10000 and abs(abs(left)-q)<D('1e-12'))
                del orders[key]
            else:
                require(op=='FILL' and t>=start+10000 and q*left>0 and abs(q)<=abs(left)+D('1e-12'))
                require(key not in canceled or t<canceled[key]+10000)
                fills+=1
                perp+=q
                if pending is None: pending=t
                if abs(left-q)<D('1e-12'):
                    del orders[key]
                    canceled.pop(key,None)
                else:
                    orders[key]=(left-q,limit,start)
        if op in ('HEDGE','FILL'):
            fee=abs(q)*px*D('.001' if op=='HEDGE' else '.00015')
            cash-=q*px+fee
            fees+=fee
        peak=max(peak,abs(perp+spot))
        for direction in (-1,1):
            worst=perp+sum(o[0] for o in orders.values() if o[0]*direction>0)
            require(abs(worst)<=D('.003000000001'))
    for line in data.decode().splitlines():
        x=line.split()
        if x[1]=='B': b=[D(x[2]),D(x[3])]
        if x[1]=='L': h=[D(x[4]),D(x[5+2*int(x[3])])]
    equity=cash+(perp-abs(perp)*D('.00045'))*h[perp<0]+(spot-abs(spot)*D('.001'))*b[spot<0]
    totals=dict(v.split('=') for v in summary.decode().split())
    for field,value in dict(position=perp,spot=spot,net=perp+spot,equity=equity,
                            fills=fills,hedges=hedges,quotes=quotes,pending=int(pending is not None)).items():
        require(abs(D(totals[field])-value)<D('1e-8'))
    return dict(equity_usd=equity,paid_fees_usd=fees,perp_btc=perp,spot_btc=spot,
                peak_unhedged_btc=peak,max_hedge_us=longest,open_orders=orders,
                cancel_pending=canceled,flat=not (orders or perp or spot or pending))

def archive(path,db,stress):
    data=Path(path).read_bytes()
    key=hashlib.sha256(data).hexdigest()
    run=subprocess.run(['./maker','--journal']+(['--stress'] if stress else []),
                       input=data,capture_output=True,check=True)
    result=json.dumps(verify(data,run.stderr,run.stdout),default=str,sort_keys=True)
    with sqlite3.connect(db) as c:
        c.execute('CREATE TABLE IF NOT EXISTS maker(hash TEXT,stress INTEGER,events BLOB,summary BLOB,report TEXT,PRIMARY KEY(hash,stress))')
        c.execute('INSERT OR IGNORE INTO maker VALUES(?,?,?,?,?)',(key,stress,run.stderr,run.stdout,result))
        require(c.execute('SELECT events,summary,report FROM maker WHERE hash=? AND stress=?',
                          (key,stress)).fetchone()==(run.stderr,run.stdout,result))
    return result

if __name__=='__main__':
    for mode in (False,True):
        print('stress' if mode else 'default',archive(sys.argv[1],sys.argv[2],mode))
