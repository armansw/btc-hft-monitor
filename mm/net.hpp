// TLS-only HTTP and self-reconnecting WebSocket clients. Certificates are always verified.
// Honours HTTPS_PROXY (CONNECT) and SSL_CERT_FILE.
#pragma once
#include "types.hpp"
#include <atomic>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <deque>
#include <functional>
#include <map>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>
namespace net = boost::asio;
namespace beast = boost::beast;
namespace http = beast::http;
namespace ws = beast::websocket;
using Tcp = net::ip::tcp;
using Tls = beast::ssl_stream<beast::tcp_stream>;

// Low-latency mode. A sleeping thread takes tens of microseconds to wake, so two threads never sleep: the engine, and this
// one, which polls every connection. Each keeps one CPU core at 100%.
inline void relax() {
#if defined(__x86_64__)
  __builtin_ia32_pause();
#elif defined(__aarch64__)
  __asm__ volatile("yield");
#endif
}
inline void pin(int cpu) {  // -1: any
  cpu_set_t s;
  CPU_ZERO(&s);
  if (cpu >= 0) CPU_SET(cpu, &s);
  else for (int i = 0; i < CPU_SETSIZE; i++) CPU_SET(i, &s);
  if (int e = pthread_setaffinity_np(pthread_self(), sizeof s, &s)) throw std::runtime_error("cannot use CPU " + std::to_string(cpu) + ": " + strerror(e));
}
class Spinner {
 public:
  inline static Spinner* active = nullptr;  // when set, connections started from then on are polled here
  explicit Spinner(int cpu) : cpu_(cpu), th_([this] { run(); }) { active = this; }
  ~Spinner() { active = nullptr; end_ = true; th_.join(); }
  void add(net::io_context* io) { change([&] { ios_.push_back(io); }); }
  void remove(net::io_context* io) { change([&] { std::erase(ios_, io); }); }  // `io` does not run any more once this returns
  // The name resolver starts a thread of its own, which would inherit our core and fight us for it.
  static void about_to_start_thread() { if (loose_ && !*loose_) *loose_ = true, pin(-1); }

 private:
  inline static thread_local bool* loose_ = nullptr;
  int cpu_;
  std::mutex m_;
  std::atomic<int> waiting_{0};
  std::atomic<bool> end_{false};
  vector<net::io_context*> ios_;
  std::thread th_;  // last: starts running at once
  template <class F> void change(F f) {
    waiting_++;
    { std::lock_guard g(m_); f(); }
    waiting_--;
  }
  void run() {
    bool loose = false;
    loose_ = &loose;
    try { pin(cpu_); } catch (const std::exception& e) { std::cerr << "WARN " << e.what() << std::endl; }
    while (!end_) {
      while (waiting_ && !end_) std::this_thread::yield();  // the lock is almost never free otherwise
      std::lock_guard g(m_);
      for (auto* io : ios_) io->poll();
      if (loose) { loose = false; try { pin(cpu_); } catch (const std::exception&) {} }
      relax();
    }
  }
};

struct Host {
  string name, port = "443";
  Host() = default;
  Host(const string& s) {
    auto c = s.find(':');
    name = s.substr(0, c);
    if (c != string::npos) port = s.substr(c + 1);
  }
  string header() const { return port == "443" ? name : name + ":" + port; }
};
inline net::ssl::context tls_context() {
  net::ssl::context c(net::ssl::context::tls_client);
  c.set_default_verify_paths();
  c.set_verify_mode(net::ssl::verify_peer);
  return c;
}
inline net::awaitable<void> connect_tls(Tls& s, Host h) {
  auto ex = co_await net::this_coro::executor;
  auto& tcp = beast::get_lowest_layer(s);
  tcp.expires_after(std::chrono::seconds(10));
  const char* p = getenv("HTTPS_PROXY");
  if (!p) p = getenv("https_proxy");
  string proxy = p && h.name != "localhost" ? p : "";
  if (auto i = proxy.find("://"); i != string::npos) proxy = proxy.substr(i + 3);
  while (!proxy.empty() && proxy.back() == '/') proxy.pop_back();
  Host target = proxy.empty() ? h : Host(proxy);
  Tcp::resolver res(ex);
  Spinner::about_to_start_thread();
  auto eps = co_await res.async_resolve(target.name, target.port, net::use_awaitable);
  co_await tcp.async_connect(eps, net::use_awaitable);
  tcp.socket().set_option(Tcp::no_delay(true));
  if (!proxy.empty()) {
    string to = h.name + ":" + h.port;
    http::request<http::empty_body> q{http::verb::connect, to, 11};
    q.set(http::field::host, to);
    co_await http::async_write(tcp, q, net::use_awaitable);
    beast::flat_buffer b;
    http::response_parser<http::empty_body> r;
    r.skip(true);
    co_await http::async_read_header(tcp, b, r, net::use_awaitable);
    if (r.get().result_int() != 200)
      throw std::runtime_error("proxy refused " + h.name + ": " + std::to_string(r.get().result_int()));
  }
  if (!SSL_set_tlsext_host_name(s.native_handle(), h.name.c_str())) throw std::runtime_error("SNI");
  s.set_verify_callback(net::ssl::host_name_verification(h.name));
  co_await s.async_handshake(net::ssl::stream_base::client, net::use_awaitable);
}
// One request on a fresh connection. Throws on any failure, including a non-200 answer.
inline string https(const Host& h, const string& path, const string& body = "", http::verb verb = http::verb::unknown,
                    const string& key = "") {
  net::io_context io;
  auto ctx = tls_context();
  string out;
  std::exception_ptr err;
  net::co_spawn(io, [&]() -> net::awaitable<void> {
    Tls s(io, ctx);
    co_await connect_tls(s, h);
    if (verb == http::verb::unknown) verb = body.empty() ? http::verb::get : http::verb::post;
    http::request<http::string_body> q{verb, path, 11};
    if (!key.empty()) q.set("X-MBX-APIKEY", key);
    q.set(http::field::host, h.header());
    q.set(http::field::user_agent, "mm");
    q.set(http::field::content_type, "application/json");
    q.body() = body;
    q.prepare_payload();
    beast::get_lowest_layer(s).expires_after(std::chrono::seconds(15));
    co_await http::async_write(s, q, net::use_awaitable);
    beast::flat_buffer b;
    http::response_parser<http::string_body> r;
    r.body_limit(64 << 20);
    co_await http::async_read(s, b, r, net::use_awaitable);
    if (r.get().result_int() != 200)
      throw std::runtime_error(h.name + path.substr(0, path.find('?')) + " HTTP " + std::to_string(r.get().result_int()) + " " +
                               r.get().body().substr(0, 200));
    out = std::move(r.get().body());
  }, [&](std::exception_ptr e) { err = e; });
  io.run();
  if (err) std::rethrow_exception(err);
  return out;
}

