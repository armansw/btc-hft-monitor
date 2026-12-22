// Public market data: Hyperliquid books, trades and context, Binance futures as price reference.
#pragma once
#include "net.hpp"
#include <charconv>
#include <memory>
#include <set>
#include <simdjson.h>
#include <unordered_map>
using Sink = std::function<void(const Event&)>;  // called from network threads

inline Json info(const Host& h, const Json& q) { return Json::parse(https(h, "/info", q.dump())); }
inline double num(const Json& j) { return j.is_string() ? std::stod(j.get<string>()) : j.get<double>(); }

// All tradeable perps by volume. BTC is always included because alphas use it as market factor.
struct Pick {  // which markets to subscribe to. BTC always comes along as the market factor
  static bool wanted(const Sym& s, const Config& c) { return s.is_btc() ? !c.excluded(s.name) : c.trades(s.name) && (c.symbols != "all" || s.day_usd >= c.min_day_usd); }
  static vector<Sym> rank(vector<Sym> v, const Config& c) {
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.is_btc() != b.is_btc() ? a.is_btc() : a.day_usd > b.day_usd; });
    if (v.size() > size_t(c.max_symbols)) v.resize(size_t(c.max_symbols));
    if (v.empty()) throw std::runtime_error("empty universe");
    return v;
  }
};
inline vector<Sym> hl_universe(const Host& h, const Config& c) {
  Json j = info(h, {{"type", "metaAndAssetCtxs"}});
  vector<Sym> v;
  auto& u = j.at(0).at("universe");
  for (size_t i = 0; i < u.size(); i++) {
    Sym s{u[i].at("name"), "", int(i), u[i].at("szDecimals"), num(j.at(1).at(i).at("dayNtlVlm"))};
    if (u[i].value("isDelisted", false) || u[i].contains("marginMode") || u[i].value("onlyIsolated", false)) continue;  // cross margin only
    if (Pick::wanted(s, c)) v.push_back(s);
  }
  v = Pick::rank(std::move(v), c);
  if (c.ref == "binance") try {
    std::set<string> have;
    Json info = Json::parse(https({"fapi.binance.com"}, "/fapi/v1/exchangeInfo"));
    for (auto& s : info.at("symbols"))
      if (s.at("status") == "TRADING") have.insert(s.at("symbol"));
    for (auto& s : v) {
      string r = (s.name[0] == 'k' ? "1000" + s.name.substr(1) : s.name) + "USDT";
      if (have.count(r)) s.ref = r;
    }
  } catch (const std::exception& e) {
    std::cerr << "WARN no Binance reference, refgap features will be zero: " << e.what() << std::endl;
  }
  return v;
}

inline vector<Sym> bn_universe(const Host& h, const Config& c) {
  std::unordered_map<string, double> vol;
  for (auto& x : Json::parse(https(h, "/fapi/v1/ticker/24hr"))) vol[x.at("symbol")] = num(x.at("quoteVolume"));
  vector<Sym> v;
  Json info = Json::parse(https(h, "/fapi/v1/exchangeInfo"));  // named: a temporary would die before the loop body
  for (auto& x : info.at("symbols")) {
    if (x.at("status") != "TRADING" || x.at("contractType") != "PERPETUAL" || x.at("marginAsset") != "USDT") continue;
    Sym s;
    s.name = x.at("symbol"); s.day_usd = vol[s.name]; s.min_usd = 5;
    for (auto& f : x.at("filters")) {
      if (f.at("filterType") == "PRICE_FILTER") s.tick = num(f.at("tickSize"));
      if (f.at("filterType") == "LOT_SIZE") s.lot = num(f.at("stepSize"));
      if (f.at("filterType") == "MIN_NOTIONAL") s.min_usd = num(f.at("notional"));
    }
    if (!(s.tick > 0 && s.lot > 0)) throw std::runtime_error("no price grid for " + s.name);
    // A minimum order bigger than our position limit can never be quoted (BTC stays as a market factor).
    if (!s.is_btc() && s.min_usd * 1.05 > c.max_pos_usd) continue;
    if (Pick::wanted(s, c)) v.push_back(s);
  }
  return Pick::rank(std::move(v), c);
}
struct Hosts {
  Host rest, stream, orders;  // identical on Hyperliquid
  Hosts(const string& venue, bool mainnet) {
    if (venue == "binance") {
      if (mainnet) rest = {"fapi.binance.com"}, stream = {"fstream.binance.com"}, orders = {"ws-fapi.binance.com"};
      else rest = orders = {"testnet.binancefuture.com"}, stream = {"fstream.binancefuture.com"};
    } else rest = stream = orders = {mainnet ? "api.hyperliquid.xyz" : "api.hyperliquid-testnet.xyz"};
  }
};
inline vector<Sym> universe(const Hosts& h, const Config& c) {
  return c.venue == "binance" ? bn_universe(h.rest, c) : hl_universe(h.rest, c);
}

