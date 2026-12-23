// Pessimistic exchange simulator behind the same Gateway interface as the live venue.
//
// * Every order and cancel takes one full round trip (rtt_ms) before it has any effect.
// * New orders join the back of the displayed queue. The queue ahead shrinks by trades, and is never
//   longer than the size displayed at our price. Any smaller cancellation ahead of us is not credited.
// * A trade through our price, or a book that crosses it, fills us completely. That is
//   exactly the adverse fill a maker gets in reality.
// * Trades fill at most their printed size. We never move the market or attract flow.
#pragma once
#include "market.hpp"
#include <deque>
struct Sim : Gateway {
  // shown: size last displayed at our price. traded: volume printed there since then.
  struct Rest { Order o; double ahead = 0; i64 since = 0; double shown = 0, traded = 0; };
  struct Msg { i64 due; bool is_cancel; Order o; };
  // born: when the best bid and ask last improved, so that everybody had to queue there anew.
  struct Top { Lvl bid[DEPTH], ask[DEPTH]; int nb = 0, na = 0; i64 x = 0, full = 0, born[2] = {-SEC, -SEC}; };
  Config cfg;
  vector<Top> top;
  vector<vector<Rest>> rest;
  std::deque<Msg> wire_q;  // constant latency keeps this sorted
  vector<Report> out;
  i64 now = 0;
  Sim(const Config& c, size_t n) : cfg(c), top(n), rest(n) {}

  void place(const Order& o) override { wire_q.push_back({now + i64(cfg.rtt_ms * MS), false, o}); }
  void cancel(int s, u64 id) override { wire_q.push_back({now + i64(cfg.rtt_ms * MS), true, {id, s}}); }
  void query(int, u64) override {}  // nothing is ever lost here

  void emit(Report::Kind k, const Order& o, double px, double sz, double fee_bp = 0) {
    out.push_back({k, o.id, o.sym, o.side, px, sz, sz * px * fee_bp / 1e4, now});
  }
  void arrive(const Msg& m) {
    const Order& o = m.o;
    auto& r = rest[o.sym];
    Top& t = top[o.sym];
    if (m.is_cancel) {
      auto it = std::find_if(r.begin(), r.end(), [&](auto& x) { return x.o.id == o.id; });
      if (it == r.end()) return;  // already filled: the fill report settled it
      emit(Report::Done, it->o, it->o.px, it->o.sz);
      r.erase(it);
      return;
    }
    Lvl* opp = o.side > 0 ? t.ask : t.bid;
    int n = o.side > 0 ? t.na : t.nb;
    if (o.ioc) {
      double left = o.sz;
      for (int i = 0; i < n && left > 1e-12 && o.side * (o.px - opp[i].px) >= 0; i++) {
        double q = std::min(left, opp[i].sz);
        emit(Report::Fill, o, opp[i].px, q, cfg.taker_bp);
        left -= q;
      }
      emit(Report::Done, o, o.px, std::max(0., left));
      return;
    }
    if (!n || o.side * (o.px - opp[0].px) >= 0) return emit(Report::Reject, o, o.px, o.sz);  // post-only
    Rest x{o, 0, now, 0, 0};
    const Lvl* own = o.side > 0 ? t.bid : t.ask;
    int depth = o.side > 0 ? t.nb : t.na;
    for (int i = 0; i < depth; i++) if (own[i].px == o.px) x.ahead = own[i].sz;
    if (depth && own[0].px == o.px && m.due - t.born[o.side < 0] <= 2 * MS) x.ahead *= 1 - std::min(1., cfg.queue_front);
    // Deeper than we can see: the queue is unknown, so only a trade through the price fills us.
    if (depth && o.side * (own[depth - 1].px - o.px) > 0) x.ahead = 1e300;
    r.push_back(x);
    emit(Report::Ack, o, o.px, o.sz);
  }
  void fill(vector<Rest>& r, size_t& i, double q) {
    emit(Report::Fill, r[i].o, r[i].o.px, q, cfg.maker_bp);
    if ((r[i].o.sz -= q) < 1e-9) r.erase(r.begin() + long(i));
    else i++;
  }
  // Must run before the engine sees `e`. Reports accumulate in `out`.
  void on_event(const Event& e) {
    now = std::max(now, e.t);
    while (!wire_q.empty() && wire_q.front().due <= now) {
      Msg m = wire_q.front(); wire_q.pop_front();
      arrive(m);
    }
    auto& r = rest[e.sym];
    if (e.type == Ev::Trade) {
      double px = e.bid[0].px, sz = e.bid[0].sz;
      for (size_t i = 0; i < r.size();) {
        double through = r[i].o.side * (r[i].o.px - px);
        if (r[i].o.side == e.side || through < 0) { i++; continue; }
        if (through > 0) { fill(r, i, r[i].o.sz); continue; }
        r[i].traded += sz;
        double used = std::min(r[i].ahead, sz);
        r[i].ahead -= used;
        double q = std::min(sz - used, r[i].o.sz);
        if (q > 1e-9) fill(r, i, q);
        else i++;
      }
    } else if (e.type == Ev::Book || e.type == Ev::Bbo) {
      Top& t = top[e.sym];
      if (e.x < t.x) return;
      t.x = e.x;
      double was[2] = {t.nb ? t.bid[0].px : 1e300, t.na ? t.ask[0].px : 0};
      if (e.type == Ev::Book) {
        std::copy_n(e.bid, DEPTH, t.bid); std::copy_n(e.ask, DEPTH, t.ask);
        t.nb = e.nb; t.na = e.na; t.full = e.x;
      } else {
        if (e.x - t.full > DEPTH_LIFE) t.nb = e.nb ? 0 : std::min(t.nb, 1), t.na = e.na ? 0 : std::min(t.na, 1);
        if (e.nb) splice(t.bid, t.nb, e.bid[0], 1);
        if (e.na) splice(t.ask, t.na, e.ask[0], -1);
      }
      if (t.nb && t.bid[0].px != was[0]) t.born[0] = t.bid[0].px > was[0] ? now : -SEC;
      if (t.na && t.ask[0].px != was[1]) t.born[1] = t.ask[0].px < was[1] ? now : -SEC;
      for (size_t i = 0; i < r.size();) {
        const Order& o = r[i].o;
        bool crossed = o.side > 0 ? t.na && t.ask[0].px <= o.px : t.nb && t.bid[0].px >= o.px;
        if (crossed) { fill(r, i, o.sz); continue; }
        // Only books stamped after our arrival may shorten the queue.
        const Lvl* own = o.side > 0 ? t.bid : t.ask;
        if (e.x >= r[i].since)
          for (int k = 0; k < (o.side > 0 ? t.nb : t.na); k++)
            if (own[k].px == o.px) {
              Rest& q = r[i];
              double cancelled = q.shown - q.traded - own[k].sz;
              if (cancelled > 0 && q.shown > 0 && q.ahead < 1e299)
                q.ahead -= std::min(1., cfg.queue_credit) * cancelled * std::min(1., q.ahead / q.shown);
              q.ahead = std::clamp(q.ahead, 0., own[k].sz);
              q.shown = own[k].sz; q.traded = 0;
            }
        i++;
      }
    }
  }
};
