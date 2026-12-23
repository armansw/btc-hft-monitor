// Deterministic checks of signing, rounding, queue simulation, order state and risk limits.
#include "../run.hpp"
#include "../sign.hpp"
#include <iostream>
#define CHECK(x) do { if (!(x)) { std::cerr << "FAILED line " << __LINE__ << ": " #x "\n"; exit(1); } } while (0)
static bool near(double a, double b, double e = 1e-9) { return std::abs(a - b) < e; }

struct Fake : Gateway {
  vector<Order> placed; vector<u64> cancelled; int queries = 0;
  void place(const Order& o) override { placed.push_back(o); }
  void cancel(int, u64 id) override { cancelled.push_back(id); }
  void query(int, u64) override { queries++; }
};
static Event book(i64 t, double bid, double ask, double sz = 10, int sym = 0) {
  Event e; e.t = e.x = t; e.sym = uint16_t(sym); e.nb = e.na = 2;
  e.bid[0] = {bid, sz}; e.ask[0] = {ask, sz}; e.bid[1] = {bid - .01, sz}; e.ask[1] = {ask + .01, sz};
  return e;
}
static Event trade(i64 t, int side, double px, double sz) {
  Event e; e.t = e.x = t; e.type = Ev::Trade; e.side = int8_t(side); e.nb = 1; e.bid[0] = {px, sz};
  return e;
}
static void signing(const string& path) {
  Json v = Json::parse(slurp(path));
  Action raw = Action::parse(slurp(path));  // keeps field order
  CHECK(hex(keccak256("").data(), 32) == "c5d2460186f7233c927e7db2dcc703c0e500b653ca82273b7bfad8045d85a470");
  for (size_t i = 0; i < v["sigs"].size(); i++) {
    auto& s = v["sigs"][i];
    Signer k(v["key"], s["mainnet"]);
    CHECK(k.sign(raw["sigs"][i]["action"], s["nonce"], s["expires"].is_null() ? 0 : s["expires"].get<u64>()) == s["sig"]);
  }
  for (auto& w : v["wires"]) CHECK(wire(w[0]) == w[1].get<string>());
}
static void rounding() {
  CHECK(near(round_px(93211.7, 5, -1), 93211) && near(round_px(93211.2, 5, 1), 93212));
  CHECK(near(round_px(1234.56, 2, -1), 1234.5) && near(round_px(0.0123456, 0, 1), 0.012346));
  CHECK(near(round_px(1.23456, 4, -1), 1.23));       // 6 - szDecimals = 2 decimals
  CHECK(near(round_px(123456.4, 0, -1), 123456));    // integers beyond 5 figures stay legal
  CHECK(near(round_px(0.3, 1, -1), 0.3) && near(round_sz(0.29999999999, 1), 0.3) && near(round_sz(1.19, 1), 1.1));
}
static void fixed_grid() {  // Binance: tick, lot and minimum come from the venue
  Sym s; s.name = "X"; s.tick = .05; s.lot = .001; s.min_usd = 5;
  CHECK(near(round_px(10.07, s, -1), 10.05) && near(round_px(10.07, s, 1), 10.1) && near(round_px(10.05, s, -1), 10.05));
  CHECK(near(round_sz(1.2349, s), 1.234) && near(round_sz(1.2341, s, 1), 1.235) && tick(10, s) == .05);
  s.tick = .0000001;
  CHECK(wire(round_px(.0012345678, s, 1)) == "0.0012346");
  s.tick = 1; s.lot = 1;
  CHECK(near(round_px(93211.7, s, -1), 93211) && near(round_sz(2.9, s), 2));
}
static void simulator() {
  Config c; c.rtt_ms = 100;
  Sim s(c, 1);
  auto fills = [&] { double q = 0; for (auto& r : s.out) if (r.kind == Report::Fill) q += r.sz; s.out.clear(); return q; };
  s.on_event(book(1 * SEC, 99.99, 100.01, 10));
  s.place({1, 0, 1, 99.99, 5});
  s.on_event(trade(SEC + 50 * MS, -1, 99.99, 100));
  CHECK(fills() == 0);                                      // still in flight
  s.on_event(trade(SEC + 200 * MS, -1, 99.99, 8));
  CHECK(fills() == 0);                                      // 10 ahead, 8 traded
  s.on_event(book(SEC + 210 * MS, 99.99, 100.01, 1));
  s.on_event(trade(SEC + 220 * MS, -1, 99.99, 2));
  CHECK(near(fills(), 1));                                  // 2 were left ahead, but only 1 is displayed: 1 ahead, 1 for us
  s.on_event(trade(SEC + 230 * MS, 1, 99.99, 50));
  CHECK(fills() == 0);                                      // a buy aggressor cannot fill a bid
  s.on_event(trade(SEC + 240 * MS, -1, 99.99, 3));
  CHECK(near(fills(), 3));
  s.cancel(0, 1);
  s.on_event(trade(SEC + 250 * MS, -1, 99.98, .1));
  CHECK(near(fills(), 1));                                  // traded through while the cancel was in flight
  s.place({2, 0, 1, 99.99, 5});
  s.on_event(book(2 * SEC, 99.90, 99.95));
  bool fine = false;
  for (auto& r : s.out) fine |= r.kind == Report::Fill;
  CHECK(fine); s.out.clear();                               // order rested, then the book crossed it
  s.place({3, 0, 1, 99.95, 5});
  s.on_event(book(3 * SEC, 99.90, 99.95));
  s.on_event(book(4 * SEC, 99.90, 99.95));
  CHECK(s.out.size() == 1 && s.out[0].kind == Report::Reject); s.out.clear();  // post-only would take
  s.place({4, 0, 1, 90, 5});
  s.on_event(trade(5 * SEC, -1, 90, 1e9));
  CHECK(fills() == 0);                                      // unseen queue: only through-trades fill
  s.place({5, 0, -1, 99, 15, true});
  s.on_event(book(6 * SEC, 99.90, 99.95, 10));
  CHECK(near(fills(), 15));                                 // IOC walks both visible levels
}
static void queue_credit() {  // cancellations behind and ahead of us cannot be told apart
  for (double credit : {0., 1.}) {
    Config c; c.rtt_ms = 100; c.queue_credit = credit;
    Sim s(c, 1);
    s.on_event(book(1 * SEC, 99.99, 100.01, 10));
    s.place({1, 0, 1, 99.99, 5});
    s.on_event(book(2 * SEC, 99.99, 100.01, 10));
    s.on_event(book(3 * SEC, 99.99, 100.01, 30));           // 20 join behind us
    s.on_event(book(4 * SEC, 99.99, 100.01, 15));           // half the queue cancels: 5 of our 10 on average
    s.on_event(trade(5 * SEC, -1, 99.99, 7));
    double q = 0;
    for (auto& r : s.out) if (r.kind == Report::Fill) q += r.sz;
    CHECK(near(q, credit ? 2 : 0));
  }
}
static void queue_front() {  // only a level that has just formed, only for whoever gets there at once
  for (double rtt : {1., 5.}) for (double front : {0., 1.}) for (bool improved : {true, false}) {
    Config c; c.rtt_ms = rtt; c.queue_front = front;
    Sim s(c, 1);
    s.on_event(book(1 * SEC, improved ? 99.98 : 100, 100.01, 10));
    s.on_event(book(2 * SEC, 99.99, 100.01, 10));
    s.place({1, 0, 1, 99.99, 5});
    s.on_event(trade(2 * SEC + i64(rtt * MS), -1, 99.99, 4));
    double q = 0;
    for (auto& r : s.out) if (r.kind == Report::Fill) q += r.sz;
    CHECK(near(q, front && rtt == 1 && improved ? 4 : 0));
  }
}
struct Rig {
  Fake gw; Engine e; i64 t = 1000 * SEC;
  static Config cfg() { Config c; c.warmup_s = 2; c.vol_mult = 0; return c; }
  Rig(Config c = cfg(), int n = 1) : e(c, make(n), load_alpha("none", make(n)), gw) {}
  static vector<Sym> make(int n) { vector<Sym> v; for (int i = 0; i < n; i++) v.push_back({"S" + std::to_string(i), "", i, 2, 1e6}); return v; }
  void run(int secs, double px = 100) {
    for (int i = 0; i < secs * 2; i++) {
      t += SEC / 2;
      for (size_t s = 0; s < e.book.size(); s++) { px += i % 3 ? .001 : -.002; e.on_event(book(t, px - .1, px + .1, 10, int(s))); }
    }
  }
  void rep(Report::Kind k, const Order& o, double sz, double px = 0) { e.on_report({k, o.id, o.sym, o.side, px, sz, 0, t}); }
};
static void order_state() {
  Rig r; r.run(5);
  CHECK(r.gw.placed.size() == 2);
  Order bid = r.gw.placed[0], ask = r.gw.placed[1];
  CHECK(bid.side == 1 && ask.side == -1 && bid.px < 100 && ask.px > 100 && !bid.ioc);
  r.run(1);
  CHECK(r.gw.placed.size() == 2);                           // no duplicates while unacknowledged
  r.rep(Report::Ack, bid, bid.sz); r.rep(Report::Ack, ask, ask.sz);
  // "Filled" status can overtake the fill itself: the slot must stay blocked until the fill lands.
  r.rep(Report::Done, bid, 0);
  r.run(1);
  CHECK(r.gw.placed.size() == 2 && r.e.book[0].pos == 0);
  r.rep(Report::Fill, bid, bid.sz, bid.px);
  CHECK(near(r.e.book[0].pos, bid.sz));
  r.run(1);
  CHECK(r.gw.placed.size() == 3);
  // Lost session: every order becomes unknown, is queried, and is found open or gone.
  size_t c0 = r.gw.cancelled.size();
  r.e.on_disconnect(r.t);
  r.run(7);
  CHECK(r.gw.queries >= 2);
  r.rep(Report::Open, ask, ask.sz);
  CHECK(r.e.book[0].slot[1].st == Slot::Live);
  r.e.halt("test");
  CHECK(r.gw.cancelled.size() == c0 + 1);                   // only live orders can be cancelled now
  r.rep(Report::Done, ask, ask.sz);
  r.rep(Report::Reject, r.gw.placed.back(), 0);
  size_t n = r.gw.placed.size();
  r.run(3);
  CHECK(r.gw.placed.size() == n + 1 && r.gw.placed.back().ioc && r.gw.placed.back().side == -1);  // halt flattens
  Order f = r.gw.placed.back();
  r.rep(Report::Fill, f, f.sz, 99.9); r.rep(Report::Done, f, 0);
  CHECK(r.e.flat());
  r.run(3);
  CHECK(r.gw.placed.size() == n + 1);                       // and never quotes again
}
static void limits() {
  Config c = Rig::cfg(); c.max_gross_usd = 100; c.max_net_usd = 50; c.quote_usd = 15;
  Rig r(c, 20); r.run(5);
  auto x = r.e.exposure();
  CHECK(x.gross <= 100 && x.up <= 50 && x.down >= -50 && r.gw.placed.size() >= 4);
  Rig l; l.run(5);                                          // loss limit
  Order bid = l.gw.placed[0];
  l.rep(Report::Ack, bid, bid.sz); l.rep(Report::Fill, bid, bid.sz, bid.px);
  l.e.account_loss = 51; l.run(1);
  CHECK(l.e.halted);
  Rig s; s.run(5);                                          // stale data pulls quotes
  for (auto& o : vector<Order>(s.gw.placed)) s.rep(Report::Ack, o, o.sz);
  s.e.on_timer(s.t + 6 * SEC);
  CHECK(s.gw.cancelled.size() == 2);
  Rig i; i.e.book[0].pos = i.e.book[0].inherited = -1; i.run(5);
  CHECK(!i.e.halted && std::abs(i.e.equity()) < .1);        // inherited short is not a loss
  Config w = Rig::cfg(); w.min_spread_bp = 25;               // spread is 20 bp: too tight to be worth it
  Rig k(w); k.run(5);
  CHECK(k.gw.placed.empty());
  Config o = Rig::cfg(); o.symbols = "S1";                  // others are data only
  Rig q(o, 3); q.run(5);
  CHECK(q.gw.placed.size() == 2 && q.gw.placed[0].sym == 1 && q.gw.placed[1].sym == 1);
  bool threw = false;
  try { Config::from({{"max_los_usd", 1}}); } catch (...) { threw = true; }
  CHECK(threw);
}
static void funding() {
  Rig r; r.run(3);
  r.e.book[0].pos = 1; r.e.book[0].cash = -100;
  auto ctx = [&](double rate, double next) {
    Event e; e.t = e.x = r.t += SEC; e.type = Ev::Ctx; e.nb = e.na = 1; e.bid[0] = {100, 100}; e.ask[0] = {rate, next};
    r.e.on_event(e);
  };
  ctx(.001, 28800); ctx(.002, 28800);
  CHECK(r.e.book[0].st.funding == 0);
  ctx(-.5, 57600);                                          // settled at the rate shown before, not the new one
  CHECK(near(r.e.book[0].st.funding, .2));
}
static void own_quotes() {  // a lone improver must not outbid itself
  Rig r; r.e.own_in_book = true; r.run(5);
  Order b = r.gw.placed[0];
  r.rep(Report::Ack, b, b.sz);
  Event e = book(r.t += SEC / 2, b.px, 100.1);
  e.bid[0].sz = b.sz; e.bid[1] = {b.px - tick(b.px, 2), 10};
  r.e.on_event(e);
  CHECK(r.gw.cancelled.empty());
}
int main(int, char** v) {
  signing(v[1]); rounding(); fixed_grid(); funding(); simulator(); queue_credit(); queue_front(); order_state(); limits(); own_quotes();
  std::cout << "unit ok\n";
}
