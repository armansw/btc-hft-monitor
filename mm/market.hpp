// Per-symbol market state and the feature vector handed to alphas.
#pragma once
#include "alpha.h"
#include "types.hpp"
struct Decay {  // sum that decays exponentially with time constant tau
  double v = 0; i64 t = 0;
  double at(i64 now, double tau) const { return v * std::exp(-double(now - t) / tau); }
  void add(i64 now, double tau, double d) { v = at(now, tau) + d; t = now; }
};
struct Ema {
  double v = 0; i64 t = 0;
  void add(i64 now, double tau, double x) {
    if (!t) v = x;
    else v += (1 - std::exp(-double(now - t) / tau)) * (x - v);
    t = now;
  }
};
// Top-of-book update: splice into depth, dropping levels it invalidates. dir: +1 bids, -1 asks.
inline void splice(Lvl* s, int& n, const Lvl& top, int dir) {
  Lvl keep[DEPTH]; int k = 0;
  for (int i = 0; i < n && k < DEPTH - 1; i++)
    if ((top.px - s[i].px) * dir > 0) keep[k++] = s[i];
  s[0] = top;
  std::copy_n(keep, k, s + 1);
  n = k + 1;
}

constexpr i64 DEPTH_LIFE = 2 * SEC;  // below the touch, levels not confirmed by a full book for this long are forgotten
struct Market {
  Lvl bid[DEPTH], ask[DEPTH];
  int nb = 0, na = 0;
  i64 first = 0, last = 0, xbook = 0, xfull = 0, ref_t = 0;
  double ref = 0, oracle = 0, funding = 0;
  Decay ofi, buy1, sell1, buy10, sell10;
  Ema avg1, avg10, basis, var, spread;
  double samp = 0; i64 samp_t = 0;

  bool ok() const { return nb && na && bid[0].px < ask[0].px; }
  double mid() const { return (bid[0].px + ask[0].px) / 2; }
  double sigma() const { return 1e4 * std::sqrt(var.v); }  // bp per sqrt(second)

  void touch(const Event& e) {
    Lvl b0 = bid[0], a0 = ask[0];
    bool had = ok();
    if (e.type == Ev::Book) {
      nb = e.nb; na = e.na; xfull = e.x;
      std::copy_n(e.bid, DEPTH, bid);
      std::copy_n(e.ask, DEPTH, ask);
    } else {
      if (e.x - xfull > DEPTH_LIFE) nb = e.nb ? 0 : std::min(nb, 1), na = e.na ? 0 : std::min(na, 1);
      if (e.nb) splice(bid, nb, e.bid[0], 1);
      if (e.na) splice(ask, na, e.ask[0], -1);
    }
    last = e.t; xbook = e.x;
    if (!ok()) return;
    if (!first) first = e.t;
    if (had) {
      double d = (bid[0].px >= b0.px ? bid[0].sz : 0) - (bid[0].px <= b0.px ? b0.sz : 0) -
                 (ask[0].px <= a0.px ? ask[0].sz : 0) + (ask[0].px >= a0.px ? a0.sz : 0);
      if (d) ofi.add(e.t, SEC, d / (bid[0].sz + ask[0].sz + b0.sz + a0.sz));
    }
    double m = mid();
    if (!samp_t) samp = m, samp_t = e.t;
    else if (e.t - samp_t >= SEC) {  // realized variance per second, 60 s memory
      double r = std::log(m / samp);
      var.add(e.t, 60 * SEC, r * r / (double(e.t - samp_t) / SEC));
      samp = m; samp_t = e.t;
    }
    avg1.add(e.t, SEC, m);
    avg10.add(e.t, 10 * SEC, m);
    spread.add(e.t, 60 * SEC, 1e4 * (ask[0].px - bid[0].px) / m);
  }
  // Returns false for events that must be ignored (older than the book we already hold).
  bool apply(const Event& e) {
    switch (e.type) {
      case Ev::Book: case Ev::Bbo:
        if (e.x < xbook) return false;
        touch(e);
        return ok();
      case Ev::Trade: {
        double q = e.bid[0].px * e.bid[0].sz;
        (e.side > 0 ? buy1 : sell1).add(e.t, SEC, q);
        (e.side > 0 ? buy10 : sell10).add(e.t, 10 * SEC, q);
        return ok();
      }
      case Ev::Ref: {
        double m = (e.bid[0].px + e.ask[0].px) / 2;
        // Same ticker does not guarantee same coin: ignore references that are not even close.
        if (ok() && std::abs(m / mid() - 1) > .05) { ref = 0; return false; }
        ref = m; ref_t = e.t;
        if (ok()) basis.add(e.t, 300 * SEC, std::log(ref / mid()));
        return ok();
      }
      case Ev::Gap: if (e.side < 0) last = 0; return false;  // stale until the next quote, so orders are pulled
      case Ev::Ctx: oracle = e.bid[0].px; funding = e.ask[0].px; return ok();
    }
    return false;
  }
  double refgap(i64 now) const {
    return ref && now - ref_t < 2 * SEC ? 1e4 * (std::log(ref / mid()) - basis.v) : 0;
  }
  double ret1() const { return 1e4 * (mid() / avg1.v - 1); }
  void features(i64 now, const Market* btc, mm_features& o) const {
    double m = mid(), sb = 0, sa = 0;
    for (int i = 0; i < nb; i++) sb += bid[i].sz;
    for (int i = 0; i < na; i++) sa += ask[i].sz;
    double b = bid[0].sz, a = ask[0].sz, spread = ask[0].px - bid[0].px;
    auto share = [&](const Decay& x, const Decay& y, double tau) {
      double p = x.at(now, tau), q = y.at(now, tau);
      return p + q > 1 ? (p - q) / (p + q) : 0;  // under $1 of decayed flow is no information
    };
    o.t = now; o.mid = m;
    double* f = o.f;
    f[F_IMB1] = (b - a) / (b + a);
    f[F_IMB5] = (sb - sa) / (sb + sa);
    f[F_MICRO] = 1e4 * spread * .5 * f[F_IMB1] / m;
    f[F_OFI] = std::clamp(ofi.at(now, SEC), -5., 5.);
    f[F_FLOW1] = share(buy1, sell1, SEC);
    f[F_FLOW10] = share(buy10, sell10, 10 * SEC);
    f[F_REFGAP] = refgap(now);
    f[F_RET1] = ret1();
    f[F_RET10] = 1e4 * (m / avg10.v - 1);
    f[F_BTC1] = btc && btc->ok() ? btc->ret1() : 0;
    f[F_BTCREF] = btc && btc->ok() ? btc->refgap(now) : 0;
    f[F_FUNDING] = 1e4 * funding;
    f[F_PREMIUM] = oracle ? 1e4 * (m / oracle - 1) : 0;
    f[F_SPREAD] = 1e4 * spread / m;
    f[F_SIGMA] = sigma();
  }
};
