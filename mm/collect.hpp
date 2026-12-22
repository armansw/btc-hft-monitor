// Recording several venues side by side on one clock, joining the captures, and judging whether they can be trusted.
#pragma once
#include "feed.hpp"
#include "record.hpp"
#include <algorithm>
#include <condition_variable>
#include <ctime>
#include <filesystem>

// The coin behind a ticker, and how many coins one contract unit stands for: 1000PEPEUSDT, kPEPE and SHIB1000USDT.
struct Coin { string name; double mult = 1; };
inline Coin coin_of(string s) {
  auto alpha = [&](size_t i) { return i < s.size() && isalpha(uint8_t(s[i])); };
  if (s.size() > 4 && s.ends_with("USDT")) {
    s.resize(s.size() - 4);
    for (auto [p, m] : {std::pair{"1000000", 1e6}, {"100000", 1e5}, {"10000", 1e4}, {"1000", 1e3}, {"1M", 1e6}})
      if (s.starts_with(p) && alpha(strlen(p))) return {s.substr(strlen(p)), m};
    if (s.size() > 4 && s.ends_with("1000")) return {s.substr(0, s.size() - 4), 1e3};
  } else if (s[0] == 'k' && s.size() > 1 && isupper(uint8_t(s[1]))) return {s.substr(1), 1e3};
  return {s, 1};
}

using Picks = std::map<string, vector<Sym>>;  // venue -> symbols
// `want`: a count ("60") or a list ("BTC,ETH"). A coin needs at least two venues, or one if only one is recorded.
inline Picks match_coins(const Picks& all, const string& want) {
  struct Listing { string venue; Sym s; double px; };
  std::map<string, vector<Listing>> coins;
  for (auto& [v, syms] : all) for (auto& s : syms) {
    Coin c = coin_of(s.name);
    auto& l = coins[c.name];
    Listing x{v, s, s.px / c.mult};
    auto same = std::find_if(l.begin(), l.end(), [&](auto& o) { return o.venue == v; });
    if (same == l.end()) l.push_back(x);
    else if (same->s.day_usd < s.day_usd) *same = x;
  }
  bool count = !want.empty() && std::all_of(want.begin(), want.end(), [](char c) { return isdigit(uint8_t(c)); });
  vector<std::pair<double, string>> rank;
  for (auto& [name, l] : coins) {
    auto top = std::max_element(l.begin(), l.end(), [](auto& a, auto& b) { return a.s.day_usd < b.s.day_usd; });
    double px = top->px, usd = 0;
    std::erase_if(l, [&](auto& x) {  // one ticker, two different coins
      bool off = !(std::abs(x.px / px - 1) < .1);
      if (off && (count || Config::listed(want, name))) std::cerr << "WARN " << x.venue << " " << x.s.name << " is priced unlike the same ticker elsewhere, left out" << std::endl;
      return off;
    });
    for (auto& x : l) usd += x.s.day_usd;
    if (l.size() >= std::min<size_t>(2, all.size()) && (count || Config::listed(want, name))) rank.push_back({name == "BTC" ? 1e300 : usd, name});
  }
  std::sort(rank.rbegin(), rank.rend());
  if (count) rank.resize(std::min(rank.size(), size_t(std::stoul(want))));
  Picks out;
  for (auto& [_, name] : rank) for (auto& x : coins[name]) out[x.venue].push_back(x.s);
  for (auto& [v, _] : all) if (out[v].empty()) throw std::runtime_error("no coins to record on " + v);
  return out;
}
inline vector<Sym> venue_universe(const string& v, const Host* test) {
  Config c;
  c.ref = "none"; c.min_day_usd = 0; c.max_symbols = 5000; c.max_pos_usd = 1e9;
  Host h = test ? *test : Hosts(v, true).rest;
  return v == "binance" ? bn_universe(h, c) : v == "bybit" ? by_universe(h, c) : hl_universe(h, c);
}

// One set of files, one per venue, fed by its own connections and written by its own thread.
struct Session {
  struct Track {
    string venue;
    std::filesystem::path path;  // final name. ".part" is appended until the file is complete
    Writer w;
    std::unique_ptr<Feed> feed;
    i64 last = 0;
    std::atomic<u64> events{0};
    std::atomic<i64> heard, bytes{0};
    Track(const string& v, const std::filesystem::path& p, const vector<Sym>& s) : venue(v), path(p), w(p.string() + ".part", s, true), heard(now_us()) {}
  };
  vector<std::unique_ptr<Track>> tracks;

