// Live Binance USD-M futures gateway. Needs an account of its own, in one-way position mode.
//
// Orders go over the WebSocket API, fills arrive on the user data stream. Fills are derived from each
// order's cumulative filled quantity, so a fill is counted exactly once no matter whether the stream,
// a status query or both report it. That also recovers fills missed during a disconnect.
#pragma once
#include "live.hpp"
#include <condition_variable>
#include <openssl/hmac.h>
struct Binance : Live {
  static constexpr int WINDOW = 4000;  // ms after which the venue discards a delayed request
  Hosts h;
  const vector<Sym> syms;  // own copy: guard passes a temporary
  Config cfg;

  Binance(Hosts hosts, string key, string secret, const vector<Sym>& s, const Config& c)
      : h(hosts), syms(s), cfg(c), key_(std::move(key)), secret_(std::move(secret)), orders_(h.orders, "/ws-fapi/v1"),
        user_(h.stream, ""), since_(now_us()) {
    char b[24];
    snprintf(b, sizeof b, "m%llx-", (unsigned long long)since_);
    prefix_ = b;
    for (size_t i = 0; i < syms.size(); i++) by_name_[syms[i].name] = int(i);
  }
  ~Binance() override { stop(); }

  // ---- synchronous side
  void preflight() override {
    i64 a = now_us();
    double t = Json::parse(https(h.rest, "/fapi/v1/time")).at("serverTime").get<double>();
    double off = std::abs(double(a + now_us()) / 2 / MS - t);
    if (off > 800) throw std::runtime_error("local clock is off by " + std::to_string(int(off)) + " ms, fix NTP first");
    if (call(http::verb::get, "/fapi/v1/positionSide/dual").at("dualSidePosition"))
      throw std::runtime_error("account is in hedge mode, switch it to one-way mode");
  }
  int cancel_everything() override {
    int found = 0;
    for (int pass = 0; pass < 3; pass++) {
      Json open = call(http::verb::get, "/fapi/v1/openOrders");
      if (open.empty()) return found;
      found = std::max(found, int(open.size()));
      std::set<string> s;
      for (auto& o : open) s.insert(o.at("symbol").get<string>());
      for (auto& x : s) call(http::verb::delete_, "/fapi/v1/allOpenOrders", "symbol=" + x);
    }
    throw std::runtime_error("orders still open after three cancel attempts");
  }
  Account state() override {
    Account a;
    a.t = now_us();
    Json j = call(http::verb::get, "/fapi/v2/account");
    a.has_state = true;
    a.value = num(j.at("totalMarginBalance"));
    for (auto& p : j.at("positions")) {
      double q = num(p.at("positionAmt"));
      if (!q) continue;
      auto it = by_name_.find(p.at("symbol").get<string>());
      if (it == by_name_.end()) throw std::runtime_error("account holds a position outside the traded universe: " + p.at("symbol").get<string>());
      a.pos[it->second] = q;
    }
    return a;
  }
  double requests() override { return 1e9; }  // no lifetime allowance here, only per-minute limits
  void close_all() override {
    for (auto& [s, p] : state().pos)
      call(http::verb::post, "/fapi/v1/order", "symbol=" + syms[size_t(s)].name + "&side=" + (p > 0 ? "SELL" : "BUY") +
           "&type=MARKET&reduceOnly=true&quantity=" + wire(std::abs(p)) + "&newClientOrderId=" + cloid(u64(now_us())));
  }

