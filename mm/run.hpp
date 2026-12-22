// Offline runs: backtest and feature export.
#pragma once
#include "engine.hpp"
#include "record.hpp"
#include "sim.hpp"
inline Json backtest(Reader& in, const Config& cfg, const string& alpha, FILE* journal, double block_s) {
  Sim sim(cfg, in.syms.size());
  Engine eng(cfg, in.syms, load_alpha(alpha, in.syms), sim);
  eng.journal = journal;
  Event e;
  Json curve = Json::array();
  i64 next = 0, events = 0;
  double peak = 0, dd = 0;
  // Value the book as if it had to be liquidated now, so parked inventory cannot flatter a block.
  auto value = [&] { return eng.equity() - eng.close_cost(); };
  while (in.next(e)) {
    events++;
    sim.on_event(e);
    for (size_t i = 0; i < sim.out.size(); i++) eng.on_report(sim.out[i]);
    sim.out.clear();
    eng.on_event(e);
    if (!next) next = e.t + i64(block_s * SEC);
    while (e.t >= next) {
      double v = value();
      curve.push_back(v);
      peak = std::max(peak, v); dd = std::max(dd, peak - v);
      next += i64(block_s * SEC);
    }
  }
  if (!events) throw std::runtime_error("empty capture");
  curve.push_back(value());
  Json r = eng.report();
  r["events"] = events; r["curve"] = curve; r["max_drawdown_usd"] = std::max(dd, peak - value());
  r["block_s"] = block_s; r["alpha"] = alpha;
  r["first_t"] = double(eng.start) / SEC;
  return r;
}
// Rows of float64: t, symbol index, mid, features. One row per symbol per second, on book updates.
inline void export_features(Reader& in, FILE* out) {
  vector<Market> m(in.syms.size());
  vector<i64> next(m.size());
  int btc = -1;
  for (size_t i = 0; i < m.size(); i++) if (in.syms[i].name == "BTC") btc = int(i);
  Event e;
  while (in.next(e)) {
    Market& k = m[e.sym];
    if (!k.apply(e) || e.t - k.first < 60 * SEC || e.t < next[e.sym]) continue;
    if (e.type != Ev::Book && e.type != Ev::Bbo) continue;
    next[e.sym] = e.t + SEC;
    mm_features f;
    k.features(e.t, btc >= 0 ? &m[btc] : nullptr, f);
    double row[3 + F_COUNT] = {double(e.t) / SEC, double(e.sym), f.mid};
    std::copy_n(f.f, F_COUNT, row + 3);
    if (fwrite(row, sizeof row, 1, out) != 1) throw std::runtime_error("feature write failed");
  }
}