  Session(const std::filesystem::path& dir, const Picks& picks, const Host* test) {
    char stamp[32];
    time_t t = time_t(now_us() / SEC);
    strftime(stamp, sizeof stamp, "%Y%m%dT%H%M%S", gmtime(&t));
    for (auto& [v, syms] : picks) tracks.push_back(std::make_unique<Track>(v, dir / (v + "-" + stamp + ".mmr.zst"), syms));
    th_ = std::thread([this] { run(); });
    size_t i = 0;
    for (auto& [v, syms] : picks) {
      Track* k = tracks[i++].get();
      Hosts h(v, true);
      if (test) h.stream = *test;
      k->feed = std::make_unique<Feed>(h, v, syms, [this, k](const Event& e) {
        { std::lock_guard g(m_); q_.push_back({k, e}); }
        cv_.notify_one();
      });
    }
  }
  ~Session() { halt(); }
  // Every venue connected and talking.
  bool ready() const { return std::all_of(tracks.begin(), tracks.end(), [](auto& t) { return t->events && t->feed->up() == int(t->feed->conns.size()); }); }
  void check() { if (failed_) { halt(); std::rethrow_exception(err_); } }
  void close() {  // complete the files and give them their final names
    halt();
    if (err_) std::rethrow_exception(err_);
    for (auto& t : tracks) t->w.close(), std::filesystem::rename(t->path.string() + ".part", t->path);
  }

 private:
  std::mutex m_;
  std::condition_variable cv_;
  vector<std::pair<Track*, Event>> q_;
  bool stop_ = false;
  std::atomic<bool> failed_{false};
  std::exception_ptr err_;
  std::thread th_;
  void halt() {
    for (auto& t : tracks) if (t->feed) t->feed->stop();
    { std::lock_guard g(m_); stop_ = true; }
    cv_.notify_one();
    if (th_.joinable()) th_.join();
  }
  void run() try {
    vector<std::pair<Track*, Event>> batch;
    i64 flushed = now_us();
    for (bool end = false; !end;) {
      batch.clear();
      {
        std::unique_lock g(m_);
        cv_.wait_for(g, std::chrono::milliseconds(200), [&] { return stop_ || !q_.empty(); });
        std::swap(batch, q_);
        end = stop_ && batch.empty();
      }
      for (auto& [t, e] : batch) {
        t->last = e.t = std::max(e.t, t->last);  // connections may interleave by microseconds
        t->w.write(e);
        t->events++;
        if (e.type != Ev::Gap) t->heard = e.t;
      }
      if (now_us() - flushed > 10 * SEC) {
        flushed = now_us();
        for (auto& t : tracks) { t->w.flush(); std::error_code c; t->bytes = i64(std::filesystem::file_size(t->path.string() + ".part", c)); }
      }
    }
  } catch (...) { err_ = std::current_exception(); failed_ = true; }
};

// Adds another venue's best bid and ask to a capture as reference prices, so research, arena and backtest can use `refgap`.
inline int join_captures(Reader& a, Reader& b, const string& out) {
  std::map<string, vector<std::pair<uint16_t, double>>> to;  // coin -> traded symbols and their multiplier
  for (size_t i = 0; i < a.syms.size(); i++) { Coin c = coin_of(a.syms[i].name); to[c.name].push_back({uint16_t(i), c.mult}); }
  struct Map { int sym = -1; double k = 1; i64 x = 0, t = 0; Lvl bid, ask; };
  vector<Map> map(b.syms.size());
  int n = 0;
  auto syms = a.syms;
  for (size_t i = 0; i < b.syms.size(); i++) {
    Coin c = coin_of(b.syms[i].name);
    if (auto it = to.find(c.name); it != to.end())
      for (auto& [s, mult] : it->second) if (map[i].sym < 0) map[i].sym = s, map[i].k = mult / c.mult, syms[s].ref = b.syms[i].name, n++;
  }
  if (!n) throw std::runtime_error("the captures have no coin in common");
  Writer w(out, syms, out.ends_with(".zst"));
  Event x, y;
  bool more = a.next(x), other = b.next(y);
  u64 refs = 0, inside = 0;
  if (!more) throw std::runtime_error("empty capture");
  while (more) {
    if (other && y.t <= x.t) {
      Map& m = map[y.sym];
      if (m.sym >= 0 && (y.type == Ev::Book || y.type == Ev::Bbo) && y.nb && y.na && y.x >= m.x) {
        m.x = y.x;
        Event r;
        r.t = y.t; r.x = y.x; r.sym = uint16_t(m.sym); r.type = Ev::Ref; r.nb = r.na = 1;
        r.bid[0] = {y.bid[0].px * m.k, y.bid[0].sz / m.k}; r.ask[0] = {y.ask[0].px * m.k, y.ask[0].sz / m.k};
        // Same thinning as the live reference feed: size-only changes once a second.
        if (r.bid[0].px != m.bid.px || r.ask[0].px != m.ask.px || r.t - m.t >= SEC) w.write(r), refs++, m.bid = r.bid[0], m.ask = r.ask[0], m.t = r.t;
      }
      other = b.next(y);
    } else {
      if (refs && other) inside++;
      w.write(x);
      more = a.next(x);
    }
  }
  w.close();
  if (!refs) throw std::runtime_error("the captures do not overlap in time");
  std::cerr << n << " coins joined, " << refs << " reference prices" << std::endl;
  if (!inside) std::cerr << "WARN hardly any overlap in time" << std::endl;
  return 0;
}

