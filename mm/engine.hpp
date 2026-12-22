// The trading engine. Identical code runs in backtest, paper and live: it only sees
// Events and Reports coming in and a Gateway going out, and takes time from them.
#pragma once
#include "alpha.hpp"
#include "market.hpp"
#include <cstdio>
#include <deque>

struct Slot {  // one resting order per symbol and side, plus one flatten order
  // Draining: the order is gone but `rem` says fills are still on their way to us.
  enum St : uint8_t { Free, Sending, Live, Canceling, Draining } st = Free;
  u64 id = 0;
  int side = 0;
  double px = 0, left = 0, rem = 0;
  i64 since = 0, asked = 0;
};
constexpr i64 MARK_H[3] = {SEC, 5 * SEC, 30 * SEC};
struct Stats {
  int fills = 0, orders = 0, cancels = 0, rejects = 0;
  double volume = 0, fees = 0, funding = 0, spread_usd = 0;  // spread_usd: edge vs mid at fill time
  double mark_usd[3]{}, mark_vol[3]{};                       // edge vs mid 1/5/30 s after the fill
};
struct Book {  // everything we hold for one symbol
  Market mkt;
  Slot slot[3];
  double pos = 0, cash = 0, inherited = 0;  // inherited: position from before this session, not yet valued
  Stats st;
  i64 backoff = 0, bench = 0, last_fill = 0, settle = 0;
  double rate = 0;
  int rejects = 0;
  double edge_n = 0, edge_sum = 0, edge_sq = 0;  // net bp per fill at 30 s, for benching
};

struct Engine {
  Config cfg;
  vector<Sym> syms;
  vector<Book> book;
  vector<bool> trades;  // false: data only, e.g. BTC as market factor
  vector<std::unique_ptr<Alpha>> alpha;
  Gateway& gw;
  bool own_in_book = false;  // live only: the public book contains our own orders
  FILE* journal = nullptr;
  int btc = -1;
  i64 now = 0, start = 0, timer = 0;
  u64 next_id = 1;
  bool halted = false, stopping = false;  // halted: pull quotes and flatten. stopping: pull quotes only
  string halt_reason;
  double requests_left, tokens = 0, token_cap = 1, account_loss = 0;
  i64 token_t = 0;
  int warnings = 0;
  struct Mark { i64 due; int sym, side, h; double px, sz; };
  std::deque<Mark> marks[3];

  Engine(Config c, vector<Sym> s, vector<std::unique_ptr<Alpha>> a, Gateway& g)
      : cfg(c), syms(std::move(s)), book(syms.size()), alpha(std::move(a)), gw(g), requests_left(c.request_budget) {
    for (size_t i = 0; i < syms.size(); i++) if (syms[i].is_btc()) btc = int(i);
    for (auto& x : syms) trades.push_back(cfg.trades(x.name));
    tokens = token_cap = double(2 * syms.size());  // room for one quote pair per symbol at start
  }

  // ---- accounting
  double equity() const {
    double e = 0;
    for (auto& b : book) e += b.cash + (b.pos ? b.pos * b.mkt.mid() : 0);
    return e;
  }
  double close_cost() const {  // what flattening right now would cost: half spread plus taker fee
    double c = 0;
    for (auto& b : book) if (b.pos && b.mkt.ok())
      c += std::abs(b.pos) * ((b.mkt.ask[0].px - b.mkt.bid[0].px) / 2 + b.mkt.mid() * cfg.taker_bp / 1e4);
    return c;
  }
  // Worst case gross/net if every open order (plus an optional extra one) fills.
  struct Exposure { double gross = 0, up = 0, down = 0; };
  Exposure exposure(int xs = -1, int side = 0, double sz = 0) const {
    Exposure e;
    for (size_t i = 0; i < book.size(); i++) {
      auto& b = book[i];
      double hi = b.pos, lo = b.pos;
      for (auto& s : b.slot) if (s.st != Slot::Free) (s.side > 0 ? hi : lo) += s.side * s.left;
      if (int(i) == xs) (side > 0 ? hi : lo) += side * sz;
      if (!hi && !lo) continue;
      double m = b.mkt.mid();
      e.gross += std::max(std::abs(hi), std::abs(lo)) * m;
      e.up += hi * m; e.down += lo * m;
    }
    return e;
  }

