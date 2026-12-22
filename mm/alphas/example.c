/* Smallest useful alpha: lean towards the reference venue, stand aside when the tape is one-sided. */
#include "alpha.h"
#include <math.h>
#include <stdlib.h>
typedef struct { double smooth; int64_t t; } state;

int mm_abi(void) { return MM_ABI; }
void* mm_create(const char* symbol) { (void)symbol; return calloc(1, sizeof(state)); }
void mm_destroy(void* s) { free(s); }

void mm_predict(void* self, const mm_features* in, mm_signal* out) {
  state* s = self;
  double dt = s->t ? (in->t - s->t) / 1e6 : 0;
  s->smooth += (1 - exp(-dt / 0.5)) * (in->f[F_REFGAP] - s->smooth);  /* 0.5 s smoothing */
  s->t = in->t;
  out->pred_bp = 0.5 * s->smooth + 0.3 * in->f[F_MICRO];
  if (in->f[F_FLOW1] < -0.95 && in->f[F_OFI] < -1) out->quote_bid = 0;
  if (in->f[F_FLOW1] > 0.95 && in->f[F_OFI] > 1) out->quote_ask = 0;
}