  // ---- live session
  void start() override {
    orders_.on_msg = [this](std::string_view m, i64 t) { guarded(m, t, &Binance::answer); };
    orders_.on_down = [this] { down(); };
    user_.path = [this] {  // a listen key dies after an hour without keepalive, so take a fresh one per connection
      return "/private/ws/" + call(http::verb::post, "/fapi/v1/listenKey", "", false).at("listenKey").get<string>();
    };
    user_.on_msg = [this](std::string_view m, i64 t) { guarded(m, t, &Binance::account_event); };
    user_.on_down = [this] { down(); };
    orders_.start();
    user_.start();
    worker_ = std::thread([this] { work(); });
  }
  void stop() override {
    if (!worker_.joinable()) return;
    orders_.stop(); user_.stop();
    { std::lock_guard g(m_); quit_ = true; }
    cv_.notify_one();
    worker_.join();
  }
  void place(const Order& o) override { out_.push_back(o); }
  void cancel(int s, u64 id) override { cancels_.push_back({s, id}); }
  void query(int s, u64 id) override {
    { std::lock_guard g(m_); queries_.push_back({s, id}); }
    cv_.notify_one();
  }
  void flush() override {
    if (!orders_.up || !user_.up) {  // without the fill stream we must not add risk; the sweep cancels
      for (auto& o : out_) on_report({Report::Reject, o.id, o.sym, o.side, o.px, o.sz, 0, now_us()});
      out_.clear(); cancels_.clear();
      return;
    }
    for (auto& [s, id] : cancels_)
      request("order.cancel", {{"symbol", syms[size_t(s)].name}, {"origClientOrderId", cloid(id)}}, "c" + std::to_string(id));
    cancels_.clear();
    for (auto& o : out_) {
      {
        std::lock_guard g(m_);
        track_[o.id] = {o.sym, o.side, o.sz, 0, 0, now_us()};
        touched_[o.sym] = now_us();
      }
      std::map<string, string> p{{"symbol", syms[size_t(o.sym)].name}, {"side", o.side > 0 ? "BUY" : "SELL"}, {"type", "LIMIT"},
                                 {"timeInForce", o.ioc ? "IOC" : "GTX"}, {"price", wire(o.px)}, {"quantity", wire(o.sz)},
                                 {"newClientOrderId", cloid(o.id)}};
      if (o.ioc) p["reduceOnly"] = "true";
      request("order.place", std::move(p), "p" + std::to_string(o.id));
    }
    out_.clear();
  }
  static string hmac(const string& secret, const string& msg) {
    uint8_t d[32]; unsigned n = 0;
    HMAC(EVP_sha256(), secret.data(), int(secret.size()), reinterpret_cast<const uint8_t*>(msg.data()), msg.size(), d, &n);
    string s;
    char b[3];
    for (unsigned i = 0; i < n; i++) snprintf(b, 3, "%02x", d[i]), s += b;
    return s;
  }

 private:
  struct Track { int sym, side; double sz, cum, quote; i64 t; };
  string key_, secret_, prefix_;
  Ws orders_, user_;
  i64 since_;
  std::unordered_map<string, int> by_name_;
  vector<Order> out_;
  vector<std::pair<int, u64>> cancels_;
  std::mutex m_;  // guards everything below
  std::condition_variable cv_;
  std::unordered_map<u64, Track> track_;
  std::unordered_map<int, i64> touched_;
  std::deque<std::pair<int, u64>> queries_;
  bool quit_ = false, sweep_ = false;
  std::thread worker_;