  void log(const char* what, int s, u64 id, int side, double px, double sz, double x = 0) {
    if (journal) fprintf(journal, "%lld,%s,%s,%llu,%d,%.10g,%.10g,%.6f\n", (long long)now, what,
                         s < 0 ? "-" : syms[s].name.c_str(), (unsigned long long)id, side, px, sz, x);
  }
  void warn(const string& m) {
    warnings++;
    fprintf(stderr, "WARN %s\n", m.c_str());
  }
  void halt(const string& why) {
    if (halted) return;
    halted = true; halt_reason = why;
    warn("HALT: " + why);
    log("HALT", -1, 0, 0, 0, 0);
    for (size_t i = 0; i < book.size(); i++) cancel_all(int(i));
  }

  // ---- order plumbing
  void cancel(int s, Slot& o) {
    if (o.st != Slot::Live) return;  // unacknowledged orders are cancelled once their fate is known
    o.st = Slot::Canceling; o.since = o.asked = now;
    book[s].st.cancels++;
    log("CANCEL", s, o.id, o.side, o.px, o.left);
    gw.cancel(s, o.id);
  }
  void cancel_all(int s) { for (int i = 0; i < 2; i++) cancel(s, book[s].slot[i]); }
  void place(int s, int k, int side, double px, double sz, bool ioc) {
    Slot& o = book[s].slot[k];
    o = {Slot::Sending, next_id++, side, px, sz, 0, now, now};
    book[s].st.orders++;
    requests_left--; tokens--;
    log(ioc ? "FLATTEN" : "NEW", s, o.id, side, px, sz);
    gw.place({o.id, s, side, px, sz, ioc});
  }
  void on_report(const Report& r) {
    now = std::max(now, r.t);
    Book& b = book[r.sym];
    Slot* o = nullptr;
    for (auto& s : b.slot) if (s.st != Slot::Free && s.id == r.id) o = &s;
    const double eps = 1e-9;
    if (r.kind == Report::Fill) {  // positions follow fills even when the slot is already gone
      b.pos += r.side * r.sz;
      if (std::abs(b.pos) < eps) b.pos = 0;
      b.cash -= r.side * r.sz * r.px + r.fee;
      double m = b.mkt.ok() ? b.mkt.mid() : r.px;
      b.st.fills++; b.st.volume += r.sz * r.px; b.st.fees += r.fee;
      requests_left += r.sz * r.px;
      b.st.spread_usd += r.side * r.sz * (m - r.px);
      b.last_fill = now;
      for (int h = 0; h < 3; h++) marks[h].push_back({now + MARK_H[h], r.sym, r.side, h, r.px, r.sz});
      log("FILL", r.sym, r.id, r.side, r.px, r.sz, r.fee);
      if (o) {
        o->left -= r.sz;
        if (o->left < eps || (o->st == Slot::Draining && o->left <= o->rem + eps)) *o = {};
      }
      return;
    }
    if (!o) return;
    if (r.kind == Report::Ack) {
      if (o->st == Slot::Sending) o->st = Slot::Live, o->since = now;
      b.rejects = 0;
      if ((halted || stopping) && o->st == Slot::Live) cancel(r.sym, *o);
    } else if (r.kind == Report::Open) {
      if (o->st != Slot::Draining) o->st = Slot::Live, o->since = now;
      if (halted || stopping) cancel(r.sym, *o);
    } else if (r.kind == Report::Reject) {
      b.st.rejects++; b.rejects++;
      b.backoff = now + std::min<i64>(60 * SEC, 200 * MS << std::min(b.rejects, 9));
      log("REJECT", r.sym, r.id, o->side, o->px, o->left);
      *o = {};
    } else {
      log("DONE", r.sym, r.id, o->side, o->px, r.sz);
      if (o->left <= r.sz + eps) *o = {};
      else o->st = Slot::Draining, o->rem = r.sz, o->since = now;
    }
  }
  // The order session dropped: whatever we believed about open orders is now a guess. Ask about each one.
  void on_disconnect(i64 t) {
    now = std::max(now, t);
    for (auto& b : book) for (auto& o : b.slot)
      if (o.st == Slot::Live || o.st == Slot::Sending) o.st = Slot::Canceling, o.since = o.asked = now;
  }
  // Exchange is the source of truth. Called by the live gateway after repeated disagreement.
  void adopt_position(int s, double pos) {
    Book& b = book[s];
    warn("position mismatch " + syms[s].name + " local " + wire(b.pos) + " exchange " + wire(pos));
    log("ADOPT", s, 0, 0, b.mkt.ok() ? b.mkt.mid() : 0, pos);
    b.cash -= (pos - b.pos) * (b.mkt.ok() ? b.mkt.mid() : 0);
    b.pos = pos;
  }

