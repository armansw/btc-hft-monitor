# Alpha hunt log

What has been tried, on real data, and what happened. Nothing here is a live result. No strategy below has earned a passport.
The best lead is quoting 100 bp wide on new listings, not yet proven. It is in a [paper test](paper/README.md) from 26 December 2026, going against the crowd since 23 December.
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

## What speed is worth, Binance, January and February 2024

For readers who already have the speed and the fees. Real top of book and trades, BTC LINK INJ ATOM AAVE FET CRV. A fair price per coin, linear in size imbalance,
order flow and recent moves, was fitted on three January days. Settings were tuned on two more and frozen. Judged once on ten February days. $60 orders, zero maker fee,
no message limit. "Delay" is everything from a match at the exchange to our order being live. The archive's publish times lag the
matches by 6 to 7 ms (median), so on that feed 1 ms could not be reached by anyone. It is a limit case.

**Tight quotes, right at the predicted price. Only the speed differs:**

| Total delay | Queue at newly formed levels | Net per dollar traded = maker rebate needed to break even | Days up |
|---|---|---|---|
| 1 ms | first | -0.54 bp | 0 of 10 |
| 1 ms | last | -0.68 bp | 0 of 10 |
| 5 ms | last | -0.78 bp | 0 of 10 |
| 10 ms | last | -0.83 bp | 0 of 10 |
| 20 ms | last | -0.85 bp | 0 of 10 |
| 50 ms | last | -0.89 bp | 0 of 10 |

* Speed and queue position together are worth 0.35 bp per dollar traded. Real, steady on every step, and not enough: at 1 ms the price still moves
  0.7 to 0.8 bp against us within a second of a fill. The likely reason is orders that sweep the level, which nobody can outrun.
* The table is about this fair price. A better one shifts every row, and that is where a firm's own signal goes.

**Wide quotes, 8 bp from the predicted price**, each tuned for its speed:

| Total delay | Zero fee | t by day | Days up | 2 bp fee |
|---|---|---|---|---|
| 1 ms, last in queue | +0.74 bp | 1.6 | 8 of 10 | -0.60 bp |
| 1 ms, first in queue | +0.63 bp | 1.3 | 7 of 10 | -0.68 bp |
| 5 ms | +0.78 bp | 1.5 | 8 of 10 | -1.60 bp |
| 10 ms | +0.96 bp | 2.4 | 7 of 10 | -0.33 bp |
| 20 ms (tuned to 4 bp wide) | -0.68 bp | -2.7 | 3 of 10 | -2.21 bp |
| 50 ms | +0.58 bp | 1.8 | 7 of 10 | -0.67 bp |

* **Not passed at any speed:** t above 2 and 8 of 10 days up were both required. 10 ms missed by one day. Speed makes no visible difference here.
* Small: $49 to $88 in ten days at $60 an order.
* With no message limit this sent about 400,000 to 2.3 million orders a day for some 1,500 fills a day. Real venues restrict that.
* Our first tuning run said faster was worse. It ordered events by publish time, which pulls a trade and its own quote change apart. Use
  `--clock exchange` in the importer for delays below 10 ms.
* Top of book only, two months of 2024, one linear model. It says nothing about taking liquidity or about today.

## Fair price given a fill, 3 seconds ahead, Binance, January to March 2024

A model of the plain price move ignores that we are filled mostly when it is about to turn against us. This one predicts the value of an order at the
best bid or ask 3 s after it fills, or says that it is not worth placing. Boosted trees, 41 inputs (order flow and returns over 0.1 to 60 s, queue sizes, volatility, BTC as leader),
one model per coin, LINK INJ ATOM AAVE FET CRV. Zero maker fee, 10 ms total delay, last in the queue, $100 orders. Fitted on 10 days, tuned on 5, frozen, then judged once on ten March
days never opened for these coins.

| | Value of a fill after 3 s | Net per dollar traded | Days up |
|---|---|---|---|
| Always quoting the touch, ten March days | -1.13 bp | -1.14 bp (-$53,169) | 0 of 10 |
| Model, five tuning days | +0.60 bp | +3.37 bp (+$87) | 5 of 5 |
| **Model, ten March days** | **-0.13 bp** (predicted +0.43) | **+0.04 bp (+$4), t 0.2** | 6 of 10 |

