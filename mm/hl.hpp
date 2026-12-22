// Live Hyperliquid order gateway. Needs an account of its own: it cancels every open order it finds.
//
// Orders and cancels go out over the WebSocket; the engine never blocks on the network.
// Everything ambiguous (lost acks, reconnects, position drift) is settled over HTTP by one worker thread.
// Orders carry expiresAfter, so an order the venue does not know after that time can never appear later.
#pragma once
#include "live.hpp"
#include "sign.hpp"
#include <condition_variable>
#include <unordered_set>
struct Hl : Live {
  static constexpr u64 EXPIRE_MS = 4000;
  Host host;
  string user;
  const vector<Sym> syms;  // own copy: guard passes a temporary
  Signer signer;
  Ws ws;

  Hl(Host h, bool mainnet, string addr, const string& key, const vector<Sym>& s)
      : host(h), user(std::move(addr)), syms(s), signer(key, mainnet), ws(h, "/ws"), prefix_(u64(now_us())), since_(now_us()) {
    for (auto& c : user) c = char(tolower(c));
    if (user.size() != 42 || unhex(user).size() != 20) throw std::runtime_error("bad account address");
    for (size_t i = 0; i < syms.size(); i++) by_name_[syms[i].name] = int(i);
  }
  ~Hl() override { stop(); }

  // ---- HTTP side: used at startup, shutdown and by the guard process
  Json act(const Action& a) {
    Json j = Json::parse(https(host, "/exchange", envelope(a, nonce()).dump()));
    if (j.at("status") != "ok") throw std::runtime_error("exchange: " + j.dump());
    return j.at("response");
  }
  int cancel_everything() override {
    int found = 0;
    for (int pass = 0; pass < 3; pass++) {
      Json open = info(host, {{"type", "openOrders"}, {"user", user}});
      if (open.empty()) return found;
      found = std::max(found, int(open.size()));
      Json meta = info(host, {{"type", "meta"}}).at("universe");
      Action list = Action::array();
      for (auto& o : open)
        for (size_t i = 0; i < meta.size(); i++)
          if (meta[i].at("name") == o.at("coin")) list.push_back({{"a", i}, {"o", o.at("oid").get<u64>()}});
      if (list.empty()) throw std::runtime_error("open orders outside the perp universe, cancel them manually");
      act({{"type", "cancel"}, {"cancels", list}});
      std::this_thread::sleep_for(std::chrono::milliseconds(700));
    }
    throw std::runtime_error("orders still open after three cancel attempts");
  }
  Account state() override {
    Account a;
    a.t = now_us();
    Json j = info(host, {{"type", "clearinghouseState"}, {"user", user}});
    a.has_state = true;
    a.value = num(j.at("marginSummary").at("accountValue"));
    for (auto& p : j.at("assetPositions")) {
      auto it = by_name_.find(p.at("position").at("coin").get<string>());
      if (it != by_name_.end()) a.pos[it->second] = num(p.at("position").at("szi"));
      else throw std::runtime_error("account holds a position outside the traded universe: " + p.at("position").at("coin").get<string>());
    }
    return a;
  }
  double requests() override {
    Json j = info(host, {{"type", "userRateLimit"}, {"user", user}});
    return j.at("nRequestsCap").get<double>() + j.value("nRequestsSurplus", 0.) - j.at("nRequestsUsed").get<double>();
  }
  void preflight() override {
    i64 a = now_us();
    double t = info(host, {{"type", "exchangeStatus"}}).at("time").get<double>();
    double off = std::abs(double(a + now_us()) / 2 / MS - t);
    if (off > 1500) throw std::runtime_error("local clock is off by " + std::to_string(int(off)) + " ms, fix NTP first");
  }

  void close_all() override {
    Json mids = info(host, {{"type", "allMids"}});
    vector<Order> v;
    for (auto& [s, p] : state().pos) {
      auto& y = syms[size_t(s)];
      int side = p > 0 ? -1 : 1;
      v.push_back({u64(now_us()) + v.size(), s, side, round_px(num(mids.at(y.name)) * (1 + side * .01), y, side), std::abs(p), true});
    }
    if (!v.empty()) act(order_action(v));
  }

  // ---- live session
  void start() override {
    ws.ping = R"({"method":"ping"})";
    ws.on_open = [this] {
      vector<string> v;
      for (const char* t : {"orderUpdates", "userFills"})
        v.push_back(Json{{"method", "subscribe"}, {"subscription", {{"type", t}, {"user", user}}}}.dump());
      return v;
    };
    ws.on_msg = [this](std::string_view s, i64 t) {
      try { message(Json::parse(s), t); }
      catch (const std::exception& e) {  // an unreadable private message means unknown state: resync
        std::cerr << "WARN private message: " << e.what() << " " << s.substr(0, 200) << std::endl;
        on_disconnect();
      }
    };
    ws.on_down = [this] {
      { std::lock_guard g(m_); posts_.clear(); sweep_ = true; }
      cv_.notify_one();
      on_disconnect();
    };
    ws.start();
    worker_ = std::thread([this] { work(); });
  }
  void stop() override {
    if (!worker_.joinable()) return;
    ws.stop();
    { std::lock_guard g(m_); quit_ = true; }
    cv_.notify_one();
    worker_.join();
  }

