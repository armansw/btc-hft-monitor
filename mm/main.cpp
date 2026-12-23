#include "binance.hpp"
#include "collect.hpp"
#include "hl.hpp"
#include "run.hpp"
#include "synth.hpp"
#include <csignal>
#include <filesystem>
#include <iomanip>
#include <map>
#include <openssl/sha.h>
#include <sys/file.h>
#include <spawn.h>
#include <variant>
#include <fcntl.h>
namespace fs = std::filesystem;
extern char** environ;
static std::atomic<int> g_signal{0};

static const char* USAGE = R"(usage: mm COMMAND [args] [--config FILE] [--set key=value ...]
  universe                            list the perps that would be traded
  ping [--seconds N]                  measure feed and order latency from this machine
  collect DIR [--venues hyperliquid,binance,bybit] [--coins 60 | --coins BTC,ETH,...] [--seconds N]
                                      record several venues at once, compressed, new files every day at 00:00 UTC
  inspect FILE ...                    is this recording complete and usable?
  join TRADED REFERENCE OUT           add another venue's prices to a capture, for the refgap features
  record FILE [--seconds N]           capture public data of the configured venue into one file
  backtest FILE [--alpha A] [--json OUT] [--journal OUT] [--block SECONDS]
  features FILE OUT                   export features for model fitting
  synth FILE [--seed N] [--seconds N] [--lag S] [--impact BP] [--n N]   artificial market, for tests only
  paper [--alpha A] [--seconds N]     real market data, simulated orders
  live [--alpha A] [--seconds N]      real orders on testnet
  live --mainnet --passport FILE      real money. --no-passport skips the evidence check
  live ... --hold                     after a halt keep running, idle, until run/HALTED is deleted (for failover)
  paper|live ... --low-latency E,N    never sleep: the engine occupies CPU E and the network CPU N completely. Needs 4 CPUs
  guard [--mainnet]                   separate watchdog: cancels all orders if `live` stops responding
  flatten [--mainnet]                 cancel all orders and close all positions
alpha A: none, weights.json or plugin.so. Files are written to --dir (default ./run).
record, paper and universe use mainnet data unless --testnet is given.
The config key `venue` picks the exchange. Credentials come from the environment:
  hyperliquid: HL_ADDRESS, HL_AGENT_KEY    binance: BINANCE_API_KEY, BINANCE_API_SECRET
)";

struct Args {
  vector<string> pos;
  std::map<string, string> opt;
  bool has(const string& k) const { return opt.count(k) > 0; }
  string get(const string& k, const string& d) const { auto i = opt.find(k); return i == opt.end() ? d : i->second; }
};
static Args parse(int c, char** v, Json& cfg) {
  static const std::set<string> flags{"mainnet", "testnet", "no-passport", "hold"},
      valued{"config", "set", "seconds", "alpha", "json", "journal", "block", "seed", "lag", "n", "impact", "dir", "passport", "host", "venues", "coins", "rotate", "min-free-gb", "universe", "low-latency"};
  Args a;
  vector<string> sets;
  for (int i = 1; i < c; i++) {
    string s = v[i];
    if (!s.starts_with("--")) { a.pos.push_back(s); continue; }
    s = s.substr(2);
    if (flags.count(s)) { a.opt[s] = "1"; continue; }
    if (!valued.count(s) || i + 1 >= c) throw std::runtime_error("bad option --" + s);
    if (s == "set") sets.push_back(v[++i]); else a.opt[s] = v[++i];
  }
  cfg = a.has("config") ? Json::parse(slurp(a.opt["config"])) : Json::object();
  for (auto& s : sets) {
    auto e = s.find('=');
    if (e == string::npos) throw std::runtime_error("--set needs key=value");
    cfg[s.substr(0, e)] = s.substr(e + 1);
  }
  return a;
}
static string sha256(const string& s) {
  uint8_t h[32];
  SHA256(reinterpret_cast<const uint8_t*>(s.data()), s.size(), h);
  return hex(h, 32);
}
static void write_atomic(const fs::path& p, const string& s) {
  fs::path t = p; t += ".tmp";
  { std::ofstream f(t); f << s; if (!f.flush()) throw std::runtime_error("cannot write " + p.string()); }
  fs::rename(t, p);
}
static void alert(const string& msg) {  // MM_ALERT_CMD receives the message as its only argument
  std::cerr << "ALERT " << msg << std::endl;
  if (const char* c = getenv("MM_ALERT_CMD")) {
    char* av[] = {const_cast<char*>(c), const_cast<char*>(msg.c_str()), nullptr};
    pid_t p;
    if (posix_spawnp(&p, c, nullptr, nullptr, av, environ)) std::cerr << "WARN alert command failed" << std::endl;
  }
}
static Hosts venue(const Args& a, const Config& c) {
  bool trading = a.pos[0] == "live" || a.pos[0] == "guard" || a.pos[0] == "flatten";
  Hosts h(c.venue, a.has("mainnet") || (!trading && !a.has("testnet")));
  if (a.has("host")) h.rest = h.stream = h.orders = Host(a.get("host", ""));
  return h;
}
static string env(const char* k) {
  const char* v = getenv(k);
  if (!v || !*v) throw std::runtime_error(string(k) + " is not set");
  return v;
}