* **Not passed: break-even.** t above 2 and 8 of 10 days up were required.
* What it does well is saying no. It places orders for 0.2% of the volume of the always-quoting version and avoids practically the whole loss.
* No model can have a positive expectation at every moment. On the tuning days, only 0 to 2% of the fills had one.
* **Calibration does not carry over.** On the tuning days predictions matched outcomes closely. In March, which was faster and more volatile, they were about 0.55 bp too optimistic,
  as large as the edge itself.
* A stricter threshold (0.5 bp) gave +0.47 bp, t 1.0. Without shedding positions +2.4 bp, t 1.9, but the fills themselves were worth only +0.08 bp, so that is luck with positions.
  2 ms delay: -0.24 bp. 50 ms: -0.58 bp. The linear version: -0.31 bp.
* Not tried: refitting every day, quotes away from the touch, full depth, more coins, a second exchange.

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
| Jan-Nov 2026 | judge | 0.87 | +32%, 25% drawdown, t 0.83 |

The first 2026 run gave +13% (t 0.37). It wrongly included stock and ETF contracts, a fifth of that year's universe. The table
shows the corrected run, so 2026 was opened more than once. Positive every year and indistinguishable from luck in the only fair test. A hypothesis, not an edge. It is not
in the engine: it needs days of position holding, not market making. 2026 is now used up as a test period.

## New listings, Binance, first two calendar days

**Market making.** Normal quotes lose 2.5 to 3.8 bp per dollar traded. Quotes 40 bp wide looked excellent, then failed:

| Period | Data | Coins | Net per dollar traded | t across coins |
|---|---|---|---|---|
| May-Nov 2023, tuning | order book | 27 | +4.7 bp | 1.7 |
| Dec 2023-Mar 2024, unseen | order book | 32 | +9.7 bp | 2.6 |
| Apr-Dec 2024, unseen | trades only | 106 | +1.1 bp | 1.0 |
| 2025, unseen | trades only | 239 | -2.1 bp | -2.1 |
| Jan-Nov 2026, unseen | trades only | 45 | -2.6 bp | -3.0 |

* It passed its first fair test and still did not last. One good holdout from one market period is not proof.
* After March 2024 only trades are published. The touch is then the last buyer and seller price. On coins with both kinds of
  data this gave less than half the profit of the real book, so it is pessimistic.
* The later periods used `tol_bp` 10 and 50 ms latency. The first two used `tol_bp` 1 and 10 ms.
* 25 bp wide lost in every later year. 60 bp wide earned +8.6, +2.9 and +3.3 bp in 2024, 2025 and 2026 (t 1.8 overall by coin,
  1.3 by month). It was a side variant, not the one under test. A lead only.

