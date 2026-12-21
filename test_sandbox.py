import sqlite3,time
from sandbox_order import probe
class Fake:
    def __init__(self):
        self.info=self
        self.sent=0
        self.state='none'
    def open_orders(self,a):return [1] if self.state=='open' else []
    def user_state(self,a):return {'assetPositions':[]}
    def schedule_cancel(self,t):return {'status':'ok'}
    def l2_snapshot(self,c):return {'levels':[[{'px':'45000'}]],'time':int(time.time()*1000)}
    def order(self,*args,**kw):
        self.sent+=1
        self.state='open'
        self.cid=kw['cloid']
        raise TimeoutError
    def query_order_by_cloid(self,a,c):
        assert c==self.cid
        return {'status':'order','order':{'status':self.state}}
    def cancel_by_cloid(self,c,k):self.state='canceled'
ex=Fake()
db=sqlite3.connect(':memory:')
try: probe(ex,'a',db,str,True)
except TimeoutError:pass
else:raise AssertionError
assert probe(ex,'a',db,str,True)=='canceled' and ex.sent==1
assert probe(ex,'a',db,str)=='flat'
print('lost-ack recovery passed')