static std::unique_ptr<Live> connect(const Args& a, const Config& c, const vector<Sym>& syms) {
  Hosts h = venue(a, c);
  if (c.venue == "binance") return std::make_unique<Binance>(h, env("BINANCE_API_KEY"), env("BINANCE_API_SECRET"), syms, c);
  return std::make_unique<Hl>(h.rest, a.has("mainnet"), env("HL_ADDRESS"), env("HL_AGENT_KEY"), syms);
}

struct Down {};
struct Foreign { string what; };
using Msg = std::variant<Event, Report, Account, Down, Foreign>;
struct Queue {
  std::mutex m;
  std::condition_variable cv;
  vector<Msg> v;
  std::atomic<bool> any{false};
  void push(Msg x) {
    { std::lock_guard g(m); v.push_back(std::move(x)); any.store(true, std::memory_order_release); }
    cv.notify_one();
  }
  void take(vector<Msg>& out, int ms) {
    out.clear();
    std::unique_lock g(m);
    cv.wait_for(g, std::chrono::milliseconds(ms), [&] { return !v.empty(); });
    std::swap(out, v);
    any = false;
  }
  void poll(vector<Msg>& out) {  // never sleeps
    out.clear();
    if (!any.load(std::memory_order_acquire)) return relax();
    std::lock_guard g(m);
    std::swap(out, v);
    any = false;
  }
};
// From receiving a message to having acted on it, orders signed and handed to the connection. Microseconds.
struct Reaction {
  vector<i64> v;
  size_t n = 0;
  void add(i64 us) { if (v.size() < 4096) v.push_back(us); else v[n++ % 4096] = us; }
  Json report() const {
    if (v.empty()) return nullptr;
    auto s = v;
    std::sort(s.begin(), s.end());
    return {{"median", s[s.size() / 2]}, {"p99", s[s.size() * 99 / 100]}};
  }
};

static int record(const Args& a, const Config& cfg) {
  Queue q;
  auto syms = universe(venue(a, cfg), cfg);
  Writer w(a.pos.at(1), syms);
  Feed feed(venue(a, cfg), cfg.venue, syms, [&](const Event& e) { q.push(e); });
  i64 end = now_us() + i64(std::stod(a.get("seconds", "1e9")) * SEC), next = 0, n = 0, last = 0;
  vector<Msg> batch;
  while (!g_signal && now_us() < end) {
    q.take(batch, 200);
    for (auto& m : batch) {
      Event e = std::get<Event>(m);
      last = e.t = std::max(e.t, last);  // threads may interleave by microseconds
      w.write(e); n++;
    }
    if (now_us() > next) {
      next = now_us() + 10 * SEC;
      fflush(w.f);
      std::cerr << syms.size() << " symbols, " << feed.up() << "/" << feed.conns.size() << " feeds up, " << n
                << " events, " << w.bytes / 1000000 << " MB" << std::endl;
    }
  }
  feed.stop();
  return n ? 0 : 1;
}