**Order limits.** With `tol_bp` 1 the 40 bp version placed 9 million orders for 11 thousand fills. Binance restricts accounts whose
unfilled ratio reaches 99% once they pass a 10-minute order count (10,000, lower when several symbols are involved). Check the current
[rules](https://www.binance.com/en/support/faq/4f462ebe6ff445d4a170be7d9e897272) and raise `tol_bp` before going live.

**Shorting new coins after a day.** The typical coin falls, but a few multiply and take it all back. The variant chosen from 12
(hold from day 1 to day 7, 50% stop): +2.4% per trade in 2023-24, +1.5% in 2025, -0.1% in 2026 (45 trades). No.

## New listings, Bybit, first two calendar days, 2023 to December 2026

The 60 bp lead from Binance, judged on Bybit's public trade archive, never opened for this before. 623 coins, delisted ones included, stocks out.
Rule and pass mark were written down first: `min_edge_bp` 60, `rtt_ms` 50, `tol_bp` 10, `skew` 0, $60 orders, $180 at most per coin.

| Listed in | Coins | 60 bp, base fees | 60 bp, zero fees | t by coin, zero fees | 100 bp, zero fees (side variant) |
|---|---|---|---|---|---|
| 2023 | 119 | +8.1 bp | +8.8 bp | 5.1 | +30.4 bp |
| 2024 | 213 | +12.4 bp | +12.7 bp | 4.2 | +36.4 bp |
| 2025 | 240 | +0.8 bp | +2.3 bp | 2.0 | +16.3 bp |
| 2026 | 52 | -12.0 bp | -9.6 bp | -1.4 | -3.4 bp |
| All | 623 | +4.6 bp | +5.7 bp | 4.0 (2.8 by month) | +23.3 bp |

* **Not passed.** It met every condition but one: profit in each year. 2026 lost.
* The strongest result in this log all the same. It holds without the best three coins, and on the 358 coins not listed on
  Binance within three days (+8.7 bp, t 4.4), which are independent of where the idea came from.
* **It faded.** 60 bp by half-year from July 2024: +16.0, +6.5, -1.8, -9.6, -9.5 bp. That is what competition does to an edge.
* One coin, SKR, made $1,429 of the $2,212 lost in 2026. Without it 2026 still loses. The tail is part of the strategy.
* 40 bp wide loses at any fee: -3.1 bp at base fees, -1.8 bp at zero.
* 2026 has few coins because most new contracts are stocks. The coins were picked by name, before any result.
* Small: about $14,000 over four years at these order sizes. Larger orders were not tested.

### 100 bp wide, judged on Binance

Picked after seeing Bybit, so it got its own rule and pass mark first. Trades only, April 2024 to November 2026, 390 coins, maker 0, taker 2 bp.

| Listed in | Coins | Net per dollar traded | t by coin | t by month |
|---|---|---|---|---|
| Apr-Dec 2024 | 106 | +34.2 bp | 2.3 | 1.7 |
| Jan-Jun 2025 | 115 | +11.6 bp | 1.5 | 1.6 |
| Jul-Dec 2025 | 124 | +15.0 bp | 1.4 | 1.2 |
| Jan-Nov 2026 | 45 | +16.1 bp | 3.0 | 3.4 |
| All | 390 | +16.0 bp | 2.3 | **1.9** |

* **Not passed, by a hair:** t by month had to exceed 2. Positive in every period, also without the best three coins, and at base fees (+14.3 bp, t 1.9 and 1.7).
* It did not fade on Binance. On Bybit the same quotes lost slightly in 2026, so the two exchanges disagree about the present.
* One coin made $1,820 of the $4,652. $60 orders, $180 at most per coin.
* 150 bp was weaker (t 0.8). All public listing history is now used for this idea. Only listings from here on can decide.

## Smaller screens, Binance, 15-minute candles

24 variants on 2023 to 2025, the 60 most traded coins, gross gain per dollar traded.

* Reversing the last 15 minutes, also after volume spikes or extreme moves, or against aggressive buyers: under 1 bp, and several flip in 2025. No, even without fees.
* After a big BTC move, the coins that lagged catch up: +7.7, +2.8, +4.9 bp a trade, but the average day of 2025 is negative. Few events. Unproven.
* One hour before funding, short the coins with high funding and long the negative ones: +3.4, +0.6, +2.6 bp. Judged once on 2026: +2.1 bp, t 0.7, and
  -3.2 bp without the best 10 events. **No.**

## Going against the crowd, Binance, 2023 to November 2026

Binance publishes the share of accounts that are long in each coin. Each day at 01:00 UTC: hold the 60 most traded coins, long those
where the public is short and the reverse, dollar-neutral, stocks excluded. 4 bp per dollar traded, funding included.

| Period | Role | Net Sharpe | Net return per year on gross exposure | t |
|---|---|---|---|---|
| May-Dec 2023 | explore | 3.78 | +98% | 3.1 |
| 2024 | explore | 0.31 | +7% | 0.3 |
| 2025 | choose | 2.27 | +103% | 2.3 |
| Jan-Nov 2026 | judge | 1.26 | +48%, 27% drawdown | 1.2 |

It did not pass (t of 2 was required). The first 2026 run gave +54%, but had dropped 16 real coins that Binance's testnet lists as
"pre-market". The table is corrected. What the profit is made of:

* Short squeezes. The public shorts a coin that is exploding, and gets squeezed. Five coins gave over half of all profit, and so did the
  best 10 days. With daily gains per coin capped at 25% it loses money.
* Partly momentum: with momentum, volatility and funding removed, 2026 falls to +11% (t 0.3).
* It still earns when traded one to seven days late, so it needs no speed.
* June to November 2026 lost money in five of six months.
* No price impact is modelled, and squeezed coins are the hardest to trade.

### Adaptivity

Two kinds were tried on top.

**Adapting to past profit does not work.** Eleven signals (crowd, momentum, open interest, funding, volume, volatility), with weights moved
towards what had been working over the last 60, 180 or 365 days. Net Sharpe 2024 to 2026:

| Method | 60 days | 180 days | 365 days |
|---|---|---|---|
| Follow or reverse each signal alone, tanh(t) | 0.25 | 0.50 | 0.55 |
| Density matrix over all signals (quantum version of the row above) | 0.46 | 0.65 | 0.79 |
| Only clear winners | 0.90 | 0.83 | 0.77 |
| Mean-variance | 0.58 | 0.67 | 0.77 |
| Equal weights, no adaptivity | 0.76 | | |
| The public-crowd signal alone, no adaptivity | 1.43 | | |

All of them handle changing conditions on simulated markets. On real data most signals have no lasting edge, so there is little to
move weight to. The density matrix is matrix exponentiated gradient: the state is exp(G)/Z, the position in a signal is its coherence, and
with one signal it equals tanh. It beat its classical version at all three horizons, by little.

**Adapting to the present looks better.** Bet only where the crowd is at an extreme (score beyond one standard deviation), and shrink after
wild days. The score adds the position ratio of top traders against the public. Chosen from 10 variants on 2023 to 2026, then judged once
on 2022, never opened before. Top-trader data is missing for 2022, so there the public ratio is used alone.

| Period | Role | Net Sharpe | Net return per year on gross exposure | t |
|---|---|---|---|---|
| May 2023-Nov 2026 | chosen here | 2.21 | +90%, 27% drawdown | 4.2 |
| Feb-Dec 2022 | judge, opened once | 1.33 | +60%, 16% drawdown | 1.3 |

Positive through the LUNA and FTX crashes, but **not passed** either: t of 2 was required, and without the best 10 days 2022 is -31%.
This rule is what the [paper test](paper/README.md) runs. All public history is now used up, so only new days can decide.

## Collecting funding, hedged

Not HFT: positions last days to weeks. The income has a payer (traders who pay funding to stay long), so it does not depend on
guessing direction. Signal: mean funding of the past 7 days. Traded once a day.

**Spot long, future short, both on Binance.** 464 coins with a spot market, delisted ones included, 1x short. Returns are on all
capital: the spot plus half as much again as futures margin. 27 bp per open or close for both legs. Enter above 10% a year, leave
below 0%, at least $10M traded a day: the steadiest of 12 settings on 2023 and 2024.

| Period | Role | Net per year | At double costs | A day late | Worst day | Pairs held |
|---|---|---|---|---|---|---|
| 2023 | choose | +5.9% | +4.2% | +5.2% | -0.07% | 74 |
| 2024 | choose | +9.3% | +8.4% | +9.0% | -0.05% | 157 |
| 2025 | judge | +2.5%, t 4.7 | +0.9% | +2.0% | -0.20% | 82 |
| Jan-Nov 2026 | judge | +2.2%, t 4.1 | +1.1% | +0.9% | -0.27% | 20 |

**Real, and not worth doing now.** Every quarter since 2025 is positive. But the bar set before opening 2025 was about 4% a year, roughly
what cash earns without exchange risk, and it missed it twice. Holding only BTC and ETH this way, before costs: 5.3%, 8.3%, 3.3%,
1.8%. It pays when the market is greedy, and that shows in advance in the funding rate.

The first judge run gave -1.1% and +0.3%. That was a simulator error: delisted futures keep a frozen price in the archive, and the
simulator went on holding spot against them. Fixed for all years with the settings unchanged, so 2025 and 2026 were seen twice.
Not modelled: failure of the exchange, and the short leg being liquidated in a fast rise if margin is not topped up.

**Short on the exchange that pays more, long on the other.** Binance, Bybit and Hyperliquid, 15 bp per open or close, capital on both sides.
Settings chosen on June to December 2025 (+9.0% a year, t 6.4). Judged on 2026: **+1.7%, t 0.3, worst day -2.3%, and -2.0% at double costs. No.**
Funding brought in 11.8%, but price gaps between the exchanges took 6.5%. High funding is often a sign of such a gap: coin H closed
10 June 2026 at 0.096 on Binance and 0.192 on Bybit (checked in both archives) and closed the gap the next day against the position.

## Using one exchange to predict the other, Binance and Bybit, March 2026

This one is HFT. Trade archives of both exchanges, 40 ms delay between them. The best bid and ask are approximated by the last seller-
and buyer-initiated trades. A quote fills only when a trade goes through its price. On made-up data where one exchange leads by
0.5 s the test finds the lead, and without a lead it finds almost none (0.2 to 0.4 bp). Net bp per fill after 60 s, 2 bp maker fee, average
over coin-days:

| Quote distance | 12 coins of all sizes, 4 March | | 35 coin-days of the wildest coins | |
|---|---|---|---|---|
| | on Bybit | on Binance | on Bybit | on Binance |
| 4 bp | -4.4 | -2.4 | | |
| 8 bp | -3.6 | -1.7 | -4.5 | -2.2 |
| 15 bp | -2.2 | -0.1 | -4.3 | -1.4 |
| 30 bp | | | -3.8 | -0.3 |
| 60 bp | | | -1.6 | +0.3 (t 0.1) |

* **No.** Quotes here use the more cautious of the two exchanges' prices. That beats ignoring the other exchange by up to about 1 bp in most
  rows, less than the fee.
* On Binance the loss is close to the 2 bp fee. The zero-fee case got its own test, below.
* Cutting the delay from 40 to 5 ms gained 0.2 to 0.4 bp on Binance and 1 to 2 bp on Bybit. Still negative.
* Taking liquidity when the other exchange has moved (the 12 coins, 4 March): -4 to -18 bp per trade at every threshold. Two taker fees cost more than the move.
* Limits: five days of one month, and no real order books. It rules out a large edge, not a small one.

## The same at zero fees, April to November 2026

Suppose we had the best fee tier: 0 bp for resting orders. 16 dates (5th and 20th of each month), 10 coins a day drawn at random from the 100 most traded on
Binance, 152 usable coin-days. The rule and the pass mark were written down first.

**Simple test: passed, narrowly.** Quote on Binance 15 bp from the more cautious of both exchanges' prices, 40 ms between them, value after
60 s at the mid price: +1.33 bp per fill, t by date 2.8, 12 of 16 dates positive. At 4 bp: -0.8. At 30 bp: +4.5.

**Full simulation: failed.** Same days, with $100 orders, partial fills, position limits, exits by resting orders and, after a time limit, by crossing
the spread at 2 bp. All 24 settings lost at 20 ms reaction time, the best -0.84 bp per dollar traded. No setting deserved the
16 fresh dates reserved for it, so those stay unopened. The simple test gave away the exit for free and assumed a 5 ms reaction.

**Speed decides.** Quotes at 30 bp, exits at 15 bp, net per dollar traded, t by date in brackets:

| Reaction time | Using both exchanges | Binance alone |
|---|---|---|
| 1 ms | +1.5 bp (1.0) | +2.2 bp (1.4) |
| 5 ms | -0.2 bp (-0.3) | -0.5 bp (-1.1) |
| 20 ms | -0.8 bp (-1.8) | -1.4 bp (-2.4) |
| 50 ms | -1.2 bp (-2.5) | -1.9 bp (-2.3) |

* The 1 ms row is a hint, not a result: not significant, seen while searching, and as fine as the archive's own clock (1 ms on Binance).
* So a zero fee is not enough. It would take a zero fee **and** about 1 ms from trade to updated quote, next to the exchange.
* **Taking liquidity** when the other exchange has moved loses 3 to 8 bp per trade at 40 ms even with zero fees. The spread alone costs more than the move.
* On Bybit, following Binance with only 5 ms between them would earn up to +19 bp per trade, and at 40 ms most of it is gone. As far as we
  know the two run in Tokyo and Singapore, where light in a cable needs about 25 ms. Not reachable.

## Not tested, in order of promise

1. **Another exchange as predictor, with real order books** (`refgap`). The trade-only test above found no edge at base-tier fees.
   A recording from a server near both venues, plus a maker rebate, is what could change that. Hyperliquid was not part of that test.
   `mm collect` makes that recording and `mm join` prepares it for research.
2. **Quotes 100 bp wide on new listings**, on listings after December 2026. The best lead in this log. It needs a paper test, then real fills.
3. **Today's market.** All order-book results are from March 2024, the last month in the archive.

The one-off scripts behind this log are not in the repository. The method is described closely enough to repeat it.
