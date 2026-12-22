"""A small Hyperliquid look-alike with a matching engine, strict signature checks and fault injection.

Message shapes follow the venue's documented API. It proves our side of the protocol, not the venue's.
"""
import asyncio, json, random, ssl, sys, time
from aiohttp import web
from hyperliquid.utils.signing import recover_agent_or_user_from_l1_action

COINS = {'BTC': (0, 5, 90000.0), 'AAA': (1, 1, 25.0), 'BBB': (2, 0, 0.5), 'CCC': (3, 2, 140.0)}
NAMES = list(COINS)
ms = lambda: int(time.time() * 1000)
f = lambda x: ('%.8f' % x).rstrip('0').rstrip('.')


class Venue:
    def __init__(self, user, agent, faults):
        self.user, self.agent, self.faults = user.lower(), agent.lower(), faults
        self.mid = {c: v[2] for c, v in COINS.items()}
        self.pos = dict.fromkeys(COINS, 0.0)
        self.cash, self.oid, self.tid = 1000.0, 1000, 1
        self.open, self.done, self.fills, self.nonces = {}, {}, [], set()
        self.socks = {}
        self.stats = dict(orders=0, cancels=0, fills=0, drops=0, swallowed=0, bad=[], alo_cross=0, max_open=0)
        self.rng = random.Random(7)

    def tick(self, c):
        px, dec = self.mid[c], COINS[c][1]
        d = max(0, min(5 - len(str(int(px))) if px >= 1 else 5, 6 - dec))
        return 10.0 ** -d, d

    def bbo(self, c):
        t, d = self.tick(c)
        half = max(t, self.mid[c] * 4e-4)
        return round(self.mid[c] - half, d), round(self.mid[c] + half, d)

    async def push(self, channel, data, coin=None):
        for ws, subs in list(self.socks.items()):
            if (channel, coin) in subs and not ws.closed:
                try:
                    await ws.send_json({'channel': channel, 'data': data})
                except ConnectionError:
                    pass

    async def update(self, o, status):
        w = dict(coin=o['coin'], side='B' if o['buy'] else 'A', limitPx=f(o['px']), sz=f(o['sz']), oid=o['oid'],
                 timestamp=ms(), origSz=f(o['orig']), cloid=o['cloid'])
        if status != 'open':
            self.open.pop(o['oid'], None)
        self.done[o['cloid']] = (w, status)
        await self.push('orderUpdates', [dict(order=w, status=status, statusTimestamp=ms())])

    async def fill(self, o, px, sz, taker):
        s = 1 if o['buy'] else -1
        fee = px * sz * (4.5e-4 if taker else 1.5e-4)
        self.pos[o['coin']] = round(self.pos[o['coin']] + s * sz, 8)
        self.cash -= s * sz * px + fee
        o['sz'] = round(o['sz'] - sz, 8)
        self.tid += 1
        self.stats['fills'] += 1
        w = dict(coin=o['coin'], px=f(px), sz=f(sz), side='B' if o['buy'] else 'A', time=ms(), oid=o['oid'], cloid=o['cloid'],
                 crossed=taker, fee=f(fee), tid=self.tid, hash='0x0', startPosition='0', dir='', closedPnl='0', feeToken='USDC')
        self.fills.append(w)
        status = self.update(o, 'filled') if o['sz'] < 1e-9 else None
        # The venue does not promise which of the two channels speaks first.
        if status and self.rng.random() < .5:
            await status
            status = None
        await self.push('userFills', dict(user=self.user, fills=[w]))
        if status:
            await status

    def verify(self, p):
        a = p['action']
        got = recover_agent_or_user_from_l1_action(a, p['signature'], None, p['nonce'], p.get('expiresAfter'), False).lower()
        if got != self.agent:
            self.stats['bad'].append('signature')
            return f'User or API Wallet {got} does not exist.'
        if p['nonce'] in self.nonces or abs(p['nonce'] - ms()) > 60000:
            self.stats['bad'].append('nonce')
            return 'bad nonce'
        self.nonces.add(p['nonce'])

    async def exchange(self, p):
        if err := self.verify(p):
            return dict(status='err', response=err)
        a, out = p['action'], []
        if a['type'] == 'scheduleCancel':
            return dict(status='err', response='Cannot set scheduled cancel time until enough volume traded.')
        if a['type'] == 'order':
            for q in a['orders']:
                self.stats['orders'] += 1
                c, px, sz = NAMES[q['a']], float(q['p']), float(q['s'])
                t, d = self.tick(c)
                bid, ask = self.bbo(c)
                if abs(round(px, d) - px) > 1e-9 or abs(round(sz, COINS[c][1]) - sz) > 1e-9 or (px * sz < 10 and not q['r']):
                    self.stats['bad'].append(('tick/lot/min', q))
                    out.append(dict(error='invalid'))
                    continue
                self.oid += 1
                o = dict(coin=c, buy=q['b'], px=px, sz=sz, orig=sz, oid=self.oid, cloid=q['c'])
                cross = px >= ask if q['b'] else px <= bid
                if q['t']['limit']['tif'] == 'Alo':
                    if cross:
                        self.stats['alo_cross'] += 1
                        out.append(dict(error='Post only order would have immediately matched'))
                        self.done[q['c']] = (dict(sz=f(sz)), 'badAloPxRejected')
                        continue
                    self.open[self.oid] = o
                    self.stats['max_open'] = max(self.stats['max_open'], len(self.open))
                    out.append(dict(resting=dict(oid=self.oid, cloid=q['c'])))
                    await self.update(o, 'open')
                elif not cross:
                    out.append(dict(error='could not immediately match'))
                else:
                    if q['r']:
                        sz = min(sz, abs(self.pos[c]))
                        o['sz'] = o['orig'] = sz
                    await self.fill(o, ask if q['b'] else bid, sz, True)
                    out.append(dict(filled=dict(totalSz=f(sz), avgPx=f(ask), oid=self.oid, cloid=q['c'])))
        else:
            for q in a['cancels']:
                self.stats['cancels'] += 1
                o = next((o for o in self.open.values() if o['oid'] == q.get('o') or o['cloid'] == q.get('cloid')), None)
                if o:
                    await self.update(o, 'canceled')
                out.append('success' if o else dict(error='Order was never placed, already canceled, or filled.'))
        return dict(status='ok', response=dict(type='order' if a['type'] == 'order' else 'cancel', data=dict(statuses=out)))

    async def info(self, q):
        t = q['type']
        universe = [dict(name=c, szDecimals=v[1], maxLeverage=10) for c, v in COINS.items()]
        ctx = [dict(dayNtlVlm='9000000', funding='0.00001', oraclePx=f(self.mid[c]), markPx=f(self.mid[c])) for c in COINS]
        value = self.cash + sum(self.pos[c] * self.mid[c] for c in COINS)
        if t == 'meta': return dict(universe=universe)
        if t == 'metaAndAssetCtxs': return [dict(universe=universe), ctx]
        if t == 'allMids': return {c: f(m) for c, m in self.mid.items()}
        if t == 'exchangeStatus': return dict(time=ms(), specialStatuses=None)
        if t == 'userRateLimit': return dict(cumVlm='0', nRequestsUsed=self.stats['orders'], nRequestsCap=10000, nRequestsSurplus=0)
        if t == 'openOrders': return [dict(coin=o['coin'], oid=o['oid'], sz=f(o['sz']), cloid=o['cloid']) for o in self.open.values()]
        if t == 'orderStatus':
            if q['oid'] not in self.done: return dict(status='unknownOid')
            w, s = self.done[q['oid']]
            return dict(status='order', order=dict(order=w, status=s, statusTimestamp=ms()))
        if t == 'clearinghouseState':
            return dict(marginSummary=dict(accountValue=f(value)), assetPositions=[
                dict(type='oneWay', position=dict(coin=c, szi=f(p))) for c, p in self.pos.items() if p])
        raise web.HTTPBadRequest()

    async def ws(self, req):
        ws = web.WebSocketResponse()
        await ws.prepare(req)
        self.socks[ws] = set()
        async for m in ws:
            d = json.loads(m.data)
            if d['method'] == 'ping':
                await ws.send_json(dict(channel='pong'))
            elif d['method'] == 'subscribe':
                s = d['subscription']
                if s['type'] == 'l2Book' and s.get('fast') is not True:
                    self.stats['bad'].append('slow book')
                self.socks[ws].add((s['type'], s.get('coin')))
                if s['type'] == 'userFills':
                    await ws.send_json(dict(channel='userFills', data=dict(isSnapshot=True, user=self.user, fills=self.fills[-2000:])))
            else:
                r = await self.exchange(d['request']['payload'])
                if self.faults and self.rng.random() < .05:
                    self.stats['swallowed'] += 1
                    continue
                await ws.send_json(dict(channel='post', data=dict(id=d['id'], response=dict(type='action', payload=r))))
        self.socks.pop(ws, None)
        return ws

    async def market(self):
        n = 0
        while True:
            await asyncio.sleep(.05)
            n += 1
            for c in COINS:
                self.mid[c] *= 1 + self.rng.gauss(0, 4e-5)
                bid, ask = self.bbo(c)
                for o in list(self.open.values()):  # the market walked into a resting order
                    if o['coin'] == c and (ask <= o['px'] if o['buy'] else bid >= o['px']):
                        await self.fill(o, o['px'], o['sz'], False)
                if self.rng.random() < .15:
                    buy = self.rng.random() < .5
                    hit = [o for o in self.open.values() if o['coin'] == c and o['buy'] != buy
                           and (o['px'] >= bid if o['buy'] else o['px'] <= ask)]
                    px, sz = (ask if buy else bid), 20 / self.mid[c]
                    if hit:
                        o = (min if buy else max)(hit, key=lambda o: o['px'])
                        dec = COINS[c][1]
                        q = o['sz'] if self.rng.random() < .6 else max(10.0 ** -dec, round(o['sz'] / 2, dec))
                        px, sz = o['px'], q
                        await self.fill(o, px, min(q, o['sz']), False)
                    await self.push('trades', [dict(coin=c, side='B' if buy else 'A', px=f(px), sz=f(sz), time=ms(), tid=self.tid, hash='')], c)
                side = lambda buy, p, s: [dict(px=f(round(p + s * i * self.tick(c)[0], 6)), sz=f(100 / self.mid[c] + 1), n=1) for i in range(5)]
                if n % 5 == 0:
                    await self.push('l2Book', dict(coin=c, time=ms(), levels=[side(1, bid, -1), side(0, ask, 1)]), c)
                else:
                    await self.push('bbo', dict(coin=c, time=ms(), bbo=[side(1, bid, -1)[0], side(0, ask, 1)[0]]), c)
                if n % 40 == 0:
                    await self.push('activeAssetCtx', dict(coin=c, ctx=dict(funding='0.00001', oraclePx=f(self.mid[c]), markPx=f(self.mid[c]))), c)
            if self.faults and n % 120 == 60:
                self.stats['drops'] += 1
                for ws in list(self.socks):  # cut the wire without a goodbye
                    if ws._req and ws._req.transport:
                        ws._req.transport.abort()


async def main(port, cert, key, user, agent, faults):
    v = Venue(user, agent, faults == '1')
    app = web.Application()

    async def post(req):
        d = await req.json()
        return web.json_response(await (v.info(d) if req.path == '/info' else v.exchange(d)))

    async def debug(req):
        return web.json_response(dict(v.stats, pos=v.pos, open=len(v.open), cash=v.cash))
    app.add_routes([web.post('/info', post), web.post('/exchange', post), web.get('/ws', v.ws), web.get('/debug', debug)])
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    run = web.AppRunner(app)
    await run.setup()
    await web.TCPSite(run, 'localhost', int(port), ssl_context=ctx).start()
    await v.market()

if __name__ == '__main__':
    asyncio.run(main(*sys.argv[1:]))
