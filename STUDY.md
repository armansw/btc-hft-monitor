# BTC order-flow experiment

Run make check and make research with GCC, Python 3 and NumPy. The native monitor dependencies are only needed to collect new data. Run python3 audit.py holdout.txt archive.sqlite after building core for an independent check of the original paper policy. The archive tracks completed replays only. It cannot recover live orders.

## Experimental design

The C++ feature extractor applies the original freshness, spread, divergence and warm-up gates. It samples at most once per 250 ms. Per venue it uses touch-size imbalance, normalized signed bid and ask changes and midpoint change in basis points. The last two use 100 ms exponential decay. This measures changes to displayed liquidity, which can include cancellations. It does not identify actual aggressor trades.

The Python model regresses 250 ms midpoint changes in basis points on these nine inputs with a fixed ridge penalty of 10 and zero intercept. Fit on sample.txt and native.txt separately labeled and pooled. Test on a new two-minute capture in holdout.txt. Each label uses the first target update 250–350 ms after a decision. There is no interpolation. Compare the current midpoint, the original model and the flow forecast on identical rows.

## Cost sensitivity

For each nonzero forecast, simulate crossing the target spread in the predicted direction and closing 250 ms later. Apply the same scenario delay to both legs. Use the first subsequent quote within 100 ms of each delayed time and require displayed size of at least 0.001 BTC on each relevant side. Forced mean is a diagnostic of trading every priced prediction. Above-fee counts use an optimistic threshold of twice the one-way fee before spread. These scenarios are independent and can overlap. No portfolio returns or actual fills are implied.

Fee assumptions use the published base perpetual taker rate and a higher sensitivity case. See https://hyperliquid.gitbook.io/hyperliquid-docs/trading/fees . Confirm account-specific rates before use. No funding, impact or queue modeling. Latency scenarios are assumptions. Local timestamps are admission times, not exchange timestamps. Missing updates may bias the selected sample. A short capture cannot establish stability across regimes. The model remains offline and never changes the order path.
