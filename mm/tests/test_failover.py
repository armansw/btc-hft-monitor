"""Two servers, one account, a real Consul lock. Needs the consul binary on PATH, otherwise skipped."""
import json, shutil, socket, subprocess, time
import pytest
from test_live import MM, Rig, wait
CONSUL = shutil.which('consul')
pytestmark = pytest.mark.skipif(not CONSUL, reason='consul not installed')


@pytest.fixture
def pair(tmp_path):
    rig = Rig(tmp_path, False, 'binance')
    ports = []
    for _ in range(6):
        s = socket.socket()
        s.bind(('127.0.0.1', 0))
        ports.append(s)
    n = [s.getsockname()[1] for s in ports]
    [s.close() for s in ports]
    ctl = {k: v for k, v in zip(('http', 'server', 'serf_lan', 'serf_wan', 'dns', 'grpc_tls'), n)}
    (tmp_path / 'consul.json').write_text(json.dumps(dict(ports=dict(ctl, grpc=-1))))
    agent = subprocess.Popen([CONSUL, 'agent', '-dev', '-bind', '127.0.0.1', '-config-file', tmp_path / 'consul.json'], stdout=open(tmp_path / 'consul.log', 'w'))
    addr = f'http://127.0.0.1:{n[0]}'
    for _ in range(100):
        if subprocess.run([CONSUL, 'kv', 'put', '-http-addr', addr, 'x', 'y'], capture_output=True).returncode == 0: break
        time.sleep(.1)

    def node(name):
        args = rig.args('live', '--hold', '--dir', tmp_path / name)
        return subprocess.Popen([CONSUL, 'lock', '-http-addr', addr, '-shell=false', '-child-exit-code', 'mm/account', *map(str, args)],
                                env=rig.env, stdout=subprocess.DEVNULL, stderr=open(tmp_path / (name + '.log'), 'w'))
    procs = []
    rig.node = lambda name: procs.append(node(name)) or procs[-1]
    rig.trading = lambda name: (tmp_path / name / 'status.json').exists()
    yield rig
    for p in procs: p.terminate()
    for p in procs: p.wait(30)
    agent.kill()
    rig.venue.kill()


def until(f, secs=40):
    end = time.time() + secs
    while time.time() < end:
        if f(): return
        time.sleep(.1)
    raise AssertionError('timeout')


def test_standby_takes_over_after_a_crash(pair, tmp_path):
    a = pair.node('a')
    until(lambda: pair.debug()['orders'] >= 4)
    pair.node('b')
    time.sleep(3)
    assert not pair.trading('b')  # the lock holds it back
    subprocess.run(['pkill', '-9', '-f', str(tmp_path / 'a')], check=True)  # server gone: lock client and trader
    a.wait(5)
    pair.debug('foreign')  # an order too far away to fill: the market may fill all the others before the takeover
    n = pair.debug()['orders']
    t = time.time()
    until(lambda: pair.trading('b') and pair.debug()['orders'] > n + 3, 90)
    print(f'takeover took {time.time() - t:.0f} s')
    assert 'leftover' in (tmp_path / 'b.log').read_text()  # it found and cancelled the dead server's quotes
    assert pair.debug()['max_open'] <= 8 and pair.debug()['bad'] == []


def test_a_halt_does_not_pass_the_account_to_the_standby(pair, tmp_path):
    pair.node('a')
    until(lambda: pair.debug()['orders'] >= 4)
    pair.node('b')
    (tmp_path / 'a' / 'STOP').touch()
    until(lambda: (tmp_path / 'a' / 'HALTED').exists())
    time.sleep(12)
    assert not pair.trading('b') and pair.debug()['open'] == 0
    (tmp_path / 'a' / 'STOP').unlink()
    (tmp_path / 'a' / 'HALTED').unlink()  # a human has looked
    until(lambda: pair.trading('b'))