struct Feed {
  using Doc = simdjson::dom::element;
  using Handler = void (Feed::*)(Doc, i64);
  vector<std::unique_ptr<Ws>> conns;
  std::unordered_map<string, uint16_t> by_name, by_ref;
  Sink sink;
  std::atomic<u64> bad{0};

  static string lower(string s) { for (auto& c : s) c = char(tolower(c)); return s; }
  // One connection per `per` streams on Binance's combined-stream endpoint.
  void bn_streams(const Host& h, const string& base, const vector<string>& names, size_t per, Handler fn) {
    for (size_t i = 0; i < names.size(); i += per) {
      string path = base + "/stream?streams=";
      for (size_t k = i; k < std::min(i + per, names.size()); k++) path += (k > i ? "/" : "") + names[k];
      conns.push_back(std::make_unique<Ws>(h, path));
      bind(*conns.back(), fn);
    }
  }
  Feed(const Hosts& hosts, const string& venue, const vector<Sym>& syms, Sink s) : sink(std::move(s)) {
    const Host& h = hosts.stream;
    if (venue == "binance") {
      vector<string> quotes, rest;
      for (size_t i = 0; i < syms.size(); i++) {
        by_name[syms[i].name] = uint16_t(i);
        string l = lower(syms[i].name);
        quotes.insert(quotes.end(), {l + "@bookTicker", l + "@depth5@100ms"});
        rest.insert(rest.end(), {l + "@aggTrade", l + "@markPrice@1s"});
      }
      bn_streams(h, "/public", quotes, 50, &Feed::binance);
      bn_streams(h, "/market", rest, 100, &Feed::binance);
      for (auto& w : conns) w->start();
      return;
    }
    vector<string> subs, refs;
    for (size_t i = 0; i < syms.size(); i++) {
      by_name[syms[i].name] = uint16_t(i);
      if (!syms[i].ref.empty()) by_ref[syms[i].ref] = uint16_t(i), refs.push_back(syms[i].ref);
      for (const char* t : {"l2Book", "bbo", "trades", "activeAssetCtx"}) {
        Json q = {{"type", t}, {"coin", syms[i].name}};
        // The default l2Book stream is 20 levels every 5 s. "fast" is 5 levels every 0.5 s.
        if (string(t) == "l2Book") q["fast"] = true;
        subs.push_back(Json{{"method", "subscribe"}, {"subscription", q}}.dump());
      }
    }
    if (subs.size() > 950) throw std::runtime_error("over 950 subscriptions, venue allows 1000 per IP: lower max_symbols");
    for (size_t i = 0; i < subs.size(); i += 200) {
      auto w = std::make_unique<Ws>(h, "/ws");
      w->ping = R"({"method":"ping"})";
      w->on_open = [part = vector<string>(subs.begin() + long(i), subs.begin() + long(std::min(i + 200, subs.size())))] { return part; };
      bind(*w, &Feed::hl);
      conns.push_back(std::move(w));
    }
    vector<string> names;
    for (auto& r : refs) names.push_back(lower(r) + "@bookTicker");
    bn_streams({"fstream.binance.com"}, "/public", names, 100, &Feed::reference);
    for (auto& w : conns) w->start();
  }
  void bind(Ws& w, Handler fn) {
    w.on_msg = [this, fn, p = std::make_shared<simdjson::dom::parser>()](std::string_view s, i64 t) {
      try { (this->*fn)(p->parse(s.data(), s.size()), t); }
      catch (const std::exception& e) {  // skip one bad message, but never silently
        if (bad++ % 1000 == 0) std::cerr << "WARN bad message: " << e.what() << " " << s.substr(0, 120) << std::endl;
      }
    };
  }
  static double dec(Doc d) {
    std::string_view s = d.get_string();
    double v;
    auto r = std::from_chars(s.data(), s.data() + s.size(), v);
    if (r.ec != std::errc{} || r.ptr != s.data() + s.size() || !std::isfinite(v)) throw std::runtime_error("bad decimal");
    return v;
  }
  static Lvl lvl(Doc d, const char* p, const char* s) {
    Lvl l{dec(d[p]), dec(d[s])};
    if (l.px <= 0 || l.sz < 0) throw std::runtime_error("bad level");
    return l;
  }
  void hl(Doc d, i64 t) {
    std::string_view ch = d["channel"];
    if (ch == "error") throw std::runtime_error("venue error");
    auto find = [&](Doc x) {
      auto it = by_name.find(string(x["coin"].get_string().value()));
      if (it == by_name.end()) throw std::runtime_error("unexpected coin");
      return it->second;
    };
    Event e;
    e.t = t;
    if (ch == "l2Book" || ch == "bbo") {
      Doc q = d["data"];
      e.sym = find(q);
      e.x = int64_t(q["time"]) * MS;
      e.type = ch == "bbo" ? Ev::Bbo : Ev::Book;
      if (e.type == Ev::Bbo) {
        Doc b = q["bbo"].at(0), a = q["bbo"].at(1);
        if (!b.is_null()) e.bid[e.nb++] = lvl(b, "px", "sz");
        if (!a.is_null()) e.ask[e.na++] = lvl(a, "px", "sz");
      } else {
        for (Doc l : q["levels"].at(0).get_array()) if (e.nb < DEPTH) e.bid[e.nb++] = lvl(l, "px", "sz");
        for (Doc l : q["levels"].at(1).get_array()) if (e.na < DEPTH) e.ask[e.na++] = lvl(l, "px", "sz");
      }
      sink(e);
    } else if (ch == "trades") {
      for (Doc q : d["data"].get_array()) {
        e.sym = find(q);
        e.x = int64_t(q["time"]) * MS;
        if (e.x < t - 3 * SEC) continue;  // history replayed on subscribe must not fill simulated orders
        e.type = Ev::Trade; e.nb = 1; e.na = 0;
        e.side = std::string_view(q["side"]) == "B" ? 1 : -1;
        e.bid[0] = lvl(q, "px", "sz");
        sink(e);
      }
    } else if (ch == "activeAssetCtx") {
      Doc q = d["data"], c = q["ctx"];
      e.sym = find(q); e.x = t; e.type = Ev::Ctx; e.nb = e.na = 1;
      e.bid[0] = {dec(c["oraclePx"]), dec(c["markPx"])};
      e.ask[0] = {dec(c["funding"]), 0};
      sink(e);
    }
  }
  struct Last { i64 t = 0; double mid = 0; };
  std::unordered_map<uint16_t, Last> last_;
  std::mutex last_m_;
  // Binance as the traded venue. Timestamps are matching-engine times.
  void binance(Doc m, i64 t) {
    Doc d = m["data"];
    std::string_view k = d["e"];
    auto it = by_name.find(string(d["s"].get_string().value()));
    if (it == by_name.end()) throw std::runtime_error("unexpected symbol");
    Event e;
    e.t = t; e.sym = it->second;
    if (k == "bookTicker") {
      e.x = int64_t(d["T"]) * MS; e.type = Ev::Bbo; e.nb = e.na = 1;
      e.bid[0] = lvl(d, "b", "B"); e.ask[0] = lvl(d, "a", "A");
    } else if (k == "depthUpdate") {
      e.x = int64_t(d["T"]) * MS; e.type = Ev::Book;
      auto side = [](Doc a, Lvl* o, uint8_t& n) {
        for (Doc l : a.get_array()) if (n < DEPTH) o[n++] = {dec(l.at(0)), dec(l.at(1))};
      };
      side(d["b"], e.bid, e.nb); side(d["a"], e.ask, e.na);
    } else if (k == "aggTrade") {
      e.x = int64_t(d["T"]) * MS; e.type = Ev::Trade; e.nb = 1;
      e.side = bool(d["m"]) ? -1 : 1;  // m: the buyer was the maker, so the aggressor sold
      e.bid[0] = lvl(d, "p", "q");
    } else if (k == "markPriceUpdate") {
      e.x = t; e.type = Ev::Ctx; e.nb = e.na = 1;
      e.bid[0] = {dec(d["i"]), dec(d["p"])};
      e.ask[0] = {dec(d["r"]), double(int64_t(d["T"])) / 1e3};
    } else return;
    sink(e);
  }
  void reference(Doc d, i64 t) {
    Doc q = d["data"];
    auto it = by_ref.find(string(q["s"].get_string().value()));
    if (it == by_ref.end()) throw std::runtime_error("unexpected ticker");
    Event e;
    e.t = t; e.x = int64_t(q["T"]) * MS; e.sym = it->second; e.type = Ev::Ref; e.nb = e.na = 1;
    e.bid[0] = lvl(q, "b", "B"); e.ask[0] = lvl(q, "a", "A");
    double m = (e.bid[0].px + e.ask[0].px) / 2;
    {  // size-only updates are useless as a reference; keep a 1 s heartbeat so staleness stays visible
      std::lock_guard g(last_m_);
      auto& l = last_[e.sym];
      if (std::abs(m / (l.mid ? l.mid : 1) - 1) < 2e-6 && t - l.t < SEC) return;
      l = {t, m};
    }
    sink(e);
  }
  void stop() { for (auto& w : conns) w->stop(); }
  int up() const { int n = 0; for (auto& w : conns) n += w->up; return n; }
};