  string cloid(u64 id) const { return prefix_ + std::to_string(id); }
  u64 from_cloid(const string& c) const { return c.starts_with(prefix_) ? std::stoull(c.substr(prefix_.size())) : 0; }
  Json call(http::verb v, const string& path, string q = "", bool sign = true) {
    if (sign) {
      q += (q.empty() ? "" : "&") + ("recvWindow=" + std::to_string(WINDOW)) + "&timestamp=" + std::to_string(now_us() / MS);
      q += "&signature=" + hmac(secret_, q);
    }
    return Json::parse(https(h.rest, path + (q.empty() ? "" : "?" + q), "", v, key_));
  }
  void request(const char* method, std::map<string, string> p, const string& id) {
    p["apiKey"] = key_;
    p["recvWindow"] = std::to_string(WINDOW);
    p["timestamp"] = std::to_string(now_us() / MS);
    string q;
    for (auto& [k, v] : p) q += (q.empty() ? "" : "&") + k + "=" + v;  // signed in alphabetical order
    p["signature"] = hmac(secret_, q);
    Json j = p;
    for (auto k : {"recvWindow", "timestamp"}) j[k] = std::stoll(p[k]);
    orders_.send(Json{{"id", id}, {"method", method}, {"params", j}}.dump());
  }
  void guarded(std::string_view m, i64 t, void (Binance::*fn)(const Json&, i64)) {
    try { (this->*fn)(Json::parse(m), t); }
    catch (const std::exception& e) {
      std::cerr << "WARN private message: " << e.what() << " " << m.substr(0, 200) << std::endl;
      on_disconnect();
    }
  }
  void down() {
    { std::lock_guard g(m_); sweep_ = true; }
    cv_.notify_one();
    on_disconnect();
  }
  // Tell the engine what happened to an order, given the venue's cumulative view of it.
  void progress(u64 id, const string& st, double cum, double quote, double fee, i64 t, bool queried) {
    vector<Report> out;
    {
      std::lock_guard g(m_);
      auto it = track_.find(id);
      if (it == track_.end()) return;
      Track& k = it->second;
      if (cum > k.cum + 1e-12) {
        double q = cum - k.cum, usd = quote - k.quote;
        out.push_back({Report::Fill, id, k.sym, k.side, usd / q, q, fee < 0 ? usd * cfg.maker_bp / 1e4 : fee, t});
        k.cum = cum; k.quote = quote;
      }
      auto add = [&](Report::Kind r, double sz) { out.push_back({r, id, k.sym, k.side, 0, sz, 0, t}); };
      if (st == "NEW" || st == "PARTIALLY_FILLED") add(queried ? Report::Open : Report::Ack, k.sz - k.cum);
      else if (st == "REJECTED") add(Report::Reject, k.sz);
      else add(Report::Done, std::max(0., k.sz - std::max(k.cum, cum)));  // FILLED, CANCELED, EXPIRED, EXPIRED_IN_MATCH
    }
    for (auto& r : out) on_report(r);
  }
  void answer(const Json& d, i64 t) {  // reply on the order socket
    string id = d.at("id");
    if (d.at("status") == 200) return;  // the user stream is authoritative for what happened next
    int code = d.at("error").at("code");
    if (id[0] != 'p') return;  // failed cancel: the engine queries the order
    // -1006/-1007/-1008: the venue itself does not know whether the order was accepted.
    if (code == -1006 || code == -1007 || code == -1008 || d.at("status").get<int>() >= 500) return;
    u64 n = std::stoull(id.substr(1));
    if (code != -5022) std::cerr << "WARN order refused: " << d.at("error").dump() << std::endl;  // -5022: post-only would cross
    progress(n, "REJECTED", 0, 0, 0, t, false);
  }
  void account_event(const Json& m, i64 t) {
    const Json& d = m.contains("data") ? m["data"] : m;
    string e = d.at("e");
    if (e == "listenKeyExpired") throw std::runtime_error("listen key expired");
    if (e != "ORDER_TRADE_UPDATE") return;
    auto& o = d.at("o");
    u64 id = from_cloid(o.at("c"));
    if (!id) {
      if (o.at("X") == "NEW" && o.at("T").get<i64>() * MS > since_) on_foreign(o.at("s"));
      return;
    }
    double cum = num(o.at("z")), quote = 0, fee = -1;
    {
      std::lock_guard g(m_);
      auto it = track_.find(id);
      if (it != track_.end()) quote = it->second.quote + (cum - it->second.cum) * num(o.at("L"));
    }
    if (o.contains("n") && o.value("N", "") == "USDT") fee = num(o["n"]);  // fees paid in BNB are estimated
    progress(id, o.at("X"), cum, quote, fee, t, false);
  }
  void work() {
    using clock = std::chrono::steady_clock;
    auto next_state = clock::now(), next_key = next_state + std::chrono::minutes(25), next_dead = next_state;
    while (true) {
      std::pair<int, u64> q{-1, 0};
      bool sweep;
      vector<int> live;
      auto now = clock::now();
      {
        std::unique_lock g(m_);
        cv_.wait_for(g, std::chrono::milliseconds(500), [&] { return quit_ || sweep_ || !queries_.empty(); });
        if (quit_) return;
        sweep = sweep_; sweep_ = false;
        if (!queries_.empty()) q = queries_.front(), queries_.pop_front();
        i64 t = now_us();
        std::erase_if(track_, [&](auto& x) { return t - x.second.t > 24 * 3600 * SEC; });
        if (now >= next_dead) for (auto& [s, at] : touched_) if (t - at < 180 * SEC) live.push_back(s);
      }
      try {
        if (sweep) try { cancel_everything(); } catch (...) {
          std::lock_guard g(m_); sweep_ = true;
          throw;
        }
        if (q.first >= 0) {
          Json j;
          try { j = call(http::verb::get, "/fapi/v1/order", "symbol=" + syms[size_t(q.first)].name + "&origClientOrderId=" + cloid(q.second)); }
          catch (const std::exception& e) {
            if (string(e.what()).find("-2013") == string::npos) throw;  // -2013: order does not exist
          }
          // Queries start 5 s after sending; by then recvWindow guarantees the order cannot arrive any more.
          if (j.is_null()) progress(q.second, "REJECTED", 0, 0, 0, now_us(), true);
          else {
            double cum = num(j.at("executedQty"));
            progress(q.second, j.at("status"), cum, cum * num(j.at("avgPrice")), -1, now_us(), true);
          }
        }
        if (now >= next_state) {
          next_state = now + std::chrono::seconds(5);
          on_account(state());
        }
        if (now >= next_key) {
          next_key = now + std::chrono::minutes(25);
          call(http::verb::put, "/fapi/v1/listenKey", "", false);
        }
        if (now >= next_dead) {  // exchange-side dead man's switch, renewed at half its life
          next_dead = now + std::chrono::seconds(60);
          for (int s : live) call(http::verb::post, "/fapi/v1/countdownCancelAll", "symbol=" + syms[size_t(s)].name + "&countdownTime=120000");
        }
      } catch (const std::exception& e) {
        std::cerr << "WARN gateway worker: " << e.what() << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }
    }
  }
};