  // ---- engine side. place/cancel only collect; flush() signs and sends one action per kind.
  void place(const Order& o) override { (o.ioc ? ioc_ : alo_).push_back(o); }
  void cancel(int s, u64 id) override { cancels_.push_back({s, id}); }
  void query(int s, u64 id) override {
    { std::lock_guard g(m_); queries_.push_back({s, id}); }
    cv_.notify_one();
  }
  void flush() override {
    if (cancels_.empty() && alo_.empty() && ioc_.empty()) return;
    if (!ws.up) {  // cancels are not lost: the disconnect sweep pulls everything
      for (auto* v : {&alo_, &ioc_}) {
        for (auto& o : *v) on_report({Report::Reject, o.id, o.sym, o.side, o.px, o.sz, 0, now_us()});
        v->clear();
      }
      cancels_.clear();
      return;
    }
    if (!cancels_.empty()) {
      Action l = Action::array();
      for (auto& [s, id] : cancels_) l.push_back({{"asset", syms[size_t(s)].asset}, {"cloid", cloid(id)}});
      send({{"type", "cancelByCloid"}, {"cancels", l}}, {});
      cancels_.clear();
    }
    for (auto* v : {&ioc_, &alo_}) {
      if (v->empty()) continue;
      send(order_action(*v), *v);
      v->clear();
    }
  }
  Action order_action(const vector<Order>& v) const {
    Action l = Action::array();
    for (auto& o : v)
      l.push_back({{"a", syms[size_t(o.sym)].asset}, {"b", o.side > 0}, {"p", wire(o.px)}, {"s", wire(o.sz)}, {"r", o.ioc},
                   {"t", {{"limit", {{"tif", o.ioc ? "Ioc" : "Alo"}}}}}, {"c", cloid(o.id)}});
    return {{"type", "order"}, {"orders", l}, {"grouping", "na"}};
  }

 private:
  u64 prefix_;
  i64 since_;
  std::unordered_map<string, int> by_name_;
  std::atomic<u64> last_nonce_{0};
  vector<Order> alo_, ioc_;
  vector<std::pair<int, u64>> cancels_;
  std::mutex m_;
  std::condition_variable cv_;
  std::thread worker_;
  bool quit_ = false, sweep_ = false;
  u64 post_id_ = 0;
  std::unordered_map<u64, vector<Order>> posts_;
  std::deque<std::pair<int, u64>> queries_;
  std::unordered_set<u64> tids_;                 // only touched by the WebSocket thread
  std::unordered_map<u64, u64> oid_to_id_;       // same

  u64 nonce() {
    u64 t = u64(now_us() / MS), p = last_nonce_;
    do t = std::max(t, p + 1); while (!last_nonce_.compare_exchange_weak(p, t));
    return t;
  }
  string cloid(u64 id) const {
    char b[40];
    snprintf(b, sizeof b, "0x%016llx%016llx", (unsigned long long)prefix_, (unsigned long long)id);
    return b;
  }
  u64 from_cloid(const Json& o) const {  // 0: not ours
    if (!o.contains("cloid") || !o["cloid"].is_string()) return 0;
    string c = o["cloid"];
    if (c.size() != 34 || c.substr(0, 18) != cloid(0).substr(0, 18)) return 0;
    return std::stoull(c.substr(18), nullptr, 16);
  }
  void send(const Action& a, vector<Order> orders) {
    u64 id;
    { std::lock_guard g(m_); id = ++post_id_; if (!orders.empty()) posts_[id] = std::move(orders); }
    ws.send(Action{{"method", "post"}, {"id", id}, {"request", {{"type", "action"}, {"payload", envelope(a, nonce())}}}}.dump());
  }
  Action envelope(const Action& a, u64 n) const {
    Action b = {{"action", a}, {"nonce", n}};
    Json sig = signer.sign(a, n, n + EXPIRE_MS);
    b["signature"] = {{"r", sig["r"]}, {"s", sig["s"]}, {"v", sig["v"]}};
    b["expiresAfter"] = n + EXPIRE_MS;
    return b;
  }
  void report(Report::Kind k, u64 id, int s, double sz, i64 t) { on_report({k, id, s, 0, 0, sz, 0, t}); }

