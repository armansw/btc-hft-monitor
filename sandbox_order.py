"""One post-only TESTNET lifecycle probe on an isolated empty account."""
import fcntl, os, sqlite3, sys, time, uuid
from decimal import Decimal
from pathlib import Path

def verify(ok,why):
    if not ok: raise RuntimeError(why)

def flat(info,addr):
    verify(not info.open_orders(addr),'orders remain')
    verify(not info.user_state(addr)['assetPositions'],'position requires inspection')

def probe(ex,addr,db,cloid,submit=False):
    info=ex.info
    db.execute('CREATE TABLE IF NOT EXISTS intent(owner TEXT, id TEXT PRIMARY KEY, done INTEGER)')
    prior=db.execute('SELECT owner,id FROM intent WHERE done=0').fetchall()
    verify(len(prior)<=1,'ambiguous intents')
    if prior:
        owner,key=prior[0]
        verify(owner==addr,'different account')
        cid=cloid(key)
    elif not submit:
        flat(info,addr)
        return 'flat'
    else:
        flat(info,addr)
        snap=info.l2_snapshot('BTC')
        now=int(time.time()*1000)
        verify(abs(now-snap['time'])<3000,'stale book')
        bid=Decimal(snap['levels'][0][0]['px'])
        px=int(bid*Decimal('0.99'))
        verify(10000<=px<100000,'outside test range')
        key='0x'+uuid.uuid4().hex
        cid=cloid(key)
        verify(not Path('STOP').exists(),'STOP')
        verify(ex.schedule_cancel(now+45000)['status']=='ok','dead man switch failed')
        db.execute('INSERT INTO intent VALUES(?,?,0)',(addr,key))
        db.commit()
        verify(not Path('STOP').exists(),'STOP')
        # A transport exception leaves an unresolved record. Do not resend.
        ex.order('BTC',True,.001,px,{'limit':{'tif':'Alo'}},cloid=cid)
    def status():
        reply=info.query_order_by_cloid(addr,cid)
        verify(reply['status']=='order','unknown order, keep locked')
        return reply['order']['status']
    state=status()
    if state=='open':
        ex.cancel_by_cloid('BTC',cid)
        state=status()
    verify(state in ('canceled','scheduledCancel','rejected'),'inspect order: '+state)
    flat(info,addr)
    verify(ex.schedule_cancel(None)['status']=='ok','timer not disarmed')
    db.execute('UPDATE intent SET done=1 WHERE id=?',(key,))
    db.commit()
    return state

def main():
    from eth_account import Account
    from hyperliquid.exchange import Exchange
    from hyperliquid.utils.types import Cloid
    from hyperliquid.utils.constants import TESTNET_API_URL
    verify(sys.argv[1:] in (['recover'],['probe']),'expected recover or probe')
    os.umask(0o077)
    with open('testnet.lock','a') as lock:
        fcntl.flock(lock,fcntl.LOCK_EX|fcntl.LOCK_NB)
        account=os.environ['HL_TESTNET_ADDRESS']
        wallet=Account.from_key(os.environ['HL_TESTNET_AGENT_KEY'])
        ex=Exchange(wallet,TESTNET_API_URL,account_address=account,timeout=5)
        with sqlite3.connect('testnet.sqlite') as db:
            print(probe(ex,account,db,Cloid.from_str,sys.argv[1]=='probe'))
if __name__=='__main__': main()
