# Alpha hunt log

What has been tried, on real data, and what happened. Nothing here is a live result. No strategy below has earned a passport.
Read it before spending time on the same idea. Fees assumed: 2 bp maker, 5 bp taker (Binance base tier). 10 ms order latency.

## Order-book strategies, Binance, March 2024

| Idea | Result | Verdict |
|---|---|---|
| Linear signal from book imbalance and flow, 7 coins | Break-even on five unseen days (+$1, against -$253 without it) | Real signal, no profit |
| Same with zero maker fee | +$23, t 0.7 | Cheaper fees alone are not enough |
| Hold queue position longer on wide-tick coins | CRV loss grew from about $10 to $57 as tolerance rose | Harmful: the quotes that sit longest get run over |
| Model of "will this fill make money", 12 wide-tick coins | Picked after the fact, chosen fills net +2 to +7 bp. Played as a real policy, -2.6 bp on 13 March | **Selection trap**, see below |
| Quotes 8 to 30 bp from the price, to catch spikes | About -3 bp per fill at 8 to 15 bp. At 30 bp between -2.3 and +0.8, on few fills | No |
| Take liquidity when a coin lags the average of the others | Around -15 bp per trade, negative at every threshold and holding time | No: spread and two taker fees exceed the move |

**The selection trap.** Record every fill of an always-quoting strategy, keep those a model likes, and the result looks
excellent. It cannot be traded: by the time the model approves, a new order joins the back of the queue and gets the
bad fills. Always test the policy itself (join on yes, cancel on no, with latency), never a filtered list of fills.

**Queue assumption.** On CRV, crediting cancellations ahead of us proportionally instead of not at all moved the 30-second
result per fill by about 2 bp, as much as the whole maker fee. `queue_credit` sets this in backtests. The arena requires 0. Only real
fills can tell which is closer, so compare your first live fills with a backtest of the same hours.

**Why it is hard.** Over seconds, the predictable move is 1 to 3 bp. A base-tier account pays 2 bp per fill and
receives the fills others did not want.

## Slow strategies, Binance, 2023 to November 2026

15-minute candles of 919 USDT perpetuals including delisted ones. Universe: the 60 most traded, chosen daily from past volume.
Dollar-neutral, funding included, 4 bp cost per dollar traded, 15 minutes delay.

* Reversal over 1 to 4 hours, funding, volume shocks: nothing after costs.
* Relative 3-day momentum plus 24-hour share of aggressive buying, traded slowly: the best of 36 signal and speed variants.

| Period | Role | Net Sharpe | Net return per year on gross exposure |
|---|---|---|---|
| Feb-Dec 2023 | explore | 1.81 | +28% |
| 2024 | explore | 0.05 | +1% |
| 2025 | choose | 1.32 | +36% |
| Jan-Nov 2026 | judge | 0.94 | +34%, 25% drawdown, t 0.90 |

The first 2026 run gave +13% (t 0.37). It wrongly included stock and ETF contracts, 22% of that year's universe. The table shows
the corrected run, so 2026 was opened twice. Positive every year and indistinguishable from luck in the only fair test. A hypothesis, not an edge. It is not
in the engine: it needs days of position holding, not market making. 2026 is now used up as a test period.

## New listings, Binance, first two calendar days

**Market making.** Normal quotes lose 2.5 to 3.8 bp per dollar traded. Quotes 40 bp wide looked excellent, then failed:

| Period | Data | Coins | Net per dollar traded | t across coins |
|---|---|---|---|---|
| May-Nov 2023, tuning | order book | 27 | +4.7 bp | 1.7 |
| Dec 2023-Mar 2024, unseen | order book | 32 | +9.7 bp | 2.6 |
| Apr-Dec 2024, unseen | trades only | 106 | +1.1 bp | 1.0 |
| 2025, unseen | trades only | 229 | -1.7 bp | -1.6 |
| Jan-Nov 2026, unseen | trades only | 39 | -2.1 bp | -2.2 |

* It passed its first fair test and still did not last. One good holdout from one market period is not proof.
* After March 2024 only trades are published. The touch is then the last buyer and seller price. On coins with both kinds of
  data this gave less than half the profit of the real book, so it is pessimistic.
* The later periods used `tol_bp` 10 and 50 ms latency. The first two used `tol_bp` 1 and 10 ms.
* 25 bp wide lost in every later year. 60 bp wide earned +8.6, +3.7 and +4.2 bp in 2024, 2025 and 2026 (t 2.0 overall by coin,
  1.6 by month). It was a side variant, not the one under test. A lead only.

**Order limits.** With `tol_bp` 1 the 40 bp version placed 9 million orders for 11 thousand fills. Binance restricts accounts whose
unfilled ratio reaches 99% once they pass a 10-minute order count (10,000, lower when several symbols are involved). Check the current
[rules](https://www.binance.com/en/support/faq/4f462ebe6ff445d4a170be7d9e897272) and raise `tol_bp` before going live.

**Shorting new coins after a day.** The typical coin falls, but a few multiply and take it all back. The variant chosen from 12
(hold from day 1 to day 7, 50% stop): +2.4% per trade in 2023-24, +1.7% in 2025, -3.7% in 2026 (coins only, 39 trades. A first run
that wrongly included stocks gave +1.1%). No.

## Going against the crowd, Binance, 2023 to November 2026

Binance publishes the share of accounts that are long in each coin. Each day at 01:00 UTC: hold the 60 most traded coins, long those
where the public is short and the reverse, dollar-neutral, stocks excluded. 4 bp per dollar traded, funding included.

| Period | Role | Net Sharpe | Net return per year on gross exposure | t |
|---|---|---|---|---|
| May-Dec 2023 | explore | 3.78 | +98% | 3.1 |
| 2024 | explore | 0.37 | +9% | 0.4 |
| 2025 | choose | 2.39 | +109% | 2.4 |
| Jan-Nov 2026 | judge, opened once | 1.39 | +54%, 27% drawdown | 1.3 |

**The best lead so far, and it did not pass** (t of 2 was required). What the profit is made of:

* Short squeezes. The public shorts a coin that is exploding, and gets squeezed. Five coins gave about 60% of all profit, and the best
  10 days half of it. With daily gains per coin capped at 25% it loses money.
* Partly momentum: with momentum, volatility and funding removed, 2026 falls to +10% (t 0.3).
* It still earns when traded one to seven days late, so it needs no speed. With positions capped at 3% per coin, 2026 is +23% (t 0.65).
* June to November 2026 lost money in five of six months.
* No price impact is modelled, and squeezed coins are the hardest to trade.

**Adaptive version.** Position times A(t) = tanh(t-statistic of the strategy over the last 60 days): with the crowd when that has been
working, against it when that has. On simulated data with changing regimes it works (Sharpe -0.1 to 3.2). On real data it was worse in
every year: -30% in 2024, +26% instead of +54% in 2026. The crowd's behaviour changes faster than 60 days of results can show.

## Not tested, in order of promise

1. **Another exchange as predictor** (`refgap`). Needs a server that can reach both venues and a recording. This is the classic
   edge of small market makers and the one thing the public archive cannot answer.
2. **Quotes 60 bp wide on new listings**, on data not used below, such as Bybit's public trade archive.
3. **Today's market.** All order-book results are from March 2024, the last month in the archive.

The one-off scripts behind this log are not in the repository. The method is described closely enough to repeat it.
