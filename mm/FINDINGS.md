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
| Jan-Nov 2026 | judge, opened once | 0.39 | +13%, 25% drawdown, t 0.37 |

Positive every year and indistinguishable from luck in the only fair test. A hypothesis, not an edge. It is not
in the engine: it needs days of position holding, not market making. 2026 is now used up as a test period.

## Not tested, in order of promise

1. **Another exchange as predictor** (`refgap`). Needs a server that can reach both venues and a recording. This is the classic
   edge of small market makers and the one thing the public archive cannot answer.
2. **New listings and small coins** in their first days, where spreads are wide and competition thin.
3. **Today's market.** All order-book results are from March 2024, the last month in the archive.

The one-off scripts behind this log are not in the repository. The method is described closely enough to repeat it.