class Ws {
 public:
  std::function<vector<string>()> on_open = [] { return vector<string>{}; };
  std::function<void(std::string_view, i64)> on_msg;
  std::function<void()> on_down = [] {};
  std::function<string()> path;  // evaluated before every connection attempt
  string ping;  // application-level heartbeat, sent every 20 s when set
  std::atomic<bool> up{false};

  Ws(Host h, string p) : path([p] { return p; }), host_(std::move(h)), ctx_(tls_context()) {}
  ~Ws() { stop(); }
  void start() {
    net::co_spawn(io_, loop(), net::detached);
    if ((spin_ = Spinner::active)) spin_->add(&io_);
    else th_ = std::thread([this] { io_.run(); });
  }
  void stop() {
    if (spin_) std::exchange(spin_, nullptr)->remove(&io_);
    if (!th_.joinable()) return;
    net::post(io_, [this] { io_.stop(); });
    th_.join();
  }
  void send(string m) {  // dropped while disconnected; order recovery handles the consequences
    net::post(io_, [this, m = std::move(m)]() mutable { enqueue(std::move(m)); });
  }

 private:
  using Stream = ws::stream<Tls>;
  Host host_;
  net::io_context io_;
  net::ssl::context ctx_;
  std::thread th_;
  Spinner* spin_ = nullptr;
  std::shared_ptr<Stream> s_;
  std::deque<string> q_;
  bool writing_ = false;

  void enqueue(string m) {
    if (!s_) return;
    q_.push_back(std::move(m));
    if (!writing_) writing_ = true, net::co_spawn(io_, drain(s_), net::detached);
  }
  net::awaitable<void> drain(std::shared_ptr<Stream> s) {
    try {
      while (s == s_ && !q_.empty()) {
        string m = std::move(q_.front());
        q_.pop_front();
        co_await s->async_write(net::buffer(m), net::use_awaitable);
      }
    } catch (const std::exception&) {}  // the reader sees the same failure and reconnects
    if (s == s_) writing_ = false;
  }
  net::awaitable<void> heartbeat(std::shared_ptr<Stream> s) {
    net::steady_timer t(io_);
    while (s == s_) {
      t.expires_after(std::chrono::seconds(20));
      co_await t.async_wait(net::use_awaitable);
      if (s == s_) enqueue(ping);
    }
  }
  net::awaitable<void> loop() {
    int fails = 0;
    for (;;) {
      try {
        string target = path();
        auto s = std::make_shared<Stream>(io_, ctx_);
        co_await connect_tls(s->next_layer(), host_);
        beast::get_lowest_layer(*s).expires_never();
        s->set_option(ws::stream_base::timeout{std::chrono::seconds(10), std::chrono::seconds(15), true});
        s->read_message_max(16 << 20);
        co_await s->async_handshake(host_.header(), target, net::use_awaitable);
        s_ = s; q_.clear(); writing_ = false;
        for (auto& m : on_open()) enqueue(m);
        up = true; fails = 0;
        if (!ping.empty()) net::co_spawn(io_, heartbeat(s), net::detached);
        beast::flat_buffer b;
        for (;;) {
          b.clear();
          co_await s->async_read(b, net::use_awaitable);
          on_msg({static_cast<const char*>(b.data().data()), b.size()}, now_us());
        }
      } catch (const std::exception& e) {
        std::cerr << "ws " << host_.name << ": " << e.what() << std::endl;
      }
      s_.reset();
      if (up.exchange(false)) on_down();
      net::steady_timer t(io_, std::chrono::milliseconds(500 << std::min(fails++, 6)));
      co_await t.async_wait(net::use_awaitable);
    }
  }
};
