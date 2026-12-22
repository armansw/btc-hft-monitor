"""A small Binance USD-M futures look-alike: matching engine, HMAC checks, price/lot filters and fault injection.

Message shapes follow the public SDK's types and payloads seen on the futures testnet. It proves our side
of the protocol, not the venue's.
"""
import asyncio, hashlib, hmac, json, random, ssl, sys, time, urllib.parse
from aiohttp import web

COINS = {'BTCUSDT': (.1, .001, 90000.0), 'AAAUSDT': (.001, .1, 25.0), 'BBBUSDT': (.0001, 1, .5), 'CCCUSDT': (.01, .01, 140.0)}
ms = lambda: int(time.time() * 1000)
f = lambda x: ('%.8f' % x).rstrip('0').rstrip('.') or '0'
snap = lambda x, g: round(round(x / g) * g, 8)


class Refuse(Exception):
    pass


class Venue:
    def __init__(self, key, secret, faults):
        self.key, self.secret, self.faults = key, secret, faults
        self.mid = {c: v[2] for c, v in COINS.items()}
        self.pos = dict.fromkeys(COINS, 0.0)
        self.cash, self.oid = 1000.0, 1000
        self.orders, self.subs, self.users, self.listen = {}, {}, set(), set()
        self.stats = dict(orders=0, cancels=0, fills=0, drops=0, swallowed=0, bad=[], alo_cross=0, max_open=0, countdown=0)
        self.rng = random.Random(7)

    def live(self, sym=None):
        return [o for o in self.orders.values() if o['X'] in ('NEW', 'PARTIALLY_FILLED') and sym in (None, o['s'])]

    def bbo(self, c):
        t = COINS[c][0]
        half = max(t, self.mid[c] * 4e-4)
        return snap(self.mid[c] - half, t), snap(self.mid[c] + half, t)

    def check(self, p, raw):
        """raw: the exact string that was signed."""
        if not hmac.compare_digest(hmac.new(self.secret.encode(), raw.encode(), hashlib.sha256).hexdigest(), p.get('signature', '')):
            self.stats['bad'].append('signature')
            raise Refuse(-1022, 'Signature for this request is not valid.')
        if not -1000 < ms() - int(p['timestamp']) < int(p['recvWindow']):
            self.stats['bad'].append('timestamp')
            raise Refuse(-1021, 'Timestamp outside of recvWindow.')

    async def event(self, o, x, px=0., q=0., fee=0.):
        d = dict(e='ORDER_TRADE_UPDATE', E=ms(), T=ms(), o=dict(
            s=o['s'], c=o['c'], S='BUY' if o['buy'] else 'SELL', o='LIMIT', f=o['tif'], q=f(o['q']), p=f(o['p']), ap=f(o['usd'] / o['z'] if o['z'] else 0),
            x=x, X=o['X'], i=o['i'], l=f(q), z=f(o['z']), L=f(px), T=ms(), t=0, m=o['tif'] == 'GTX', **(dict(N='USDT', n=f(fee)) if q else {})))
        for w in list(self.users):
            if not w.closed:
                try:
                    await w.send_json(d)
                except ConnectionError:
                    pass

    async def fill(self, o, px, q, taker):
        s = 1 if o['buy'] else -1
        fee = px * q * (5e-4 if taker else 2e-4)
        self.pos[o['s']] = round(self.pos[o['s']] + s * q, 8)
        self.cash -= s * q * px + fee
        o['z'] = round(o['z'] + q, 8)
        o['usd'] += q * px
        o['X'] = 'FILLED' if o['q'] - o['z'] < 1e-9 else 'PARTIALLY_FILLED'
        self.stats['fills'] += 1
        await self.event(o, 'TRADE', px, q, fee)

    async def place(self, p):
        self.stats['orders'] += 1
        c, buy = p['symbol'], p['side'] == 'BUY'
        tick, lot, _ = COINS[c]
        bid, ask = self.bbo(c)
        q, reduce = float(p['quantity']), str(p.get('reduceOnly')).lower() == 'true'
        tif = p.get('timeInForce', 'IOC')
        px = float(p.get('price', ask * 2 if buy else tick))
        if abs(snap(px, tick) - px) > 1e-9 or abs(snap(q, lot) - q) > 1e-9 or (px * q < 5 and not reduce) or p['newClientOrderId'] in self.orders:
            self.stats['bad'].append(('filter', {k: v for k, v in p.items() if k != 'signature'}))
            raise Refuse(-1111, 'Precision is over the maximum defined for this asset.')
        cross = px >= ask if buy else px <= bid
        if tif == 'GTX' and cross:
            self.stats['alo_cross'] += 1
            raise Refuse(-5022, 'Due to the order could not be executed as maker, the Post Only order will be rejected.')
        if reduce:
            if self.pos[c] * (1 if buy else -1) >= 0:
                raise Refuse(-2022, 'ReduceOnly Order is rejected.')
            q = min(q, abs(self.pos[c]))
        self.oid += 1
        o = dict(s=c, c=p['newClientOrderId'], buy=buy, p=px, q=q, z=0., usd=0., i=self.oid, X='NEW', tif=tif)
        self.orders[o['c']] = o
        self.stats['max_open'] = max(self.stats['max_open'], len(self.live()))
        await self.event(o, 'NEW')
        if tif == 'IOC':
            if cross:
                await self.fill(o, ask if buy else bid, q, True)
            else:
                o['X'] = 'EXPIRED'
                await self.event(o, 'EXPIRED')
        return self.view(o)

    async def cancel(self, p):
        self.stats['cancels'] += 1
        o = self.orders.get(p['origClientOrderId'])
        if o not in self.live():
            raise Refuse(-2011, 'Unknown order sent.')
        o['X'] = 'CANCELED'
        await self.event(o, 'CANCELED')
        return self.view(o)

    def view(self, o):
        return dict(symbol=o['s'], clientOrderId=o['c'], orderId=o['i'], status=o['X'], executedQty=f(o['z']), origQty=f(o['q']),
                    avgPrice=f(o['usd'] / o['z'] if o['z'] else 0), price=f(o['p']))

    async def rest(self, req):
        path, p = req.path, dict(req.query)
        if path == '/fapi/v1/time': return dict(serverTime=ms())
        if path == '/fapi/v1/ticker/24hr': return [dict(symbol=c, quoteVolume='9000000', lastPrice=str(COINS[c][2])) for c in COINS]
        if path == '/fapi/v1/exchangeInfo':
            return dict(symbols=[dict(symbol=c, status='TRADING', contractType='PERPETUAL', marginAsset='USDT', filters=[
                dict(filterType='PRICE_FILTER', tickSize=f(t)), dict(filterType='LOT_SIZE', stepSize=f(l)),
                dict(filterType='MIN_NOTIONAL', notional='5')]) for c, (t, l, _) in COINS.items()])
        if req.headers.get('X-MBX-APIKEY') != self.key:
            raise Refuse(-2015, 'Invalid API-key, IP, or permissions for action.')
        if path == '/fapi/v1/listenKey':
            if req.method == 'POST':
                self.listen.add('lk%d' % len(self.listen))
                return dict(listenKey='lk%d' % (len(self.listen) - 1))
            return {}
        self.check(p, req.query_string.rsplit('&signature=', 1)[0])
        if path == '/fapi/v1/positionSide/dual': return dict(dualSidePosition=False)
        if path == '/fapi/v1/openOrders': return [self.view(o) for o in self.live()]
        if path == '/fapi/v1/allOpenOrders':
            for o in self.live(p['symbol']):
                o['X'] = 'CANCELED'
                await self.event(o, 'CANCELED')
            return dict(code=200, msg='ok')
        if path == '/fapi/v1/countdownCancelAll':
            self.stats['countdown'] += 1
            return dict(symbol=p['symbol'], countdownTime=p['countdownTime'])
        if path == '/fapi/v2/account':
            return dict(totalMarginBalance=f(self.cash + sum(self.pos[c] * self.mid[c] for c in COINS)),
                        positions=[dict(symbol=c, positionAmt=f(q)) for c, q in self.pos.items()])
        if path == '/fapi/v1/order':
            if req.method == 'POST': return await self.place(p)
            if p['origClientOrderId'] not in self.orders: raise Refuse(-2013, 'Order does not exist.')
            return self.view(self.orders[p['origClientOrderId']])
        raise web.HTTPNotFound()

    async def handle(self, req):
        try:
            return web.json_response(await self.rest(req))
        except Refuse as e:
            return web.json_response(dict(code=e.args[0], msg=e.args[1]), status=400)

    async def api(self, req):  # order entry
        w = web.WebSocketResponse()
        await w.prepare(req)
        self.subs[w] = set()
        async for m in w:
            d = json.loads(m.data)
            p = d['params']
            try:
                raw = '&'.join(f'{k}={v}' for k, v in sorted(p.items()) if k != 'signature')
                self.check(p, raw)
                if p['apiKey'] != self.key: raise Refuse(-2015, 'Invalid API-key.')
                out = dict(id=d['id'], status=200, result=await (self.place if d['method'] == 'order.place' else self.cancel)(p))
            except Refuse as e:
                out = dict(id=d['id'], status=400, error=dict(code=e.args[0], msg=e.args[1]))
            if self.faults and self.rng.random() < .05:
                self.stats['swallowed'] += 1
                continue
            await w.send_json(out)
        self.subs.pop(w, None)
        return w

    async def public(self, req):
        w = web.WebSocketResponse()
        await w.prepare(req)
        self.subs[w] = set(urllib.parse.unquote(req.query['streams']).split('/'))
        want = {'/public/stream': ('bookTicker', 'depth5@100ms'), '/market/stream': ('aggTrade', 'markPrice@1s')}[req.path]
        if any(s.split('@', 1)[1] not in want for s in self.subs[w]):
            self.stats['bad'].append('stream on the wrong endpoint')
        async for _ in w: pass
        self.subs.pop(w, None)
        return w

    async def private(self, req):
        if req.match_info['key'] not in self.listen: raise web.HTTPForbidden()
        w = web.WebSocketResponse()
        await w.prepare(req)
        self.users.add(w)
        async for _ in w: pass
        self.users.discard(w)
        return w

    async def push(self, c, kind, data):
        name = c.lower() + '@' + kind
        for w, s in list(self.subs.items()):
            if name in s and not w.closed:
                try:
                    await w.send_json(dict(stream=name, data=dict(data, s=c, E=ms(), T=data.get('T', ms()))))
                except ConnectionError:
                    pass

    async def market(self):
        n = 0
        while True:
            await asyncio.sleep(.05)
            n += 1
            for c, (tick, lot, _) in COINS.items():
                self.mid[c] *= 1 + self.rng.gauss(0, 4e-5)
                bid, ask = self.bbo(c)
                for o in self.live(c):  # the market walked into a resting order
                    if ask <= o['p'] if o['buy'] else bid >= o['p']:
                        await self.fill(o, o['p'], round(o['q'] - o['z'], 8), False)
                if self.rng.random() < .15:
                    buy = self.rng.random() < .5
                    px, q = (ask if buy else bid), snap(20 / self.mid[c], lot)
                    hit = [o for o in self.live(c) if o['buy'] != buy and (o['p'] >= bid if o['buy'] else o['p'] <= ask)]
                    if hit:
                        o = (min if buy else max)(hit, key=lambda o: o['p'])
                        left = round(o['q'] - o['z'], 8)
                        px, q = o['p'], left if self.rng.random() < .6 else max(lot, snap(left / 2, lot))
                        await self.fill(o, px, min(q, left), False)
                    await self.push(c, 'aggTrade', dict(e='aggTrade', p=f(px), q=f(q), m=not buy))
                side = lambda p, s: [[f(snap(p + s * i * tick, tick)), f(100 / self.mid[c] + 1)] for i in range(5)]
                await self.push(c, 'bookTicker', dict(e='bookTicker', b=f(bid), B=side(bid, -1)[0][1], a=f(ask), A=side(ask, 1)[0][1]))
                if n % 2 == 0: await self.push(c, 'depth5@100ms', dict(e='depthUpdate', b=side(bid, -1), a=side(ask, 1)))
                if n % 20 == 0: await self.push(c, 'markPrice@1s', dict(e='markPriceUpdate', p=f(self.mid[c]), i=f(self.mid[c]), r='0.0001', T=ms() + 3600000))
            if self.faults and n % 120 == 60:
                self.stats['drops'] += 1
                for w in [*self.subs, *self.users]:  # cut the wire without a goodbye
                    if w._req and w._req.transport:
                        w._req.transport.abort()


async def main(port, cert, key, api_key, secret, faults):
    v = Venue(api_key, secret, faults == '1')
    app = web.Application()

    async def debug(req):
        return web.json_response(dict(v.stats, pos=v.pos, open=len(v.live()), cash=v.cash))

    async def foreign(req):  # a second client trades the same account
        p = dict(symbol='AAAUSDT', side='BUY', type='LIMIT', timeInForce='GTX', price='20', quantity='1', newClientOrderId='web_1')
        return web.json_response(await v.place(p))
    app.add_routes([web.get('/debug', debug), web.get('/foreign', foreign), web.get('/ws-fapi/v1', v.api), web.get('/public/stream', v.public),
                    web.get('/market/stream', v.public), web.get('/private/ws/{key}', v.private), web.route('*', '/fapi/{x:.*}', v.handle)])
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    ctx.load_cert_chain(cert, key)
    run = web.AppRunner(app)
    await run.setup()
    await web.TCPSite(run, 'localhost', int(port), ssl_context=ctx).start()
    await v.market()

if __name__ == '__main__':
    asyncio.run(main(*sys.argv[1:]))