  // ---- market data
  void on_event(const Event& e) {
    now = std::max(now, e.t);
    if (!start) start = now;
    settle_marks();
    Book& b = book[e.sym];
    bool usable = b.mkt.apply(e);
    if (b.inherited && b.mkt.ok()) b.cash -= b.inherited * b.mkt.mid(), b.inherited = 0;
    if (e.type == Ev::Ctx && b.mkt.ok()) {  // funding: longs pay when positive, at the rate last seen before settlement
      i64 next = e.ask[0].sz ? i64(e.ask[0].sz) : (e.t / (3600 * SEC) + 1) * 3600;
      if (b.settle && next > b.settle && b.pos) {
        double f = b.pos * e.bid[0].px * b.rate;
        b.cash -= f; b.st.funding += f;
      }
      b.settle = next; b.rate = e.ask[0].px;
    }
    if (usable && e.type != Ev::Ctx) quote(e.sym);
    if (now - timer >= 100 * MS) on_timer(now);
  }
  void settle_marks() {
    for (int h = 0; h < 3; h++)
      while (!marks[h].empty() && marks[h].front().due <= now) {
        Mark m = marks[h].front(); marks[h].pop_front();
        Book& b = book[m.sym];
        if (!b.mkt.ok()) continue;
        double edge = m.side * m.sz * (b.mkt.mid() - m.px), vol = m.sz * m.px;
        b.st.mark_usd[h] += edge; b.st.mark_vol[h] += vol;
        if (h == 2) {  // after enough fills, stop quoting symbols where we are the sucker
          double bp = 1e4 * edge / vol - cfg.maker_bp;
          b.edge_n++; b.edge_sum += bp; b.edge_sq += bp * bp;
          if (cfg.bench_fills && b.edge_n >= cfg.bench_fills) {
            double mean = b.edge_sum / b.edge_n, var = b.edge_sq / b.edge_n - mean * mean;
            if (mean + 1.5 * std::sqrt(var / b.edge_n) < 0) {
              b.bench = now + i64(cfg.bench_s * SEC);
              log("BENCH", m.sym, 0, 0, 0, 0, mean);
              b.edge_n = b.edge_sum = b.edge_sq = 0;
            } else if (b.edge_n >= 4 * cfg.bench_fills) b.edge_n /= 2, b.edge_sum /= 2, b.edge_sq /= 2;
          }
        }
      }
  }
  void on_timer(i64 t) {
    now = std::max(now, t);
    timer = now;
    if (!token_t) token_t = now;
    double rate = std::min(cfg.orders_per_min, std::max(0., requests_left) / (std::max(.1, cfg.pace_h) * 60));
    token_cap = std::max(2., rate / 2);  // at most 30 s worth of burst
    tokens = std::min(token_cap, tokens + rate * double(now - token_t) / (60 * SEC));
    token_t = now;
    double loss = std::max(-equity(), account_loss);
    if (loss >= cfg.max_loss_usd) halt("loss limit, down $" + wire(std::round(loss * 100) / 100));
    for (size_t i = 0; i < book.size(); i++) {
      Book& b = book[i];
      if (!fresh(b.mkt)) cancel_all(int(i));
      for (auto& o : b.slot) {
        if (o.st == Slot::Draining && now - o.since > 15 * SEC) {
          warn("fill never arrived for " + syms[i].name + ", waiting for position reconciliation");
          o = {};
        } else if ((o.st == Slot::Sending || o.st == Slot::Canceling) && now - o.asked > 5 * SEC) {
          o.asked = now;
          gw.query(int(i), o.id);
        }
      }
      if (halted) flatten(int(i));
    }
  }
  bool fresh(const Market& m) const { return m.ok() && now - m.last <= i64(cfg.stale_ms * MS); }
  void flatten(int s) {
    Book& b = book[s];
    if (!b.pos || b.slot[0].st || b.slot[1].st || b.slot[2].st || now < b.backoff || !fresh(b.mkt)) return;
    int side = b.pos > 0 ? -1 : 1;
    double px = (side > 0 ? b.mkt.ask[0].px : b.mkt.bid[0].px) * (1 + side * .005);
    double sz = round_sz(std::abs(b.pos), syms[s]);
    b.backoff = now + 2 * SEC;
    if (sz > 0) place(s, 2, side, round_px(px, syms[s], side), sz, true);
  }
  bool no_orders() const {
    for (auto& b : book) for (auto& s : b.slot) if (s.st) return false;
    return true;
  }
  bool flat() const {
    for (auto& b : book) if (b.pos) return false;
    return no_orders();
  }