  // "open"/"filled"/"canceled"/"xxxCanceled"/"xxxRejected" -> what it means for a slot
  void status(const string& st, u64 id, int s, double remaining, i64 t, bool queried) {
    if (st == "open") report(queried ? Report::Open : Report::Ack, id, s, remaining, t);
    else if (st == "filled") report(Report::Done, id, s, 0, t);
    else if (st == "rejected" || st.ends_with("Rejected")) report(Report::Reject, id, s, remaining, t);
    else if (st != "triggered") report(Report::Done, id, s, remaining, t);
  }
  void message(const Json& d, i64 t) {
    string ch = d.value("channel", "");
    if (ch == "error") throw std::runtime_error("venue error " + d.dump());
    if (ch == "post") {
      vector<Order> sent;
      {
        std::lock_guard g(m_);
        auto it = posts_.find(d.at("data").at("id").get<u64>());
        if (it != posts_.end()) sent = std::move(it->second), posts_.erase(it);
      }
      auto& r = d["data"].at("response");
      bool ok = r.at("type") == "action" && r.at("payload").at("status") == "ok";
      if (!ok) std::cerr << "WARN action refused: " << r.dump().substr(0, 300) << std::endl;
      for (size_t i = 0; i < sent.size(); i++) {
        auto& o = sent[i];
        if (!ok) { report(Report::Reject, o.id, o.sym, o.sz, t); continue; }
        auto& s = r["payload"].at("response").at("data").at("statuses").at(i);
        if (s.contains("resting")) {
          oid_to_id_[s["resting"].at("oid").get<u64>()] = o.id;
          report(Report::Ack, o.id, o.sym, o.sz, t);
        } else if (s.contains("filled")) {
          oid_to_id_[s["filled"].at("oid").get<u64>()] = o.id;
          report(Report::Done, o.id, o.sym, std::max(0., o.sz - num(s["filled"].at("totalSz"))), t);
        } else report(Report::Reject, o.id, o.sym, o.sz, t);
      }
    } else if (ch == "orderUpdates") {
      for (auto& u : d.at("data")) {
        auto& o = u.at("order");
        u64 id = from_cloid(o);
        auto it = by_name_.find(o.at("coin").get<string>());
        if (!id && u.at("status") == "open" && o.at("timestamp").get<i64>() * MS > since_) on_foreign(o.at("coin"));
        if (!id || it == by_name_.end()) continue;
        oid_to_id_[o.at("oid").get<u64>()] = id;
        status(u.at("status"), id, it->second, num(o.at("sz")), t, false);
      }
    } else if (ch == "userFills") {
      // Snapshots are processed too: after a reconnect they carry the fills we missed.
      for (auto& f : d.at("data").at("fills")) {
        auto it = by_name_.find(f.at("coin").get<string>());
        if (it == by_name_.end() || f.at("time").get<i64>() * MS < since_ || !tids_.insert(f.at("tid").get<u64>()).second) continue;
        u64 id = from_cloid(f);
        if (auto k = oid_to_id_.find(f.at("oid").get<u64>()); !id && k != oid_to_id_.end()) id = k->second;
        on_report({Report::Fill, id, it->second, f.at("side") == "B" ? 1 : -1, num(f.at("px")), num(f.at("sz")), num(f.at("fee")), t});
      }
    }
  }
  void work() {
    using clock = std::chrono::steady_clock;
    auto next_state = clock::now(), next_limit = next_state, next_dead = next_state;
    bool dead_man = true;
    while (true) {
      std::pair<int, u64> q{-1, 0};
      bool sweep;
      {
        std::unique_lock g(m_);
        cv_.wait_for(g, std::chrono::milliseconds(500), [&] { return quit_ || sweep_ || !queries_.empty(); });
        if (quit_) return;
        sweep = sweep_; sweep_ = false;
        if (!queries_.empty()) q = queries_.front(), queries_.pop_front();
      }
      auto now = clock::now();
      try {
        if (sweep) try { cancel_everything(); } catch (...) {
          std::lock_guard g(m_); sweep_ = true;  // keep trying: orders may be live with nobody watching
          throw;
        }
        if (q.first >= 0) {
          Json j = info(host, {{"type", "orderStatus"}, {"user", user}, {"oid", cloid(q.second)}});
          i64 t = now_us();
          if (j.at("status") == "order") {
            auto& o = j.at("order");
            status(o.at("status"), q.second, q.first, num(o.at("order").at("sz")), t, true);
          } else report(Report::Reject, q.second, q.first, 0, t);  // asked only after it expired
        }
        if (now >= next_state) {
          next_state = now + std::chrono::seconds(5);
          on_account(state());
        }
        if (now >= next_limit) {
          next_limit = now + std::chrono::seconds(60);
          Account a;
          a.t = now_us(); a.has_limit = true; a.requests_left = requests();
          on_account(a);
        }
        if (dead_man && now >= next_dead) {
          next_dead = now + std::chrono::seconds(10);
          try { act({{"type", "scheduleCancel"}, {"time", u64(now_us() / MS) + 30000}}); }
          catch (const std::exception& e) {
            dead_man = false;
            std::cerr << "WARN exchange-side dead man's switch unavailable, run `mm guard`: " << e.what() << std::endl;
          }
        }
      } catch (const std::exception& e) {
        std::cerr << "WARN gateway worker: " << e.what() << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(1));
      }
    }
  }
};
