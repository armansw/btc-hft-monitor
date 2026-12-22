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
inline vector<Sym> universe(const Host& h, const Config& c) {
  Json j = info(h, {{"type", "metaAndAssetCtxs"}});
  auto list = [](const string& s) {
    std::set<string> v;
    std::stringstream in(s);
    for (string x; std::getline(in, x, ',');) if (!x.empty()) v.insert(x);
    return v;
  };
  auto only = list(c.symbols), skip = list(c.exclude);
  bool all = c.symbols == "all";
  vector<Sym> v;
  auto& u = j.at(0).at("universe");
  for (size_t i = 0; i < u.size(); i++) {
    Sym s{u[i].at("name"), "", int(i), u[i].at("szDecimals"), num(j.at(1).at(i).at("dayNtlVlm"))};
    if (u[i].value("isDelisted", false) || skip.count(s.name)) continue;
    if (u[i].contains("marginMode") || u[i].value("onlyIsolated", false)) continue;  // cross margin only
    if (s.name == "BTC" || (all ? s.day_usd >= c.min_day_usd : only.count(s.name) > 0)) v.push_back(s);
  }
  std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return (a.name == "BTC") != (b.name == "BTC") ? a.name == "BTC" : a.day_usd > b.day_usd; });
  if (v.size() > size_t(c.max_symbols)) v.resize(size_t(c.max_symbols));
  if (v.empty()) throw std::runtime_error("empty universe");
  if (c.ref == "binance") try {
    std::set<string> have;
    for (auto& s : Json::parse(https({"fapi.binance.com"}, "/fapi/v1/exchangeInfo")).at("symbols"))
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

struct Feed {
  vector<std::unique_ptr<Ws>> conns;
  std::unordered_map<string, uint16_t> by_name, by_ref;
  Sink sink;
  std::atomic<u64> bad{0};

  Feed(const Host& h, const vector<Sym>& syms, Sink s) : sink(std::move(s)) {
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
    for (size_t i = 0; i < refs.size(); i += 100) {
      string path = "/public/stream?streams=";
      for (size_t k = i; k < std::min(i + 100, refs.size()); k++) {
        string l = refs[k];
        for (auto& ch : l) ch = char(tolower(ch));
        path += (k > i ? "/" : "") + l + "@bookTicker";
      }
      auto w = std::make_unique<Ws>(Host("fstream.binance.com"), path);
      bind(*w, &Feed::binance);
      conns.push_back(std::move(w));
    }
    for (auto& w : conns) w->start();
  }
  using Doc = simdjson::dom::element;
  using Handler = void (Feed::*)(Doc, i64);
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
  void binance(Doc d, i64 t) {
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
