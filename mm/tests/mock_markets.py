"""Public data of Hyperliquid, Binance and Bybit from one server, with faults, and the truth to compare a recording with.

Bybit message shapes were copied from the live stream on 22 December 2026. Its REST shapes follow the public documentation.
usage: mock_markets.py PORT CERT KEY
"""
import asyncio, json, random, ssl, sys, time
from aiohttp import web
R = random.Random(3)
ms = lambda: int(time.time() * 1000)
# coin: true price of one coin, then ticker and multiplier per venue
COINS = {'BTC': (50000., {'h': ('BTC', 1), 'n': ('BTCUSDT', 1), 'y': ('BTCUSDT', 1)}),
         'SHIB': (.02, {'h': ('kSHIB', 1000), 'n': ('1000SHIBUSDT', 1000), 'y': ('SHIB1000USDT', 1000)}),
         'TWIN': (5., {'h': ('TWIN', 1), 'n': ('TWINUSDT', 1)}),             # Bybit lists another coin under this name
         'ONLY': (3., {'n': ('ONLYUSDT', 1)}),                              # one venue: useless for comparison
         'GONE': (7., {'h': ('GONE', 1), 'n': ('GONEUSDT', 1), 'y': ('GONEUSDT', 1)})}  # Bybit refuses the subscription
price = {c: v[0] for c, v in COINS.items()}
subs = {'h': set(), 'n': set(), 'y': set()}
truth, stats = {}, dict(skipped=0, resnapshots=0, dropped=0)
books, uid = {}, {}
g = lambda x: '%.15g' % x


def px(v, c):
    return price[c] * COINS[c][1][v][1]


def ladder(v, c, n):
    m = px(v, c)
    return [[round(m * (1 - 1e-4 * (i + 1)), 8), R.randint(1, 9)] for i in range(n)], [[round(m * (1 + 1e-4 * (i + 1)), 8), R.randint(1, 9)] for i in range(n)]


async def rest(q):
    p = q.path
    if p == '/info':
        l = [(c, v[1]['h'][0]) for c, v in COINS.items() if 'h' in v[1]]
        return web.json_response([dict(universe=[dict(name=n, szDecimals=2) for _, n in l]),
                                  [dict(dayNtlVlm='1000000', markPx=g(px('h', c))) for c, _ in l]])
    if p == '/fapi/v1/ticker/24hr':
        return web.json_response([dict(symbol=v[1]['n'][0], quoteVolume='9000000', lastPrice=g(px('n', c))) for c, v in COINS.items()])
    if p == '/fapi/v1/exchangeInfo':
        return web.json_response(dict(symbols=[dict(symbol=v[1]['n'][0], status='TRADING', contractType='PERPETUAL', marginAsset='USDT', filters=[
            dict(filterType='PRICE_FILTER', tickSize='0.0001'), dict(filterType='LOT_SIZE', stepSize='1'), dict(filterType='MIN_NOTIONAL', notional='5')]) for v in COINS.values()]))
    names = [(v[1]['y'][0], px('y', c)) for c, v in COINS.items() if 'y' in v[1]] + [('TWINUSDT', 999.)]
    if p == '/v5/market/tickers':
        return web.json_response(dict(retCode=0, result=dict(list=[dict(symbol=n, turnover24h='5000000', lastPrice=g(x)) for n, x in names])))
    if p == '/v5/market/instruments-info':  # two pages
        half = names[:2] if 'cursor' not in q.query else names[2:]
        return web.json_response(dict(retCode=0, result=dict(nextPageCursor='' if 'cursor' in q.query else 'x', list=[
            dict(symbol=n, status='Trading', contractType='LinearPerpetual', settleCoin='USDT', priceFilter=dict(tickSize='0.0001'),
                 lotSizeFilter=dict(qtyStep='1', minNotionalValue='5')) for n, _ in half])))
    if p == '/debug':
        return web.json_response(dict(stats, truth=truth))
    if p == '/drop':  # throw everyone out
        for s in subs.values():
            for w in list(s): stats['dropped'] += 1; w._req.transport.abort()
        return web.json_response({})
    raise web.HTTPNotFound()


def snapshot(n):
    b, a = books[n]
    uid[n] += 1
    truth[n].append([ms(), sorted(b.items(), reverse=True)[:5], sorted(a.items())[:5]])
    return dict(topic='orderbook.50.' + n, type='snapshot', ts=ms(), cts=truth[n][-1][0], data=dict(s=n, b=[[g(p), g(s)] for p, s in b.items()], a=[[g(p), g(s)] for p, s in a.items()], u=uid[n], seq=1))


