/* Alpha plugin ABI. This is the only thing an alpha author has to know.
 *
 * An alpha predicts the mid price move over the next few seconds, in basis points.
 * The platform does the rest: quoting, inventory, queueing, risk, execution.
 *
 *   cc -O2 -shared -fPIC -I mm -o my_alpha.so my_alpha.c      (any language with C exports works)
 *   ./mm/mm backtest day1.mmr --alpha ./my_alpha.so
 *
 * No code at all: a JSON file of linear weights is also an alpha. See alphas/ and research.py.
 * predict() runs on the trading thread. Do not block, allocate heavily or read clocks:
 * use f->t so that backtests stay deterministic.
 */
#ifndef MM_ALPHA_H
#define MM_ALPHA_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define MM_ABI 1
/* Order is part of the ABI. Units are basis points unless noted. */
enum {
  F_IMB1,      /* touch size imbalance, -1..1 */
  F_IMB5,      /* 5-level size imbalance, -1..1 */
  F_MICRO,     /* microprice minus mid */
  F_OFI,       /* order-flow imbalance at the touch, 1 s decay, unitless */
  F_FLOW1,     /* signed aggressor volume share, 1 s decay, -1..1 */
  F_FLOW10,    /* same, 10 s decay */
  F_REFGAP,    /* reference venue mid vs our mid, slow basis removed */
  F_RET1,      /* mid minus its 1 s average */
  F_RET10,     /* mid minus its 10 s average */
  F_BTC1,      /* BTC mid minus its 1 s average, same venue */
  F_BTCREF,    /* BTC reference gap */
  F_FUNDING,   /* funding rate per interval: hourly on Hyperliquid, usually 8 h on Binance */
  F_PREMIUM,   /* mid vs oracle */
  F_SPREAD,    /* quoted spread */
  F_SIGMA,     /* 1-second volatility */
  F_COUNT
};
typedef struct { int64_t t; double mid; double f[F_COUNT]; } mm_features;
typedef struct {
  double pred_bp;     /* expected mid move */
  double width_mult;  /* scales the quoted width, 1 = default */
  int quote_bid, quote_ask;
} mm_signal; /* arrives pre-filled with 0, 1, 1, 1 */

int mm_abi(void);                                              /* return MM_ABI */
void* mm_create(const char* symbol);                           /* one instance per symbol */
void mm_predict(void* self, const mm_features* in, mm_signal* out);
void mm_destroy(void* self);
#ifdef __cplusplus
}
#endif
#endif
