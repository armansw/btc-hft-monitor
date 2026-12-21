"""Exercise the real SDK with a throwaway account and no HTTP transport."""
from unittest.mock import patch
from eth_account import Account
from hyperliquid.exchange import Exchange
from hyperliquid.utils.constants import TESTNET_API_URL
from hyperliquid.utils.types import Cloid
import time
with patch('requests.sessions.Session.request',side_effect=AssertionError('unexpected network')):
    ex=Exchange(Account.create(),TESTNET_API_URL,meta={'universe':[{'name':'BTC','szDecimals':5}]},
                spot_meta={'tokens':[],'universe':[]})
    calls=[]
    def collect(path,payload):
        assert path=='/exchange' and payload['signature']['r']
        calls.append(payload['action'])
    ex.post=collect
    cid=Cloid.from_str('0x'+'1'*32)
    ex.schedule_cancel(int(time.time()*1000)+45000)
    ex.order('BTC',True,.001,44000,{'limit':{'tif':'Alo'}},cloid=cid)
    ex.cancel_by_cloid('BTC',cid)
    ex.schedule_cancel(None)
    assert [c['type'] for c in calls]==['scheduleCancel','order','cancelByCloid','scheduleCancel']
    assert calls[1]['orders'][0]['c']==cid.to_raw()
    print('offline SDK checks passed')
