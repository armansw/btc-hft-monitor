// Artificial markets for testing the machinery. Results on this data say nothing about real markets.
// A hidden efficient price moves; the reference venue shows it immediately, the traded book
// follows with `lag` seconds (0 = no exploitable signal). A fraction of takers are informed,
// and every trade moves the hidden price by `impact` bp: high impact makes naive quoting lose.
#pragma once
#include "record.hpp"
#include <random>
inline void synth(const string& path, u64 seed, double seconds, double lag, int n, double impact) {
  std::mt19937_64 g(seed);
  auto N = [&] { return std::normal_distribution<>()(g); };
  auto U = [&] { return std::uniform_real_distribution<>()(g); };
  vector<Sym> syms;
  struct S { double p, q, spread, flow; };
  vector<S> st;
  for (int i = 0; i < n; i++) {
    double px = i ? std::exp(std::uniform_real_distribution<>(-4, 6)(g)) : 90000;
    syms.push_back({i ? "SYN" + std::to_string(i) : "BTC", "REF" + std::to_string(i), i,
                    std::clamp(int(std::log10(px)) + 1, 0, 5), 1e7});
    st.push_back({px, px, i ? 4 + 8 * U() : 1, .3 + U()});
  }
  Writer w(path, syms);
  const i64 t0 = (1700000000LL + i64(seed) * 86400) * SEC, step = 100 * MS;
  const double sig = 1.2e-4 * std::sqrt(.1);  // 1.2 bp per sqrt(second)
  for (i64 k = 0; k < i64(seconds * 10); k++) {
    double common = N() * sig * .7;
    for (int i = 0; i < n; i++) {
      auto& s = st[i];
      i64 t = t0 + k * step + i * 50;
      Event e;
      e.t = t; e.x = t - 100 * MS; e.sym = uint16_t(i);
      s.p *= std::exp(common + N() * sig * .7);
      s.q += lag > 0 ? (s.p - s.q) * (1 - std::exp(-.1 / lag)) : s.p - s.q;
      if (k % 2 == 0) {
        e.type = Ev::Ref; e.nb = e.na = 1;
        e.bid[0] = {s.p * .99999, 1}; e.ask[0] = {s.p * 1.00001, 1};
        w.write(e);
      }
      if (k % 3 == i % 3) {
        e.type = Ev::Book; e.nb = e.na = DEPTH;
        int d = syms[i].sz_dec;
        double tk = tick(s.q, d);
        double b = round_px(s.q * (1 - s.spread / 2e4), d, -1), a = round_px(s.q * (1 + s.spread / 2e4), d, 1);
        if (a <= b) a = b + tk;
        for (int l = 0; l < DEPTH; l++) {
          e.bid[l] = {round_px(b - l * tk, d, -1), std::max(1 / pow10i(d), round_sz((100 + 900 * U()) / s.q, d))};
          e.ask[l] = {round_px(a + l * tk, d, 1), std::max(1 / pow10i(d), round_sz((100 + 900 * U()) / s.q, d))};
        }
        w.write(e);
      }
      if (U() < s.flow * .1) {
        double gap = 1e4 * (s.p / s.q - 1);
        bool informed = U() < .2 && std::abs(gap) > s.spread / 2;
        e.type = Ev::Trade; e.nb = 1; e.na = 0; e.t++;
        e.side = informed ? (gap > 0 ? 1 : -1) : (U() < .5 ? 1 : -1);
        double hw = s.spread / 2e4 + (U() < .3 ? tick(s.q, syms[i].sz_dec) / s.q : 0);
        e.bid[0] = {round_px(s.q * (1 + e.side * hw), syms[i].sz_dec, e.side),
                    std::max(1 / pow10i(syms[i].sz_dec), round_sz(std::exp(4 + 1.5 * N()) / s.q, syms[i].sz_dec))};
        w.write(e);
        s.p *= std::exp(e.side * impact / 1e4);
      }
      if (k % 600 == 0) {
        e.type = Ev::Ctx; e.nb = e.na = 1; e.side = 0; e.t = t + 2;
        e.bid[0] = {s.p, s.p}; e.ask[0] = {1e-5, 0};
        w.write(e);
      }
    }
  }
}