  // ---- quoting
  void quote(int s) {
    Book& b = book[s];
    const Market& m = b.mkt;
    double sig = m.sigma();
    if (halted || stopping || !fresh(m) || now - m.first < i64(cfg.warmup_s * SEC) || sig > cfg.max_sigma_bp || sig <= 0)
      return cancel_all(s);
    // Benched or tight symbols are not worth scarce requests; they only work off an existing position.
    bool reduce_only = !trades[size_t(s)] || now < b.bench || m.spread.v < cfg.min_spread_bp;
    if (reduce_only && !b.pos) return cancel_all(s);
    mm_features f;
    m.features(now, btc >= 0 ? &book[btc].mkt : nullptr, f);
    mm_signal g{0, 1, 1, 1};
    alpha[s]->predict(f, g);
    if (!std::isfinite(g.pred_bp) || !(g.width_mult > 0)) return halt("alpha returned garbage on " + syms[s].name);

    double mid = m.mid(), best[2] = {m.bid[0].px, m.ask[0].px};
    if (own_in_book)  // never penny-jump ourselves
      for (int k = 0; k < 2; k++) {
        const Lvl* l = k ? m.ask : m.bid;
        const Slot& o = b.slot[k];
        if (o.st && o.px == l[0].px && l[0].sz <= o.left * 1.0001 && (k ? m.na : m.nb) > 1) best[k] = l[1].px;
      }
    double half = cfg.maker_bp + std::max(cfg.min_edge_bp, cfg.vol_mult * sig * std::sqrt(cfg.horizon_s)) * g.width_mult;
    Exposure ex = exposure();
    double net = 0;
    for (auto& x : book) if (x.pos) net += x.pos * x.mkt.mid();
    double inv = b.pos * mid / cfg.max_pos_usd * cfg.skew + net / cfg.max_net_usd * cfg.net_skew;
    double fair = g.pred_bp - std::clamp(inv, -2., 2.) * half;  // bp from mid, inventory shifts both quotes
    const Sym& y = syms[s];
    double tk = tick(mid, y);
    double scarce = 1 - std::clamp(tokens / token_cap, 0., 1.);  // short on requests: chase the price less
    for (int k = 0; k < 2; k++) {
      int side = k ? -1 : 1;
      Slot& o = b.slot[k];
      double px = mid * (1 + (fair - side * half) / 1e4);
      // Improve the best price by at most one tick: paying more buys no extra priority.
      double cap = best[k] + side * tk;
      if (side * (px - cap) > 0) px = cap;
      double lim = k ? m.bid[0].px + tk : m.ask[0].px - tk;  // stay passive
      if (side * (px - lim) > 0) px = lim;
      px = round_px(px, y, -side);
      double sz = round_sz(cfg.quote_usd / px, y);
      if (sz * px < y.min_usd * 1.05) sz = round_sz(y.min_usd * 1.05 / px, y, 1);  // venue minimum order value
      bool reducing = b.pos * side < 0;
      bool want = (k ? g.quote_ask : g.quote_bid) && (!reduce_only || reducing) &&
                  (reducing || (std::abs(b.pos) + sz) * px <= cfg.max_pos_usd);
      if (o.st == Slot::Live) {
        double drift = side * (o.px - px) / mid * 1e4;  // >0: resting price is now too generous
        if (!want || drift > cfg.tol_bp * (1 + scarce) || drift < -cfg.tol_bp * (2 + 8 * scarce)) cancel(s, o);
      } else if (o.st == Slot::Free && want && now >= b.backoff && tokens >= 1 && requests_left >= 1 &&
                 !b.slot[2].st && px > 0 && (reducing || sz * px <= cfg.max_pos_usd)) {
        Exposure w = exposure(s, side, sz);
        bool ok = (w.gross <= cfg.max_gross_usd || w.gross <= ex.gross) &&
                  (side > 0 ? w.up <= cfg.max_net_usd : w.down >= -cfg.max_net_usd);
        if (ok || (reducing && std::abs(b.pos) >= sz)) {
          place(s, k, side, px, sz, false);
          ex = exposure();
        }
      }
    }
  }

