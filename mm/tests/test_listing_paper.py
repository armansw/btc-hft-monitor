"""The listing test on a made-up archive: labels before results, nothing rewritten, one verdict."""
import datetime as dt, io, pathlib, random, sys, zipfile
import pytest
ROOT = pathlib.Path(__file__).parent.parent
sys.path.insert(0, str(ROOT))
import crowd_paper as cp
import listing_paper as lp

D0 = dt.date(2026, 3, 1)
FIRST = {'AAAUSDT': D0, 'BBBUSDT': D0 + 2 * cp.DAY, 'OLDUSDT': D0 - 9 * cp.DAY, 'STKUSDT': D0}


def trades(sym, day, spike=.03):
    """A quiet market around 100. Now and then a single trade runs far up or down."""
    r, t0 = random.Random(f'{sym}{day}'), int(dt.datetime(day.year, day.month, day.day, tzinfo=dt.UTC).timestamp() * 1000)
    out = 'agg_trade_id,price,quantity,first_trade_id,last_trade_id,transact_time,is_buyer_maker\n'
    for i in range(20000):
        k = i % 2000
        p = 100 + r.choice([-.01, .01]) + (100 * spike if k == 1000 else -100 * spike if k == 1501 else 0)
        out += f'{i},{p:.2f},{r.randint(1, 9)},1,1,{t0 + i * 4000},{"true" if i % 2 else "false"}\n'
    b = io.BytesIO()
    with zipfile.ZipFile(b, 'w') as z: z.writestr('x.csv', out)
    return b.getvalue()


@pytest.fixture
def world(monkeypatch, tmp_path, capsys):
    asked, newest = [], [D0 + 9 * cp.DAY]

    def get(url):
        if url.startswith(cp.LIST):
            s = url.removeprefix(cp.LIST).split('/')[0]
            if s in FIRST: return f'<Key>x/{s}-15m-{FIRST[s]}.zip</Key>'.encode()
            return ''.join(f'<Prefix>data/futures/um/daily/klines/{x}/</Prefix>' for x in FIRST).encode()
        s, day = url.split('/')[-2], dt.date.fromisoformat(url[-14:-4])
        asked.append((s, day))
        return trades(s, day) if day <= newest[0] else None
    monkeypatch.setattr(cp, 'get', get)
    monkeypatch.setattr(lp, 'self_check', lambda: None)
    (tmp_path / 'paper').mkdir()
    monkeypatch.setattr(lp, 'HERE', tmp_path)
    (tmp_path / 'mm').symlink_to(ROOT / 'mm')

    def run(labels):
        (tmp_path / 'paper/labels.csv').write_text('symbol,kind,since\n' + ''.join(f'{s},{k},2026-03-01\n' for s, k in labels.items()))
        monkeypatch.setattr(sys, 'argv', ['x', '--start', str(D0), '--dir', str(tmp_path / 'out')])
        lp.main()
        f = tmp_path / 'out/listings.csv'
        return f.read_text() if f.exists() else '', capsys.readouterr().out
    return asked, newest, run


def test_labels_first_and_nothing_rewritten(world):
    asked, newest, run = world
    newest[0] = D0
    text, out = run({'AAAUSDT': 'coin', 'STKUSDT': 'other'})
    assert 'not simulated: BBBUSDT' in out and 'AAAUSDT 2026-03-02: trades not published yet' in out
    assert {s for s, _ in asked} == {'AAAUSDT'}  # no trades fetched for stocks, old or unlabelled tickers
    assert len(text.splitlines()) == 2
    newest[0] = D0 + 9 * cp.DAY
    asked.clear()
    more, out = run({'AAAUSDT': 'coin', 'STKUSDT': 'other', 'BBBUSDT': 'coin'})
    assert more.startswith(text) and len(more.splitlines()) == 5
    assert ('AAAUSDT', D0) not in asked and '2 coins' in out
    again, _ = run({'AAAUSDT': 'coin', 'STKUSDT': 'other', 'BBBUSDT': 'coin'})
    assert again == more


def test_only_trades_through_the_price_fill(monkeypatch):
    day = lambda spike: lambda url: trades('X', D0, spike)
    monkeypatch.setattr(cp, 'get', day(.03))
    r = lp.simulate('XUSDT', D0)
    assert r['trades'] == 20000 and r['vip']['fills'] >= 10
    assert 30 < 1e4 * r['vip']['pnl_liquidated_usd'] / r['vip']['volume_usd'] < 101  # sold 1% up, bought back near 100 or lower
    assert r['base']['pnl_liquidated_usd'] < r['vip']['pnl_liquidated_usd']
    monkeypatch.setattr(cp, 'get', day(.008))
    assert lp.simulate('XUSDT', D0)['vip']['fills'] == 0


def test_a_changed_simulator_stops_the_test(monkeypatch):
    s, d, net, vol, n = lp.KNOWN
    good = {'vip': dict(pnl_liquidated_usd=net, volume_usd=vol, fills=n)}
    monkeypatch.setattr(lp, 'simulate', lambda *a: good)
    lp.self_check()
    good['vip']['pnl_liquidated_usd'] += .01
    with pytest.raises(SystemExit, match='Nothing recorded'): lp.self_check()


def rows(n, net, start=lp.START, step=9):
    return [dict(symbol=f'C{start}{i}', listed=str(start + i * step * cp.DAY), day=str(start + (i * step + k) * cp.DAY), volume='1000', net=str(net(i) / 2)) for i in range(n) for k in (0, 1)]


def test_one_verdict():
    late = dt.date(2030, 1, 1)
    good = rows(45, lambda i: 5 + i % 4)
    cut = lp.START + 364 * cp.DAY
    assert lp.verdict(rows(39, lambda i: 5 + i % 4), [], late).startswith('open')
    assert lp.verdict(good, [], cut + 3 * cp.DAY).startswith('open')
    v = lp.verdict(good, [], late)
    assert v.startswith('PASSED on the 41 coins')
    assert lp.verdict(good + rows(9, lambda i: -900, late), [], late) == v  # later coins cannot change it
    assert lp.verdict(good, [str(cut)], late).startswith('open') and lp.verdict(good, [str(late)], late) == v
    assert lp.verdict(rows(45, lambda i: -1 if i % 2 else 1), [], late).startswith('FAILED on')
    assert lp.verdict(rows(45, lambda i: 900 if i == 3 else -1), [], late).startswith('FAILED on')  # one lucky coin
    assert lp.verdict(rows(6, lambda i: -101), [], lp.START).startswith('FAILED, drawdown')