// Prints what a capture holds and returns what is wrong with it.
inline vector<string> inspect(const string& path) {
  Reader r(path);
  struct S { i64 first = 0, last = 0, quiet = 0, down = 0, hole = 0; int open = 0; u64 trades = 0; };
  vector<S> s(r.syms.size());
  vector<double> delay;
  u64 n = 0, crossed = 0, gaps = 0;
  i64 t0 = 0, t1 = 0;
  for (Event e; r.next(e); n++) {
    if (!t0) t0 = e.t;
    t1 = e.t;
    S& k = s[e.sym];
    if (e.type == Ev::Gap) {
      if (e.side < 0) { if (!k.open++) k.down = e.t; gaps++; }
      else if (k.open && !--k.open) k.hole += e.t - k.down;
    } else if (e.type == Ev::Trade) k.trades++;
    else if (e.type == Ev::Book || e.type == Ev::Bbo) {
      if (!k.first) k.first = e.t; else k.quiet = std::max(k.quiet, e.t - k.last);
      k.last = e.t;
      crossed += e.nb && e.na && e.bid[0].px >= e.ask[0].px;
      if (n % 64 == 0) delay.push_back(double(e.t - e.x) / MS);
    }
  }
  vector<string> bad;
  if (!n) return {"empty"};
  double span = double(t1 - t0) / SEC, worst = 0;
  string mute, thin;
  int muted = 0, thins = 0;
  i64 quiet = 0;
  string who;
  u64 trades = 0;
  for (size_t i = 0; i < s.size(); i++) {
    S& k = s[i];
    trades += k.trades;
    if (!k.first) { if (muted++ < 5) mute += " " + r.syms[i].name; continue; }
    if (k.open) k.hole += t1 - k.down;
    double missing = double(k.hole + (k.first - t0)) / SEC;
    worst = std::max(worst, missing);
    if (missing > std::max(2., .01 * span)) { if (thins++ < 5) thin += " " + r.syms[i].name; }
    if (k.quiet > quiet) quiet = k.quiet, who = r.syms[i].name;
  }
  auto q = [&](double p) { if (delay.empty()) return 0.; std::sort(delay.begin(), delay.end()); return delay[size_t(p * double(delay.size() - 1))]; };
  if (muted) bad.push_back(std::to_string(muted) + " symbols without a single quote:" + mute);
  if (thins) bad.push_back(std::to_string(thins) + " symbols missing more than 1% of the time:" + thin);
  if (q(.5) < 0) bad.push_back("quotes arrive before they were sent: this machine's clock is wrong");
  if (double(crossed) > .001 * double(n)) bad.push_back("crossed books: " + std::to_string(crossed));
  if (!trades) bad.push_back("no trades");
  printf("%s\n  %.2f h, %zu symbols, %.1fM events, %llu trades, %.0f MB on disk\n", path.c_str(), span / 3600, s.size(), double(n) / 1e6,
         static_cast<unsigned long long>(trades), double(std::filesystem::file_size(path)) / 1e6);
  printf("  connection losses: %llu symbol-gaps, worst symbol missed %.1f s. Longest quiet: %s %.1f s\n", static_cast<unsigned long long>(gaps), worst, who.c_str(), double(quiet) / SEC);
  printf("  delay exchange to here, ms: median %.1f, p90 %.1f, p99 %.1f\n", q(.5), q(.9), q(.99));
  for (auto& b : bad) printf("  PROBLEM %s\n", b.c_str());
  if (bad.empty()) printf("  OK\n");
  return bad;
}