  // ---- reporting
  Json report() const {
    Json out, per = Json::array();
    Stats t;
    for (size_t i = 0; i < book.size(); i++) {
      auto& b = book[i];
      auto& s = b.st;
      t.fills += s.fills; t.orders += s.orders; t.cancels += s.cancels; t.rejects += s.rejects;
      t.volume += s.volume; t.fees += s.fees; t.funding += s.funding; t.spread_usd += s.spread_usd;
      for (int h = 0; h < 3; h++) t.mark_usd[h] += s.mark_usd[h], t.mark_vol[h] += s.mark_vol[h];
      if (!s.orders && !b.pos) continue;
      double pnl = b.cash + (b.pos ? b.pos * b.mkt.mid() : 0);
      per.push_back({{"symbol", syms[i].name}, {"pnl_usd", pnl}, {"fills", s.fills}, {"volume_usd", s.volume},
                     {"position", b.pos}, {"markout30_bp", s.mark_vol[2] ? 1e4 * s.mark_usd[2] / s.mark_vol[2] : 0.},
                     {"benched", now < b.bench}});
    }
    auto bp = [](double usd, double vol) { return vol ? 1e4 * usd / vol : 0.; };
    double eq = equity(), cc = close_cost();
    Exposure x = exposure();
    out = {{"seconds", double(now - start) / SEC}, {"pnl_mid_usd", eq}, {"pnl_liquidated_usd", eq - cc},
           {"fills", t.fills}, {"orders", t.orders}, {"cancels", t.cancels}, {"rejects", t.rejects},
           {"volume_usd", t.volume}, {"fees_usd", t.fees}, {"funding_paid_usd", t.funding},
           {"spread_at_fill_bp", bp(t.spread_usd, t.volume)}, {"markout_1s_bp", bp(t.mark_usd[0], t.mark_vol[0])},
           {"markout_5s_bp", bp(t.mark_usd[1], t.mark_vol[1])}, {"markout_30s_bp", bp(t.mark_usd[2], t.mark_vol[2])},
           {"worst_gross_usd", x.gross}, {"requests_left", requests_left}, {"halted", halted},
           {"halt_reason", halt_reason}, {"warnings", warnings}, {"symbols", per}};
    return out;
  }
};
