# mm: bring an alpha, run a market maker

Automated market making on Binance USD-M futures and Hyperliquid perpetuals. You supply a short-horizon price
prediction. The platform does quoting, queueing, inventory, risk, order recovery and accounting.
The same engine code runs in backtest, paper and live.

```
Binance archive ─> import_binance.py ─┐
live market ─────> mm collect ────────┴─> *.mmr ─> research.py ─> alpha ─> arena.py ─> passport.json ─> mm live --mainnet
                                                   (or write one)          (evidence gate)
```

**It ships without a profitable alpha.** The included one breaks even at best (see
[What we found](#what-we-found)). Finding a better one is your job. The tools are built to tell you honestly
whether you have.

## Quick start: test an idea on real data in ten minutes

No account, keys or server needed. Ubuntu 24.04, GCC 13+, 16 GB RAM.

```bash
sudo apt install g++ make python3-pip python3-venv libboost-dev nlohmann-json3-dev libsecp256k1-dev libsimdjson-dev libzstd-dev libssl-dev
```
```bash
python3 -m venv ~/mm-venv && . ~/mm-venv/bin/activate && pip install -r mm/tests/requirements.txt
```
```bash
make -C mm mm check
```
Import seven real days (about 4 GB of downloads):
```bash
for d in 20 21 22 23 24 25 26; do python3 mm/import_binance.py d$d.mmr --day 2024-03-$d --symbols BTC,LINK,INJ,ATOM,AAVE,FET,CRV; done
```
Fit on two days, judge on the five the model has never seen:
```bash
python3 mm/research.py mm/alphas/mine.json d20.mmr d21.mmr --horizon 30 --per-symbol
```
```bash
python3 mm/arena.py --config mm/binance.json --alphas none mm/alphas/mine.json --data d22.mmr d23.mmr d24.mmr d25.mmr d26.mmr
```

## Writing an alpha

Two forms, same interface:

* **Weights file.** JSON with `coef` per feature name, optional `per_symbol` overrides and `clip_bp`.
* **Shared library.** Four C functions, see `alpha.h` and `alphas/example.c`. It can also widen quotes
  or switch off a side. Any language that exports C functions works.

Features cover book imbalance, order flow, trade flow, momentum, BTC as market factor, gap to
the reference venue, funding, oracle premium, spread and volatility. All are defined in `alpha.h`.

A plugin is native code running inside the trading process, with access to its keys. Only load ones you trust.

**Rules that keep you from fooling yourself.** Tune on training days only. Look at the judging days once. Run every
variant through the same `arena-ledger.json`, because the bar rises with each attempt. A result that needs one
exact parameter value is luck.

## The evidence gate

`arena.py` issues a passport only when the alpha, after fees and liquidation costs, is profitable on
at least 5 separate days and 500 fills, is significant after correcting for *every variant ever
tried*, survives doubled latency, wins on 60% of days and stays inside the request budget. The
passport is tied to the exact alpha file and config and expires 14 days after its last data point.
`--no-passport` bypasses it. That is your money and your call.

The public archive ends in March 2024, so it can teach you but never earn a passport. For that you need your own recordings.

## From idea to real money

1. **Choose the server.** Rent the smallest instance for an hour in each candidate region and run:
   ```bash
   mm/mm ping --config mm/binance.json
   ```
   Take the lowest `order` and `feed` p90 and put the printed number into `rtt_ms`. Both exchanges are widely reported to
   run in AWS Tokyo (`ap-northeast-1`), but not confirmed here: trust your measurement. Check that the exchange
   permits your country and the server's. Many addresses, including US ones, are refused.
2. **Install.** Builds, creates a service user, syncs the clock. Starts nothing.
   ```bash
   sudo mm/deploy/install.sh mm/binance.json
   ```
3. **Record** at least 7 days, see [Recording three exchanges at once](#recording-three-exchanges-at-once). First server?
   [Rent one step by step](deploy/SERVER.md).
   ```bash
   sudo systemctl enable --now mm-record
   ```
4. **Research and judge** on those files as in the quick start, until the arena writes `passport.json`.
5. **Paper trade** for days with the same config. Results must resemble the backtest.
   ```bash
   mm/mm paper --config mm/binance.json --alpha mm/alphas/mine.json
   ```
6. **Testnet.** This proves the plumbing, not the profit. Binance futures testnet accounts come with play money.
   ```bash
   BINANCE_API_KEY=... BINANCE_API_SECRET=... mm/mm live --config mm/binance-testnet.json
   ```
   ```bash
   HL_ADDRESS=0x... HL_AGENT_KEY=0x... mm/mm live --config mm/testnet.json
   ```
7. **Real money, small.** Use an account that holds only what you accept losing, and nothing else trading on it: starting
   up cancels every open order there. Binance keys: futures only, no withdrawals, restricted to the server's IP, one-way
   position mode. Edit `/etc/mm/env` (both `MM_ARGS` and `MM_GUARD_ARGS` need `--mainnet`), then:
   ```bash
   sudo systemctl enable --now mm mm-guard
   ```
   Status is in `/var/lib/mm/run/status.json`, logs in `journalctl -u mm`. Raise `quote_usd` slowly.

## Recording three exchanges at once

`mm collect` records Hyperliquid, Binance and Bybit perpetuals in one process, so all three share one clock. No keys needed.

```bash
mm/mm collect data
```

* **What:** best bid and ask, five book levels, trades, mark price and funding of the 60 most traded coins listed on at least two of the three. Choose
  with `--coins 30`, `--coins BTC,ETH,PEPE` or `--venues binance,bybit`. 1000PEPEUSDT, kPEPE and SHIB1000USDT style names are matched, and
  different coins that share a ticker are told apart by price.
* **Files:** one per exchange and UTC day, such as `binance-20261222T000000.mmr.zst`. New files start before the old ones end, so midnight leaves no
  hole but a few seconds twice. An unfinished file ends in `.part`.
* **Disk:** about 6 GB a day, measured over one calm minute with 60 coins. Plan for more. It stops, with an alert, when less than 5 GB
  are free. Move finished files away daily, for example with `aws s3 mv data s3://BUCKET --recursive --exclude "*" --include "*.zst"`.
* **Is it healthy?** `data/status.json` is rewritten every 10 seconds. `MM_ALERT_CMD` is called when an exchange goes silent for a minute.

Check every file before you use it. It lists missing coins, lost connections, delays and a wrong clock:
```bash
mm/mm inspect data/*.zst
```
To ask whether one exchange predicts another, add the second one's prices to the first one's capture:
```bash
mm/mm join data/bybit-20261222T000000.mmr.zst data/binance-20261222T000000.mmr.zst bybit-with-binance.mmr.zst
```
The result works like any capture in `research.py` and `arena.py`, with the gap between the two in the feature `refgap`. Set the traded exchange's own
fees and your measured `rtt_ms` in the config. **Limit:** `refgap` can trade live only on Hyperliquid with Binance as reference. Other pairs are research only for now.

The place matters. From one city, the exchanges are different distances away, and `inspect` shows the delay to each. Record where you would trade.

## Two servers: failover, not load balancing

**Do not put a load balancer in front of this.** A load balancer spreads incoming requests. A trading bot receives
none: it holds state (positions, resting orders) and opens the connections itself. Two active copies on one account
would double the position and trade against each other.

What helps is a standby. Run a Consul cluster (3 small nodes, outside the trading path), then on both servers install `mm/deploy/failover.conf` as
`/etc/systemd/system/mm.service.d/failover.conf`. Only the holder of the lock trades.

* Server dies: the standby takes over in about 45 s, cancels the leftover orders and adopts the positions.
  Until then, positions are unmanaged and the dead server's orders can still fill. Size positions so that this is bearable.
* Risk limit hit: the halted instance keeps the lock until you delete `run/HALTED`. The standby must not start
  losing with a fresh limit. If the halted server also loses its lock, the standby does start, so react to the alert.
* The daily loss baseline is stored per server. A takeover starts a new one.

To scale up, split coins or strategies across **separate accounts**, one instance each, with their own `--dir`.

## Low-latency mode

A sleeping thread takes tens of microseconds to wake up, at three points between a quote and our order. With `--low-latency E,N` nothing sleeps: the
engine runs on CPU `E` and all network connections on CPU `N`, both permanently at 100%. It needs at least 4 CPUs.

```bash
mm/mm paper --config mm/binance.json --alpha mm/alphas/mine.json --low-latency 2,3
```

`reaction_us` in `run/status.json` is the time from receiving a message to having acted on it, orders signed included. **Compare it with and without the
option on your own server.** On a 4-CPU cloud machine against the mock exchanges the median went from about 45 to 3 microseconds. The slowest 1% stayed
at 100 to 400 in both modes. Keeping Linux off the two CPUs should help there, but was not measured:

```bash
sudo mm/deploy/low-latency.sh 2,3 && sudo reboot
```

`low-latency.sh off` undoes it. For the service, add `--low-latency 2,3` to `MM_ARGS` in `/etc/mm/env`.

**What to expect:** steadier timing, not profit. The way to the exchange takes hundreds to tens of thousands of microseconds, so choose the server first
(`mm ping`). Do not lower `rtt_ms` because of this mode.

## Risk controls

| Control | Behaviour |
|---|---|
| `max_pos_usd`, `max_gross_usd`, `max_net_usd` | Checked against the worst case where every open order fills |
| `max_loss_usd` | Session loss, and loss of account value since 00:00 UTC, which survives restarts |
| Halt | Cancel, flatten with reduce-only orders, write `run/HALTED`, refuse to start until you delete it |
| `touch run/STOP` | Halts immediately |
| Stale data, volatility spike, lost session | Quotes are pulled; every order of unknown state is looked up |
| Per-symbol bench | A symbol whose fills reliably lose money is dropped for an hour |
| Reconciliation | The exchange's positions win after three consecutive disagreements |
| Second client | An order placed on the account by anyone else halts trading, so two instances never fight each other |
| Exchange-side timer | Binance cancels our orders itself if we stop renewing a two-minute countdown. Hyperliquid's equivalent may need prior volume |
| `mm guard` | Cancels all orders if the trading process stops responding for 10 s. It does not close positions |
| `mm flatten` | Closes everything by hand |

Set `MM_ALERT_CMD` to a program that takes one message argument to be told about halts. Deposits and
withdrawals during the day distort the daily loss figure. Exit codes: 0 clean, 3 halted, 4 stopped with open positions.

## What we found

Everything below is real market data through the pessimistic simulator. Nothing here is a live result.

**Binance, 7 coins, 22 to 26 March 2024**, never used for fitting or tuning, `binance.json`, 10 ms order latency, 2 bp maker fee:

| Alpha | Fills | Net PnL | Net per $ traded | t | Gate |
|---|---|---|---|---|---|
| none | 16,196 | -$253.09 | -2.68 bp | -9.1 | FAIL |
| `binance-2024.json` | 7,766 | +$1.23 | +0.03 bp | 0.04 | FAIL |

* The signal is real: size imbalance at the touch correlates 0.15 to 0.4 with the next seconds' move. It recovers
  the whole loss, and nothing more. It does not survive doubled latency.
* The best of about 60 variants made +$31 on the tuning day. On unseen days that became zero. This is why the gate exists.
* Cheaper fees alone do not fix it: the same alpha with a 1 bp fee lost $33, with no fee it made $23 (t = 0.7).
* On small-tick coins every simple variant lost. Wide-tick coins such as CRV had the strongest signal.

**Hyperliquid, 71 coins, one hour, 22 December 2026**, 600 ms round trip, before the later simulator refinements: `none` 184 fills, -$0.74.
Average price move one second after a fill: -4 bp. No usable linear signal. An hour is far too little to conclude anything.

More strategies were tried. None passed. Collecting funding earns reliably but currently less than cash. Going against the crowd and wide quotes on new listings came closest and are in [paper tests](paper/README.md). [FINDINGS.md](FINDINGS.md) lists each with numbers, the traps, and what to try next.

## Economics

1. **Prediction against fees.** The maker fee is due on every fill, 2 bp at Binance's base tier and 1.5 bp at
   Hyperliquid's. Half the spread of the biggest coins is far smaller. Set `maker_bp` and `taker_bp` to your account's actual fees.
2. **Latency.** Network distance matters, microseconds inside this process do not.
3. **Request limits.** Hyperliquid gives a new address about 10,000 requests plus one per dollar traded, which the engine
   rations over `pace_h` hours. Binance limits orders per minute: `orders_per_min` stays below it.
4. **Size.** `max_pos_usd` of $180 earns pocket money even with an edge. The simulator never moves the market, so it cannot
   tell you how far an edge scales.

## What the simulator does and does not know

It is pessimistic about queues: join at the back, never longer than the displayed size, no credit for other cancellations
ahead, instant full fill when the price trades through. It does not know hidden liquidity, your own effect on others, or
latency spikes. Treat a backtest as a reason to paper trade, and paper as a reason to trade small.

## Limits

* **No order has filled on a real exchange yet.** Both gateways pass the same tests against mock exchanges with
  signature checks, disconnects, lost messages, crashes and failover. On the real testnets, Hyperliquid recognises our signatures and
  Binance's order endpoint answers. Finish step 6 before step 7.
* No trading on Bybit, only recording. Its order API refuses the development machine's location, so a gateway could not be checked even once.
* The recorder was run for minutes against all three live exchanges, not for days. The lists of coins from Binance and Bybit were only tested
  against a mock, because both refuse this machine there.
* USDT-margined and cross-margin perpetuals only. No spot, no hedging across venues.
* The install script was run on Ubuntu 24.04 in a container, without systemd. The services were syntax-checked only.
* Fees paid in BNB are estimated from `maker_bp`. Deposits and withdrawals during the day distort the daily loss figure.
* Fees, minimum order sizes and limits change. Check them against the exchange's current documentation.

## License

[PolyForm Noncommercial](../LICENSE.md). Research, backtests, paper trading and testnet are free to use. **Trading real money for
profit, running a fund, or selling anything built on this needs the owner's written permission first**: open an issue on the
repository. The software comes without warranty, and losses are yours.
