"""Regenerate signing vectors with the official SDK: pip install hyperliquid-python-sdk==0.24.1"""
import json, pathlib
from eth_account import Account
from hyperliquid.utils.signing import sign_l1_action, float_to_wire
key = '0x' + '0123456789abcdef' * 4
w = Account.from_key(key)
actions = [
    {'type': 'cancelByCloid', 'cancels': [{'asset': i, 'cloid': '0x%032x' % i} for i in (0, 127, 128, 300, 70000)]},
    {'type': 'scheduleCancel', 'time': 1700000000123},
    {'type': 'cancel', 'cancels': [{'a': 5, 'o': 123456789012}]},
] + [{'type': 'order', 'orders': [{'a': i, 'b': i % 2 == 0, 'p': '0.0%d' % (i + 1), 's': str(i + 10), 'r': i % 3 == 0,
      't': {'limit': {'tif': 'Alo' if i % 2 else 'Ioc'}}, 'c': '0x%032x' % (i * 977)} for i in range(n)], 'grouping': 'na'} for n in (1, 15, 16, 40)]
sigs = [dict(action=a, nonce=1700000000000 + i * 7919, expires=e, mainnet=m,
             sig=sign_l1_action(w, a, None, 1700000000000 + i * 7919, e, m))
        for i, a in enumerate(actions * 2) for e in (None, 1700000004000 + i) for m in (True, False)]
wires = [[x, float_to_wire(x)] for x in (1, .1, 100, 1200.5, .00012345, 93211, 1e-5, .30000000000000004, 10)]
pathlib.Path(__file__).with_name('vectors.json').write_text(json.dumps(dict(key=key, sigs=sigs, wires=wires)))