async def ws(q):
    kind = {'/ws': 'h', '/public/stream': 'n', '/market/stream': 'n', '/v5/public/linear': 'y'}[q.path]
    w = web.WebSocketResponse()
    await w.prepare(q)
    w.path, w.topics = q.path, set()
    if kind == 'n': w.topics = set(q.query['streams'].split('/'))
    subs[kind].add(w)
    async for m in w:
        d = json.loads(m.data)
        if kind == 'h' and d['method'] == 'subscribe': w.topics.add((d['subscription']['type'], d['subscription']['coin']))
        if kind == 'y' and d['op'] == 'unsubscribe': w.topics -= set(d['args'])
        if kind == 'y' and d['op'] == 'subscribe':
            bad = [t for t in d['args'] if t.endswith('.GONEUSDT')]
            await w.send_json(dict(success=not bad, ret_msg='error:handler not found,topic:' + bad[0] if bad else '', conn_id='1', op='subscribe'))
            if bad: continue
            w.topics |= set(d['args'])
            for t in d['args']:
                n = t.split('.')[-1]
                if t.startswith('orderbook.50.'):
                    if len(d['args']) == 1: stats['resnapshots'] += 1
                    await w.send_json(snapshot(n))
                if t.startswith('tickers.'):
                    await w.send_json(dict(topic=t, type='snapshot', ts=ms(), data=dict(symbol=n, indexPrice='1.5', markPrice='1.6', fundingRate='0.0001', nextFundingTime=str(ms() // 1000 * 1000 + 3600000))))
    subs[kind].discard(w)
    return w


async def send(w, d):
    if not w.closed:
        try: await w.send_json(d)
        except ConnectionError: pass


async def run(app):
    k = 0
    while True:
        await asyncio.sleep(.02)
        k += 1
        for c, (_, on) in COINS.items():
            price[c] *= 1 + R.gauss(0, 1e-4)
            t = ms()
            for v, (n, _) in on.items():
                b, a = ladder(v, c, 5)
                S = lambda l: [[g(p), g(s)] for p, s in l]
                H = lambda l: [dict(px=g(p), sz=g(s), n=1) for p, s in l]
                for w in list(subs[v]):
                    if v == 'h':
                        if ('bbo', n) in w.topics: await send(w, dict(channel='bbo', data=dict(coin=n, time=t, bbo=[H(b)[0], H(a)[0]])))
                        if ('l2Book', n) in w.topics and k % 20 == 0: await send(w, dict(channel='l2Book', data=dict(coin=n, time=t, levels=[H(b), H(a)])))
                        if ('trades', n) in w.topics and k % 10 == 0: await send(w, dict(channel='trades', data=[dict(coin=n, side='B', px=g(a[0][0]), sz='1', time=t)]))
                    if v == 'n':
                        l = n.lower()
                        if l + '@bookTicker' in w.topics: await send(w, dict(stream='', data=dict(e='bookTicker', s=n, T=t, b=g(b[0][0]), B=g(b[0][1]), a=g(a[0][0]), A=g(a[0][1]))))
                        if l + '@depth5@100ms' in w.topics and k % 5 == 0: await send(w, dict(stream='', data=dict(e='depthUpdate', s=n, T=t, b=S(b), a=S(a))))
                        if l + '@aggTrade' in w.topics and k % 10 == 0: await send(w, dict(stream='', data=dict(e='aggTrade', s=n, T=t, p=g(b[0][0]), q='1', m=True)))
        for n in list(books):  # Bybit: random deltas over a deep book, one stream of update ids for everybody
            side = R.randrange(2)
            book = books[n][side]
            p = R.choice(list(book))
            if R.random() < .3 and len(book) > 10: q = 0; del book[p]
            else:
                p = p if R.random() < .5 else round(p * (1 + R.choice((-1, 1)) * 1e-6), 8)
                q = book[p] = R.randint(1, 9)
            uid[n] += 1
            top = sorted(books[n][0].items(), reverse=True)[:5], sorted(books[n][1].items())[:5]
            truth[n].append([ms(), *top])
            d = dict(topic='orderbook.50.' + n, type='delta', ts=ms(), cts=truth[n][-1][0], data=dict(s=n, b=[], a=[], u=uid[n], seq=1))
            d['data']['ba'[side]] = [[g(p), g(q)]]
            lose = k % 150 == 0
            stats['skipped'] += lose
            for w in list(subs['y']):
                if d['topic'] in w.topics and not lose: await send(w, d)
                if 'orderbook.1.' + n in w.topics and k % 3 == 0:
                    await send(w, dict(topic='orderbook.1.' + n, type='snapshot', ts=ms(), cts=ms(), data=dict(s=n, b=[[g(x) for x in top[0][0]]], a=[[g(x) for x in top[1][0]]], u=k, seq=1)))
                if 'publicTrade.' + n in w.topics and k % 10 == 0:
                    await send(w, dict(topic='publicTrade.' + n, type='snapshot', ts=ms(), data=[dict(T=ms(), s=n, S='Sell', v='2', p=g(top[0][0][0]), BT=x) for x in (False, True)]))
                if 'tickers.' + n in w.topics and k % 5 == 0: await send(w, dict(topic='tickers.' + n, type='delta', ts=ms(), data=dict(symbol=n, markPrice='1.7')))


async def start(app):
    app['t'] = asyncio.create_task(run(app))

for c, (_, on) in COINS.items():
    if 'y' in on and c != 'GONE':
        n = on['y'][0]
        b, a = ladder('y', c, 30)
        books[n], uid[n], truth[n] = (dict(b), dict(a)), 100, []
app = web.Application()
for r in ('/ws', '/public/stream', '/market/stream', '/v5/public/linear'): app.router.add_get(r, ws)
app.router.add_route('*', '/{x:.*}', rest)
app.on_startup.append(start)
tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
tls.load_cert_chain(sys.argv[2], sys.argv[3])
web.run_app(app, host='127.0.0.1', port=int(sys.argv[1]), ssl_context=tls, print=None)