// Runs unattended for months. Exit code 5: the disk is nearly full, and restarting would not help.
static int collect(const Args& a) {
  fs::path dir = a.pos.at(1);
  fs::create_directories(dir);
  int lock = open((dir / "lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) throw std::runtime_error("another recorder is using " + dir.string());
  for (auto& f : vector<fs::directory_entry>(fs::directory_iterator(dir), {}))  // left by a crash. Usable up to its last flush
    if (f.path().extension() == ".part") fs::rename(f.path(), fs::path(f.path()).replace_extension());
  std::unique_ptr<Host> test;
  if (a.has("host")) test = std::make_unique<Host>(a.get("host", ""));
  std::set<string> venues;
  std::stringstream list(a.get("venues", "hyperliquid,binance,bybit"));
  for (string v; std::getline(list, v, ',');) {
    if (v != "hyperliquid" && v != "binance" && v != "bybit") throw std::runtime_error("unknown venue " + v);
    venues.insert(v);
  }
  auto pick = [&] {
    Picks all;
    if (a.has("universe")) {
      Json j = Json::parse(slurp(a.get("universe", "")));
      for (auto& v : venues) for (auto& s : j.at(v)) all[v].push_back(s), all[v].back().px = s.at("px");
    } else for (auto& v : venues) try { all[v] = venue_universe(v, test.get()); }
      catch (const std::exception& e) { throw std::runtime_error(v + ": " + e.what()); }
    return match_coins(all, a.get("coins", "60"));
  };
  double min_free = std::stod(a.get("min-free-gb", "5")) * 1e9;
  auto full = [&] { return double(fs::space(dir).available) < min_free; };
  if (full()) { alert("recorder not started: less than " + a.get("min-free-gb", "5") + " GB free"); return 5; }
  i64 rotate = i64(std::stod(a.get("rotate", "86400")) * SEC), end = now_us() + i64(std::stod(a.get("seconds", "1e9")) * SEC);
  Picks picks = pick();
  auto now = std::make_unique<Session>(dir, picks, test.get());
  i64 next = (now_us() / rotate + 1) * rotate, report = 0, said = 0;
  std::map<string, bool> silent;
  auto nap = [] { std::this_thread::sleep_for(std::chrono::milliseconds(100)); };
  int code = 0;
  while (!g_signal && now_us() < end) {
    nap();
    now->check();
    if (now_us() >= next) {  // the new files start before the old ones end: a few seconds twice rather than missing
      next = (now_us() / rotate + 1) * rotate;
      try { picks = pick(); } catch (const std::exception& e) { alert(string("recorder keeps yesterday's coins: ") + e.what()); }
      auto fresh = std::make_unique<Session>(dir, picks, test.get());
      for (i64 by = now_us() + 30 * SEC; !g_signal && !fresh->ready() && now_us() < by;) nap(), now->check(), fresh->check();
      now->close();
      now = std::move(fresh);
    }
    if (now_us() < report) continue;
    report = now_us() + 10 * SEC;
    Json st = {{"t", now_us() / SEC}, {"free_gb", std::round(double(fs::space(dir).available) / 1e8) / 10}};
    for (auto& t : now->tracks) {
      double age = double(now_us() - t->heard) / SEC;
      st["venues"][t->venue] = {{"file", t->path.filename()}, {"up", t->feed->up()}, {"connections", t->feed->conns.size()}, {"symbols", picks[t->venue].size()},
                                {"events", t->events.load()}, {"mb", t->bytes / 1000000}, {"silent_s", std::round(age * 10) / 10}, {"bad_messages", t->feed->bad.load()}};
      if (bool s = age > 60; s != silent[t->venue]) silent[t->venue] = s, alert("recorder: " + t->venue + (s ? " has been silent for a minute" : " is back"));
    }
    write_atomic(dir / "status.json", st.dump(1));
    if (now_us() - said > 60 * SEC) said = now_us(), std::cerr << st.dump() << std::endl;
    if (full()) { alert("recorder stopped: less than " + a.get("min-free-gb", "5") + " GB free"); code = 5; break; }
  }
  now->close();
  return code;
}

// Latency as the strategy experiences it. feed: exchange timestamp to our receipt (needs a synced clock).
// order: round trip on the connection that carries orders. rtt_ms in the config should cover both.
static int ping(const Args& a, Config cfg) {
  cfg.ref = "none"; cfg.max_symbols = std::min(cfg.max_symbols, 10.);
  Hosts h = venue(a, cfg);
  auto syms = universe(h, cfg);
  std::mutex m;
  vector<double> feed_ms, order_ms;
  i64 sent = 0;
  Feed feed(h, cfg.venue, syms, [&](const Event& e) {
    if (e.type != Ev::Bbo) return;
    std::lock_guard g(m); feed_ms.push_back(double(e.t - e.x) / MS);
  });
  bool bn = cfg.venue == "binance";
  Ws w(h.orders, bn ? "/ws-fapi/v1" : "/ws");
  w.on_msg = [&](std::string_view, i64 t) { std::lock_guard g(m); if (sent) order_ms.push_back(double(t - sent) / MS), sent = 0; };
  w.start();
  i64 end = now_us() + i64(std::stod(a.get("seconds", "20")) * SEC);
  while (!g_signal && now_us() < end) {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    if (!w.up) continue;
    { std::lock_guard g(m); if (sent) continue; sent = now_us(); }
    w.send(bn ? R"({"id":"1","method":"ping"})" : R"({"method":"ping"})");
  }
  feed.stop(); w.stop();
  if (feed_ms.empty() || order_ms.empty()) throw std::runtime_error("no samples");
  auto q = [](vector<double>& v, double p) { std::sort(v.begin(), v.end()); return v[size_t(p * double(v.size() - 1))]; };
  printf("           median      p90      p99  samples\n");
  printf("feed  %9.1f%9.1f%9.1f%9zu  ms\n", q(feed_ms, .5), q(feed_ms, .9), q(feed_ms, .99), feed_ms.size());
  printf("order %9.1f%9.1f%9.1f%9zu  ms round trip\n", q(order_ms, .5), q(order_ms, .9), q(order_ms, .99), order_ms.size());
  printf("set rtt_ms to at least %.0f\n", std::ceil(q(feed_ms, .9) + q(order_ms, .9)));
  return 0;
}

// Passport: arena.py's signed-off evidence for exactly this alpha file and this config.
static void check_passport(const Args& a, const Config&, const Json& raw, const string& alpha) {
  if (a.has("no-passport")) { std::cerr << "WARN trading real money without evidence of an edge" << std::endl; return; }
  Json p = Json::parse(slurp(a.get("passport", "passport.json")));
  if (p.at("verdict") != "PASS") throw std::runtime_error("passport verdict is not PASS");
  if (p.at("alpha_sha256") != sha256(alpha == "none" ? "none" : slurp(alpha))) throw std::runtime_error("passport is for a different alpha");
  Json want = p.at("config");
  if (Json(want) != raw) throw std::runtime_error("passport is for a different config");
  if (now_us() / SEC - p.at("last_data").get<i64>() > 14 * 86400) throw std::runtime_error("passport evidence is older than 14 days");
}

static int trade(const Args& a, Config cfg, const Json& raw, bool live) {
  fs::path dir = a.get("dir", "run");
  fs::create_directories(dir);
  int lock = open((dir / "lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) throw std::runtime_error("another instance is using " + dir.string());
  string alpha = a.get("alpha", "none");
  // Behind a failover lock, exiting after a halt would hand the account to the standby, which would start
  // losing with a fresh limit. With --hold we keep the process, and so the lock, until a human deletes HALTED.
  auto hold = [&] {
    std::cerr << "holding until " << (dir / "HALTED").string() << " is deleted" << std::endl;
    while (!g_signal && fs::exists(dir / "HALTED")) std::this_thread::sleep_for(std::chrono::seconds(1));
  };
  if (live) {
    if (a.has("hold") && fs::exists(dir / "HALTED")) hold();
    if (fs::exists(dir / "HALTED")) throw std::runtime_error("previous session halted: " + slurp(dir / "HALTED") + "Investigate, then delete " + (dir / "HALTED").string());
    if (a.has("mainnet")) check_passport(a, cfg, raw, alpha);
  }
  int cpu = -1, net_cpu = -1;
  if (a.has("low-latency")) {
    string s = a.get("low-latency", "");
    int have = int(sysconf(_SC_NPROCESSORS_ONLN)), used = 0;
    if (sscanf(s.c_str(), "%d,%d%n", &cpu, &net_cpu, &used) != 2 || used != int(s.size()) || cpu == net_cpu || cpu < 0 || net_cpu < 0 || cpu >= have || net_cpu >= have)
      throw std::runtime_error("--low-latency needs two different CPU numbers below " + std::to_string(have) + ", such as 2,3");
    if (have < 4) throw std::runtime_error("--low-latency needs at least 4 CPUs: two are kept busy and the rest of the system needs its own");
  }
  Hosts host = venue(a, cfg);
  auto syms = universe(host, cfg);
  std::unique_ptr<Spinner> spin;  // must outlive every connection
  if (cpu >= 0) spin = std::make_unique<Spinner>(net_cpu);
  Queue q;
  std::unique_ptr<Sim> sim;
  std::unique_ptr<Live> hl;
  Gateway* gw;
  if (live) {
    hl = connect(a, cfg, syms);
    gw = hl.get();
  } else {
    sim = std::make_unique<Sim>(cfg, syms.size());
    gw = sim.get();
  }
  Engine eng(cfg, syms, load_alpha(alpha, syms), *gw);
  string stamp = std::to_string(now_us() / SEC);
  std::unique_ptr<FILE, int (*)(FILE*)> journal(fopen((dir / ("journal-" + stamp + ".csv")).c_str(), "wx"), fclose);
  if (!journal) throw std::runtime_error("cannot create journal");
  eng.journal = journal.get();
  double day_value = 0;
  i64 day = 0;
  auto new_day = [&](double value) {
    day = now_us() / SEC / 86400;
    day_value = value;
    write_atomic(dir / "day.json", Json{{"day", day}, {"start_value", value}}.dump());
  };
  std::unordered_map<int, int> mismatch;
  if (live) {
    hl->preflight();
    if (int n = hl->cancel_everything()) std::cerr << "cancelled " << n << " leftover orders" << std::endl;
    Account acc = hl->state();
    if (acc.value <= 0) throw std::runtime_error("account has no futures collateral");
    eng.own_in_book = true;
    eng.requests_left = hl->requests();
    // The daily loss limit survives restarts: a crash loop must not reset it.
    day = now_us() / SEC / 86400;
    fs::path f = dir / "day.json";
    if (fs::exists(f)) { Json d = Json::parse(slurp(f)); if (d.at("day") == day) day_value = d.at("start_value"); }
    if (!day_value) new_day(acc.value);
    eng.account_loss = day_value - acc.value;
    hl->on_report = [&](const Report& r) { q.push(r); };
    hl->on_account = [&](const Account& x) { q.push(x); };
    hl->on_disconnect = [&] { q.push(Down{}); };
    hl->on_foreign = [&](const string& s) { q.push(Foreign{s}); };
    for (auto& [s, p] : acc.pos) {
      eng.book[size_t(s)].pos = eng.book[size_t(s)].inherited = p;
      std::cerr << "inherited position " << syms[size_t(s)].name << " " << p << std::endl;
    }
  }
  auto feed = std::make_unique<Feed>(host, cfg.venue, syms, [&](const Event& e) { q.push(e); });
  if (live) hl->start();
  i64 end = now_us() + i64(std::stod(a.get("seconds", "1e9")) * SEC), next = 0, stop_by = 0, last = 0;
  bool told = false;
  vector<Msg> batch;
  auto deliver = [&](const Report& r) { eng.on_report(r); };
  Reaction react;
  vector<i64> came;
  i64 idle = 0;
  if (spin) pin(cpu);  // only now: threads started earlier would have inherited it
  while (true) {
    if (spin) {
      q.poll(batch);
      if (batch.empty() && now_us() - idle < MS) continue;  // timers need a look once a millisecond
      idle = now_us();
    } else q.take(batch, 20);
    came.clear();
    for (auto& m : batch) {
      if (auto* e = std::get_if<Event>(&m)) {
        came.push_back(e->t);
        last = e->t = std::max(e->t, last);
        if (sim) {
          sim->on_event(*e);
          for (size_t i = 0; i < sim->out.size(); i++) deliver(sim->out[i]);
          sim->out.clear();
        }
        eng.on_event(*e);
      } else if (auto* r = std::get_if<Report>(&m)) deliver(*r);
      else if (auto* x = std::get_if<Account>(&m)) {
        if (x->has_limit) eng.requests_left = x->requests_left;
        if (x->has_state) {
          if (now_us() / SEC / 86400 != day) new_day(x->value);
          eng.account_loss = day_value - x->value;
          for (size_t i = 0; i < syms.size(); i++) {
            Book& b = eng.book[i];
            auto p = x->pos.find(int(i));
            double pos = p == x->pos.end() ? 0 : p->second;
            bool quiet = x->t - b.last_fill > 10 * SEC;
            if (std::abs(pos - b.pos) < 1e-9 || !quiet) mismatch.erase(int(i));
            else if (++mismatch[int(i)] >= 3) eng.adopt_position(int(i), pos), mismatch.erase(int(i));
          }
        }
      } else if (auto* o = std::get_if<Foreign>(&m)) eng.halt("another client is trading this account (" + o->what + ")");
      else eng.on_disconnect(now_us());
    }
    eng.on_timer(now_us());
    if (hl) hl->flush();
    if (!came.empty()) { i64 done = now_us(); for (i64 t : came) react.add(done - t); }
    if (fs::exists(dir / "STOP")) eng.halt("STOP file");
    if (eng.halted && !told) {
      told = true;
      alert("market maker halted: " + eng.halt_reason);
      if (live) write_atomic(dir / "HALTED", eng.halt_reason + "\n");
    }
    i64 now = now_us();
    if (now > next) {
      next = now + SEC;
      Json r = eng.report();
      r["t"] = now / SEC; r["mode"] = live ? a.has("mainnet") ? "mainnet" : "testnet" : "paper";
      r["feeds_up"] = feed->up(); r["feeds"] = feed->conns.size(); r["bad_messages"] = feed->bad.load(); r["reaction_us"] = react.report();
      write_atomic(dir / "status.json", r.dump(1));
      fflush(journal.get());
      static int k = 0;
      if (k++ % 10 == 0)
        std::cerr << std::fixed << std::setprecision(2) << r["mode"].get<string>() << " feeds " << feed->up() << "/" << feed->conns.size()
                  << "  pnl $" << r["pnl_mid_usd"].get<double>() << "  fills " << r["fills"] << "  volume $" << r["volume_usd"].get<double>()
                  << "  markout30 " << r["markout_30s_bp"].get<double>() << "bp  gross $" << r["worst_gross_usd"].get<double>()
                  << "  requests " << eng.requests_left << (eng.halted ? "  HALTED" : "") << std::endl;
    }
    if (!eng.stopping && (g_signal || now > end)) {
      eng.stopping = true; stop_by = now + 15 * SEC;
      for (size_t i = 0; i < syms.size(); i++) eng.cancel_all(int(i));
      if (hl) hl->flush();
    }
    if (eng.stopping && (eng.no_orders() || now > stop_by)) break;
    if (eng.halted && eng.flat()) break;
  }
  feed->stop();
  int rc = eng.halted ? 3 : 0;
  if (hl) {
    hl->stop();
    if (hl->cancel_everything()) std::cerr << "WARN swept orders the engine had lost track of" << std::endl;
    for (auto& [s, p] : hl->state().pos)
      if (p) alert("position left open: " + syms[size_t(s)].name + " " + wire(p) + ". Run `mm flatten` to close."), rc = rc ? rc : 4;
  }
  Json r = eng.report();
  r["t"] = now_us() / SEC; r["mode"] = "stopped"; r["reaction_us"] = react.report();
  write_atomic(dir / "status.json", r.dump(1));
  std::cout << r.dump(1) << std::endl;
  if (live && eng.halted && a.has("hold")) hold();
  return rc;
}

static int guard(const Args& a, const Config& cfg) {
  fs::path f = fs::path(a.get("dir", "run")) / "status.json";
  auto hl = connect(a, cfg, {});
  std::cerr << "guarding " << f << std::endl;
  bool fired = false;
  while (!g_signal) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    try {
      if (!fs::exists(f)) continue;
      Json s = Json::parse(slurp(f));
      bool stale = s.at("mode") != "stopped" && now_us() / SEC - s.at("t").get<i64>() > 10;
      if (stale && !fired) {
        int n = hl->cancel_everything();  // throws and is retried until it works
        fired = true;
        alert("trading process stopped responding, guard cancelled " + std::to_string(n) + " orders. Positions are NOT closed.");
      }
      if (!stale) fired = false;
    } catch (const std::exception& e) { std::cerr << "WARN guard: " << e.what() << std::endl; }
  }
  return 0;
}

static int flatten(const Args& a, Config cfg) {
  cfg.symbols = "all"; cfg.exclude = ""; cfg.ref = "none"; cfg.min_day_usd = 0;  // close anything, traded or not
  cfg.max_symbols = 10000; cfg.max_pos_usd = 1e9;
  auto syms = universe(venue(a, cfg), cfg);
  auto hl = connect(a, cfg, syms);
  hl->cancel_everything();
  for (int pass = 0; pass < 4; pass++) {
    if (hl->state().pos.empty()) { std::cerr << "flat" << std::endl; return 0; }
    if (pass == 3) break;
    hl->close_all();
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  std::cerr << "positions remain, inspect the account" << std::endl;
  return 1;
}

int main(int argc, char** argv) try {
  Json raw;
  Args a = parse(argc, argv, raw);
  if (a.pos.empty()) { std::cerr << USAGE; return 2; }
  Config cfg = Config::from(raw);
  signal(SIGPIPE, SIG_IGN);
  signal(SIGCHLD, SIG_IGN);
  for (int s : {SIGINT, SIGTERM}) signal(s, [](int n) { if (g_signal.exchange(n)) _exit(130); });
  const string& c = a.pos[0];
  if (c == "universe") {
    for (auto& s : universe(venue(a, cfg), cfg)) printf("%-10s $%.1fM/day  ref %s\n", s.name.c_str(), s.day_usd / 1e6, s.ref.empty() ? "-" : s.ref.c_str());
    return 0;
  }
  if (c == "record") return record(a, cfg);
  if (c == "collect") return collect(a);
  if (c == "join") { Reader x(a.pos.at(1)), y(a.pos.at(2)); return join_captures(x, y, a.pos.at(3)); }
  if (c == "inspect") {
    bool bad = a.pos.size() < 2;
    for (size_t i = 1; i < a.pos.size(); i++) bad |= !inspect(a.pos[i]).empty();
    return bad;
  }
  if (c == "paper" || c == "live") return trade(a, cfg, raw, c == "live");
  if (c == "ping") return ping(a, cfg);
  if (c == "guard") return guard(a, cfg);
  if (c == "flatten") return flatten(a, cfg);
  if (c == "synth") {
    synth(a.pos.at(1), std::stoull(a.get("seed", "1")), std::stod(a.get("seconds", "3600")), std::stod(a.get("lag", "0")), std::stoi(a.get("n", "8")), std::stod(a.get("impact", "0")));
    return 0;
  }
  if (c == "features") {
    Reader r(a.pos.at(1));
    std::unique_ptr<FILE, int (*)(FILE*)> f(fopen(a.pos.at(2).c_str(), "wb"), fclose);
    if (!f) throw std::runtime_error("cannot write features");
    export_features(r, f.get());
    return 0;
  }
  if (c == "backtest") {
    Reader r(a.pos.at(1));
    std::unique_ptr<FILE, int (*)(FILE*)> j(a.has("journal") ? fopen(a.get("journal", "").c_str(), "w") : nullptr, [](FILE* f) { return f ? fclose(f) : 0; });
    Json out = backtest(r, cfg, a.get("alpha", "none"), j.get(), std::stod(a.get("block", "300")));
    if (a.has("json")) write_atomic(a.get("json", ""), out.dump());
    out.erase("curve");
    std::cout << out.dump(1) << std::endl;
    return 0;
  }
  std::cerr << USAGE;
  return 2;
} catch (const std::exception& e) {
  std::cerr << "error: " << e.what() << std::endl;
  return 1;
}
