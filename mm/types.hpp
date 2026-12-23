// Shared vocabulary: normalized market events, order reports, venue rounding, config.
#pragma once
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <vector>
using std::string;
using std::vector;
using Json = nlohmann::json;
using i64 = int64_t;
using u64 = uint64_t;
constexpr i64 MS = 1000, SEC = 1000000;  // all times are microseconds since epoch

// Wall-clock microseconds that can never run backwards (NTP steps would corrupt decay and timeouts).
inline i64 now_us() {
  using namespace std::chrono;
  static const i64 base = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count() -
                          duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
  return base + duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Lvl { double px = 0, sz = 0; };
constexpr int DEPTH = 5;
enum class Ev : uint8_t { Book = 1, Bbo, Trade, Ref, Ctx, Gap };
struct Event {
  i64 t = 0;  // local receive time
  i64 x = 0;  // exchange time
  uint16_t sym = 0;
  Ev type = Ev::Book;
  int8_t side = 0;  // Trade: aggressor, +1 buy, -1 sell. Gap: -1 a connection carrying this symbol was lost, +1 it is back
  uint8_t nb = 0, na = 0;
  // Book/Bbo/Ref: levels. Trade: bid[0]={px,sz}. Ctx: bid[0]={oracle,mark}, ask[0]={funding rate, next settlement in epoch
  // seconds; 0 means every full hour}.
  Lvl bid[DEPTH], ask[DEPTH];
};

struct Sym {
  string name, ref;  // ref: reference-venue ticker, empty when unavailable
  int asset = 0, sz_dec = 0;
  double day_usd = 0;
  // Fixed venue grid (Binance). Zero: Hyperliquid's significant-figure rule with 10^-sz_dec lots.
  double tick = 0, lot = 0;
  double min_usd = 10;
  double px = 0;  // rough price when the universe was loaded, to tell apart different coins with one ticker. Not recorded
  bool is_btc() const { return name == "BTC" || name == "BTCUSDT"; }
};
inline void to_json(Json& j, const Sym& s) {
  j = {{"name", s.name}, {"ref", s.ref}, {"asset", s.asset}, {"sz_dec", s.sz_dec}, {"day_usd", s.day_usd},
       {"tick", s.tick}, {"lot", s.lot}, {"min_usd", s.min_usd}};
}
inline void from_json(const Json& j, Sym& s) {
  s = {j.at("name"), j.at("ref"), j.at("asset"), j.at("sz_dec"), j.at("day_usd"),
       j.value("tick", 0.), j.value("lot", 0.), j.value("min_usd", 10.)};
}

// Hyperliquid perp prices: at most 5 significant figures and 6-szDecimals decimals; integers always allowed.
inline int px_decimals(double px, int sz_dec) {
  int digits = int(std::floor(std::log10(px) + 1e-12)) + 1;
  return std::clamp(5 - digits, 0, std::max(0, 6 - sz_dec));
}
inline double pow10i(int n) { return std::pow(10., n); }
inline double tick(double px, int sz_dec) { return 1 / pow10i(px_decimals(px, sz_dec)); }
inline double round_px(double px, int sz_dec, int dir) {  // dir<0 down, dir>0 up
  double k = pow10i(px_decimals(px, sz_dec));
  return (dir < 0 ? std::floor(px * k + 1e-6) : std::ceil(px * k - 1e-6)) / k;
}
inline double round_sz(double sz, int sz_dec) { double k = pow10i(sz_dec); return std::floor(sz * k + 1e-6) / k; }
// Same operations for any symbol.
inline double grid(double v, double step, int dir) {
  double n = v / step;
  n = dir < 0 ? std::floor(n + 1e-6) : std::ceil(n - 1e-6);
  double k = pow10i(std::max(0, int(std::ceil(-std::log10(step) - 1e-9))));
  return std::round(n * step * k) / k;
}
inline double tick(double px, const Sym& s) { return s.tick ? s.tick : tick(px, s.sz_dec); }
inline double lot(const Sym& s) { return s.lot ? s.lot : 1 / pow10i(s.sz_dec); }
inline double round_px(double px, const Sym& s, int dir) { return s.tick ? grid(px, s.tick, dir) : round_px(px, s.sz_dec, dir); }
inline double round_sz(double sz, const Sym& s, int dir = -1) { return grid(sz, lot(s), dir); }
inline string wire(double v) {  // canonical decimal, identical to the SDK's float_to_wire
  char b[64];
  snprintf(b, sizeof b, "%.8f", v);
  string s = b;
  while (s.back() == '0') s.pop_back();
  if (s.back() == '.') s.pop_back();
  return s == "-0" ? "0" : s;
}

struct Order {
  u64 id = 0;
  int sym = 0, side = 0;  // +1 buy, -1 sell
  double px = 0, sz = 0;
  bool ioc = false;  // false: post-only. true: reduce-only immediate-or-cancel, used only to flatten
};
struct Report {
  // Done: order left the book with `sz` never filled. Fills may arrive before or after it.
  // Open: a status query found the order still resting (a cancel was lost).
  enum Kind : uint8_t { Ack, Reject, Fill, Done, Open } kind;
  u64 id = 0;
  int sym = 0, side = 0;
  double px = 0, sz = 0, fee = 0;
  i64 t = 0;
};
struct Gateway {
  virtual ~Gateway() = default;
  virtual void place(const Order&) = 0;
  virtual void cancel(int sym, u64 id) = 0;
  virtual void query(int sym, u64 id) = 0;  // resolve an order whose state is unknown
};

struct Config {
  double quote_usd = 15, max_pos_usd = 45;                         // per symbol
  double max_gross_usd = 3000, max_net_usd = 1500, max_loss_usd = 50;  // whole book, worst case incl. open orders
  double maker_bp = 1.5, taker_bp = 4.5;
  double min_edge_bp = 1, vol_mult = 1, horizon_s = 5, skew = 1, net_skew = 0.5, tol_bp = 1;
  double min_spread_bp = 3;   // only open positions where the average spread covers two maker fees; 0 = quote all
  double max_sigma_bp = 15;  // stand aside above this 1-second volatility
  double stale_ms = 5000, warmup_s = 60, rtt_ms = 600;
  // Venue allowance: an initial budget plus one request per dollar traded. We never plan to use more
  // than what is left spread over pace_h hours, so quoting degrades gradually instead of going dark.
  // Simulator only. Share of cancellations ahead of us that is credited, assuming they are spread evenly over
  // the queue. 0 is pessimistic and what the evidence gate uses, 1 is the common textbook assumption.
  double queue_credit = 0;
  // Simulator only. "What if we are the fastest?" The share of the queue we are ahead of when our order reaches a price
  // level within 2 ms of that level forming. 0: always last in line. 1: first in line. An assumption, not evidence.
  double queue_front = 0;
  double request_budget = 10000, orders_per_min = 600, pace_h = 6;
  double bench_fills = 40, bench_s = 3600;
  double min_day_usd = 500000, max_symbols = 120;
  string venue = "hyperliquid", symbols = "all", exclude, ref = "binance";
  static bool listed(const string& csv, const string& name) { return ("," + csv + ",").find("," + name + ",") != string::npos; }
  bool excluded(const string& name) const { return listed(exclude, name); }
  bool trades(const string& name) const { return !excluded(name) && (symbols == "all" || listed(symbols, name)); }
  static Config from(const Json& j) {
    Config c;
    for (auto& [k, v] : j.items()) c.set(k, v);
    return c;
  }
  void set(const string& k, const Json& v) {
    for (auto [n, p] : nums())
      if (k == n) {
        *p = v.is_string() ? std::stod(v.get<string>()) : v.get<double>();
        if (!std::isfinite(*p) || *p < 0) throw std::runtime_error("config " + k + " must be finite and >= 0");
        return;
      }
    if (k == "symbols") symbols = v;
    else if (k == "exclude") exclude = v;
    else if (k == "ref") ref = v;
    else if (k == "venue") {
      venue = v;
      if (venue != "hyperliquid" && venue != "binance") throw std::runtime_error("venue must be hyperliquid or binance");
    }
    else throw std::runtime_error("unknown config key " + k);  // a typo in a risk limit must not be silent
  }
  vector<std::pair<const char*, double*>> nums() {
    return {{"quote_usd", &quote_usd}, {"max_pos_usd", &max_pos_usd}, {"max_gross_usd", &max_gross_usd},
            {"max_net_usd", &max_net_usd}, {"max_loss_usd", &max_loss_usd}, {"maker_bp", &maker_bp},
            {"taker_bp", &taker_bp}, {"min_edge_bp", &min_edge_bp}, {"vol_mult", &vol_mult},
            {"horizon_s", &horizon_s}, {"skew", &skew}, {"net_skew", &net_skew}, {"tol_bp", &tol_bp},
            {"min_spread_bp", &min_spread_bp}, {"max_sigma_bp", &max_sigma_bp}, {"stale_ms", &stale_ms}, {"warmup_s", &warmup_s}, {"rtt_ms", &rtt_ms},
            {"request_budget", &request_budget}, {"orders_per_min", &orders_per_min}, {"pace_h", &pace_h}, {"queue_credit", &queue_credit}, {"queue_front", &queue_front}, {"bench_fills", &bench_fills},
            {"bench_s", &bench_s}, {"min_day_usd", &min_day_usd}, {"max_symbols", &max_symbols}};
  }
};
inline string slurp(const string& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) throw std::runtime_error("cannot read " + path);
  return {std::istreambuf_iterator<char>(f), {}};
}
