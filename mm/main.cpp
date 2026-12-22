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
  record FILE [--seconds N]           capture public data for research
  backtest FILE [--alpha A] [--json OUT] [--journal OUT] [--block SECONDS]
  features FILE OUT                   export features for model fitting
  synth FILE [--seed N] [--seconds N] [--lag S] [--impact BP] [--n N]   artificial market, for tests only
  paper [--alpha A] [--seconds N]     real market data, simulated orders
  live [--alpha A] [--seconds N]      real orders on testnet
  live --mainnet --passport FILE      real money. --no-passport skips the evidence check
  guard [--mainnet]                   separate watchdog: cancels all orders if `live` stops responding
  flatten [--mainnet]                 cancel all orders and close all positions
alpha A: none, weights.json or plugin.so. Files are written to --dir (default ./run).
live, guard and flatten read HL_ADDRESS and HL_AGENT_KEY from the environment.
)";

struct Args {
  vector<string> pos;
  std::map<string, string> opt;
  bool has(const string& k) const { return opt.count(k) > 0; }
  string get(const string& k, const string& d) const { auto i = opt.find(k); return i == opt.end() ? d : i->second; }
};
static Args parse(int c, char** v, Json& cfg) {
  static const std::set<string> flags{"mainnet", "no-passport"},
      valued{"config", "set", "seconds", "alpha", "json", "journal", "block", "seed", "lag", "n", "impact", "dir", "passport", "host"};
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
static Host venue(const Args& a) {
  return Host(a.get("host", a.has("mainnet") || (a.pos[0] != "live" && a.pos[0] != "guard" && a.pos[0] != "flatten")
                                ? "api.hyperliquid.xyz" : "api.hyperliquid-testnet.xyz"));
}
static string env(const char* k) {
  const char* v = getenv(k);
  if (!v || !*v) throw std::runtime_error(string(k) + " is not set");
  return v;
}

struct Down {};
using Msg = std::variant<Event, Report, Account, Down>;
struct Queue {
  std::mutex m;
  std::condition_variable cv;
  vector<Msg> v;
  void push(Msg x) {
    { std::lock_guard g(m); v.push_back(std::move(x)); }
    cv.notify_one();
  }
  void take(vector<Msg>& out, int ms) {
    out.clear();
    std::unique_lock g(m);
    cv.wait_for(g, std::chrono::milliseconds(ms), [&] { return !v.empty(); });
    std::swap(out, v);
  }
};

static int record(const Args& a, const Config& cfg) {
  Queue q;
  auto syms = universe(venue(a), cfg);
  Writer w(a.pos.at(1), syms);
  Feed feed(venue(a), syms, [&](const Event& e) { q.push(e); });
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
  if (live) {
    if (fs::exists(dir / "HALTED")) throw std::runtime_error("previous session halted: " + slurp(dir / "HALTED") + "Investigate, then delete " + (dir / "HALTED").string());
    if (a.has("mainnet")) check_passport(a, cfg, raw, alpha);
  }
  Host host = venue(a);
  auto syms = universe(host, cfg);
  Queue q;
  std::unique_ptr<Sim> sim;
  std::unique_ptr<Hl> hl;
  Gateway* gw;
  if (live) {
    hl = std::make_unique<Hl>(host, a.has("mainnet"), env("HL_ADDRESS"), env("HL_AGENT_KEY"), syms);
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
    hl->check_clock();
    if (int n = hl->cancel_everything()) std::cerr << "cancelled " << n << " leftover orders" << std::endl;
    Account acc = hl->state();
    if (hl->foreign_positions()) throw std::runtime_error("account holds positions outside the traded universe, close them first");
    if (acc.value <= 0) throw std::runtime_error("account has no perp collateral");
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
    for (auto& [s, p] : acc.pos) {
      eng.book[size_t(s)].pos = eng.book[size_t(s)].inherited = p;
      std::cerr << "inherited position " << syms[size_t(s)].name << " " << p << std::endl;
    }
  }
  auto feed = std::make_unique<Feed>(host, syms, [&](const Event& e) { q.push(e); });
  if (live) hl->start();
  i64 end = now_us() + i64(std::stod(a.get("seconds", "1e9")) * SEC), next = 0, stop_by = 0, last = 0;
  bool told = false;
  vector<Msg> batch;
  auto deliver = [&](const Report& r) { eng.on_report(r); };
  while (true) {
    q.take(batch, 20);
    for (auto& m : batch) {
      if (auto* e = std::get_if<Event>(&m)) {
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
      } else eng.on_disconnect(now_us());
    }
    eng.on_timer(now_us());
    if (hl) hl->flush();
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
      r["feeds_up"] = feed->up(); r["feeds"] = feed->conns.size(); r["bad_messages"] = feed->bad.load();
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
  r["t"] = now_us() / SEC; r["mode"] = "stopped";
  write_atomic(dir / "status.json", r.dump(1));
  std::cout << r.dump(1) << std::endl;
  return rc;
}

static int guard(const Args& a) {
  fs::path f = fs::path(a.get("dir", "run")) / "status.json";
  vector<Sym> none;
  Hl hl(venue(a), a.has("mainnet"), env("HL_ADDRESS"), env("HL_AGENT_KEY"), none);
  std::cerr << "guarding " << f << std::endl;
  bool fired = false;
  while (!g_signal) {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    try {
      if (!fs::exists(f)) continue;
      Json s = Json::parse(slurp(f));
      bool stale = s.at("mode") != "stopped" && now_us() / SEC - s.at("t").get<i64>() > 10;
      if (stale && !fired) {
        int n = hl.cancel_everything();  // throws and is retried until it works
        fired = true;
        alert("trading process stopped responding, guard cancelled " + std::to_string(n) + " orders. Positions are NOT closed.");
      }
      if (!stale) fired = false;
    } catch (const std::exception& e) { std::cerr << "WARN guard: " << e.what() << std::endl; }
  }
  return 0;
}

static int flatten(const Args& a) {
  Host h = venue(a);
  vector<Sym> syms;
  Json u = info(h, {{"type", "meta"}}).at("universe");
  for (size_t i = 0; i < u.size(); i++) syms.push_back({u[i].at("name"), "", int(i), u[i].at("szDecimals"), 0});
  Hl hl(h, a.has("mainnet"), env("HL_ADDRESS"), env("HL_AGENT_KEY"), syms);
  hl.cancel_everything();
  for (int pass = 0; pass < 3; pass++) {
    auto st = hl.state();
    if (st.pos.empty()) { std::cerr << "flat" << std::endl; return 0; }
    Json mids = info(h, {{"type", "allMids"}});
    vector<Order> v;
    for (auto& [s, p] : st.pos) {
      auto& y = syms[size_t(s)];
      int side = p > 0 ? -1 : 1;
      v.push_back({u64(v.size() + 1 + size_t(pass) * 1000), s, side, round_px(num(mids.at(y.name)) * (1 + side * .01), y.sz_dec, side), std::abs(p), true});
    }
    std::cerr << hl.act(hl.order_action(v)).dump() << std::endl;
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  if (hl.state().pos.empty()) return 0;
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
    for (auto& s : universe(venue(a), cfg)) printf("%-10s $%.1fM/day  ref %s\n", s.name.c_str(), s.day_usd / 1e6, s.ref.empty() ? "-" : s.ref.c_str());
    return 0;
  }
  if (c == "record") return record(a, cfg);
  if (c == "paper" || c == "live") return trade(a, cfg, raw, c == "live");
  if (c == "guard") return guard(a);
  if (c == "flatten") return flatten(a);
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
