"""The paper test against a made-up archive: it must not look ahead, rewrite history or hide missing data."""
import csv, datetime as dt, io, random, sys, zipfile
import numpy as np
import pytest
import pathlib
ROOT = pathlib.Path(__file__).parent.parent
sys.path.insert(0, str(ROOT))
import crowd_paper as cp

COINS = [f'C{i:02d}USDT' for i in range(64)] + ['BTCUSDT']
D0 = dt.date(2026, 3, 1)


class World:
    def __init__(self):
        self.newest, self.months, self.salt = D0 + 5 * cp.DAY, set(), {}

    def rnd(self, *k):
        return random.Random(repr((*k, self.salt.get(str(k[-1]), 0))))

    def get(self, url):
        if url.startswith(cp.LIST):
            return ''.join(f'<Prefix>data/futures/um/daily/klines/{s}/</Prefix>' for s in [*COINS, 'NEWUSDT', 'STOCKUSDT']).encode()
        path = url.removeprefix(cp.URL)
        kind, s = path.split('/')[1:3]
        day = path[-14:-4]
        if path.startswith('monthly'):
            if kind != 'fundingRate' or path[-11:-4] not in self.months: return None
            t = lambda d: int(dt.datetime(2026, 3, d, tzinfo=dt.UTC).timestamp() * 1000)
            body = 'calc_time,h,rate\n' + ''.join(f'{t(d)},8,0.0001\n' for d in range(1, 32))
        else:
            if day > str(self.newest): return None
            t = int(dt.datetime.fromisoformat(day + 'T01:00+00:00').timestamp() * 1000)
            if kind == 'metrics':
                row = lambda m, *v: f'{day} {m}:00,{s},1,1,1,{v[0]},{v[1]},1\n'
                r = self.rnd('m', s, day)
                body = 'create_time,symbol,a,b,c,d,e,f\n' + row('23:55', r.uniform(.5, 3), r.uniform(.5, 3)) + row('00:05', 99, 99)
            elif '/1d/' in path: body = f'0,1,1,1,1,1,1,{self.rnd("v", s, day).uniform(1, 9)}\n'
            else: body = f'{t - 900000},1,1,1,777,1,1,1\n{t},1,1,1,{self.rnd("p", s, day).uniform(98, 102)},1,1,1\n'
        b = io.BytesIO()
        with zipfile.ZipFile(b, 'w') as z: z.writestr('x.csv', body)
        return b.getvalue()


@pytest.fixture
def world(monkeypatch, tmp_path):
    w = World()
    monkeypatch.setattr(cp, 'get', w.get)

    def run(name='a', newest=None):
        if newest: w.newest = newest
        monkeypatch.setattr(sys, 'argv', ['x', '--dir', str(tmp_path / name), '--cache', str(tmp_path / f'cache{random.random()}'), '--start', str(D0)])
        cp.main()
        return (tmp_path / name / 'weights.csv').read_text(), list(csv.DictReader(open(tmp_path / name / 'results.csv')))
    # labels come from the real file, extended with the made-up coins
    real = open
    lab = tmp_path / 'labels.csv'
    lab.write_text('symbol,kind,since\nSTOCKUSDT,other,2020-01-01\n' + ''.join(f'{c},coin,2020-01-01\n' for c in COINS))
    monkeypatch.setattr(cp, 'open', lambda f, *a: real(lab if str(f).endswith('labels.csv') else f, *a), raising=False)
    monkeypatch.setattr(cp.Archive, 'newest', lambda self, today: w.newest)
    return w, run


def strip(text): return [r.rsplit(',', 1)[0] for r in text.splitlines()]


def test_no_look_ahead_and_no_rewriting(world, capsys):
    w, run = world
    text, res = run()
    days = sorted({r.split(',')[0] for r in text.splitlines()[1:]})
    assert days == [str(D0 + k * cp.DAY) for k in range(7)]  # five full days, today and the next
    assert 'NEWUSDT' not in text and 'STOCKUSDT' not in text and 'ignored: NEWUSDT' in capsys.readouterr().out
    last = [float(r.split(',')[2]) for r in text.splitlines() if r.startswith(days[-1])]
    assert abs(sum(last)) < 1e-4 and .5 < sum(map(abs, last)) <= 1.001
    w.salt = {days[3]: 1}  # day 3 turns out differently: positions up to and including day 3 must not know
    other, _ = run('b')
    assert strip(other)[:1 + 4 * 60] == strip(text)[:1 + 4 * 60]
    assert strip(other)[1 + 4 * 60:] != strip(text)[1 + 4 * 60:]
    again, _ = run('a')  # the archive was revised: what was recorded stays
    assert again == text


def test_results_add_up_and_funding_arrives_later(world):
    w, run = world
    text, res = run()
    pos = {}
    for r in csv.DictReader(io.StringIO(text)): pos.setdefault(r['day'], {})[r['symbol']] = float(r['weight'])
    px = lambda s, k: w.rnd('p', s, str(D0 + k * cp.DAY)).uniform(98, 102)
    a, b = pos[str(D0)], pos[str(D0 + cp.DAY)]
    cost = 4e-4 * sum(abs(b.get(s, 0) - a.get(s, 0)) for s in {*a, *b})
    assert float(res[1]['on_time']) == pytest.approx(sum(x * (px(s, 2) / px(s, 1) - 1) for s, x in b.items()) - cost, abs=2e-6)
    assert float(res[1]['late']) == pytest.approx(sum(x * (px(s, 3) / px(s, 2) - 1) for s, x in b.items()) - cost, abs=2e-6)
    assert res[1]['on_time_funding'] == 'pending' and res[5]['on_time'] == ''
    w.months = {'2026-03'}
    _, done = run()
    assert done[1]['on_time_funding'] == 'final'
    assert float(res[1]['on_time']) - float(done[1]['on_time']) == pytest.approx(1e-4 * sum(b.values()), abs=2e-6)


def test_crowd_side_and_missing_data(world, monkeypatch):
    x = cp.book([[1, 1]] * 20 + [[1, 5]] + [[1, .2]])
    assert x[20] < 0 < x[21]  # public long: short it, and the reverse
    w, run = world
    full = w.get
    monkeypatch.setattr(cp, 'get', lambda u: None if '/metrics/C0' in u else full(u))
    with pytest.raises(SystemExit, match='crowd data missing'): run()
