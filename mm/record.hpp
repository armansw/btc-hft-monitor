// Capture files: "MMREC1\n", u32 length, JSON symbol table, then packed events. Optionally zstd-compressed as a whole.
// A crash truncates the tail only; the reader stops at the last complete event.
#pragma once
#include "types.hpp"
#include <cstring>
#include <memory>
#include <unistd.h>
#include <zstd.h>
struct Writer {
  FILE* f;
  i64 bytes = 0;  // before compression
  Writer(const string& path, const vector<Sym>& syms, bool zst = false) : f(path == "-" ? stdout : fopen(path.c_str(), "wbx")) {
    if (!f) throw std::runtime_error("cannot create " + path + " (existing files are never overwritten)");
    if (zst) z_.reset(ZSTD_createCCtx()), out_.resize(ZSTD_CStreamOutSize());
    string j = Json(syms).dump();
    uint32_t n = uint32_t(j.size());
    raw("MMREC1\n", 7); raw(&n, 4); raw(j.data(), n);
    flush();
  }
  ~Writer() { try { close(); } catch (const std::exception&) {} }
  // Everything written so far becomes readable, even if we are killed afterwards.
  void flush() {
    if (z_) deflate(nullptr, 0, ZSTD_e_flush, f);
    if (fflush(f)) fail();
  }
  void close() {  // throws if the data did not reach the disk
    if (!f) return;
    FILE* g = std::exchange(f, nullptr);
    std::unique_ptr<FILE, int (*)(FILE*)> guard(g == stdout ? nullptr : g, fclose);
    if (z_) deflate(nullptr, 0, ZSTD_e_end, g);
    if (fflush(g) || (g != stdout && fsync(fileno(g)))) fail();
  }
  void raw(const void* p, size_t n) {
    if (z_) deflate(p, n, ZSTD_e_continue, f); else put(p, n, f);
    bytes += i64(n);
  }
  void write(const Event& e) {
    char b[24 + sizeof(Lvl) * 2 * DEPTH], *p = b;
    auto put = [&](const void* s, size_t n) { memcpy(p, s, n); p += n; };
    uint8_t h[4] = {uint8_t(e.type), uint8_t(e.side), e.nb, e.na};
    put(h, 4); put(&e.sym, 2); put(&e.t, 8); put(&e.x, 8);
    put(e.bid, e.nb * sizeof(Lvl)); put(e.ask, e.na * sizeof(Lvl));
    raw(b, size_t(p - b));
  }

 private:
  struct Free { void operator()(ZSTD_CCtx* c) const { ZSTD_freeCCtx(c); } };
  std::unique_ptr<ZSTD_CCtx, Free> z_;
  vector<char> out_;
  [[noreturn]] static void fail() { throw std::runtime_error("capture write failed, disk full?"); }
  static void put(const void* p, size_t n, FILE* to) { if (fwrite(p, 1, n, to) != n) fail(); }
  void deflate(const void* p, size_t n, ZSTD_EndDirective how, FILE* to) {
    ZSTD_inBuffer in{p, n, 0};
    for (;;) {
      ZSTD_outBuffer o{out_.data(), out_.size(), 0};
      size_t left = ZSTD_compressStream2(z_.get(), &o, &in, how);
      if (ZSTD_isError(left)) throw std::runtime_error(ZSTD_getErrorName(left));
      put(out_.data(), o.pos, to);
      if (how == ZSTD_e_continue ? in.pos == in.size : !left) return;
    }
  }
};
struct Reader {
  FILE* f;
  vector<Sym> syms;
  i64 last = 0;
  Reader(const string& path) : f(path == "-" ? stdin : fopen(path.c_str(), "rb")), file_(f && f != stdin ? f : nullptr, fclose) {
    char m[7]; uint32_t n;
    if (!f) throw std::runtime_error("cannot read " + path);
    in_.resize(1 << 17);
    size_ = fread(in_.data(), 1, in_.size(), f);
    if (size_ >= 4 && !memcmp(in_.data(), "\x28\xb5\x2f\xfd", 4)) z_.reset(ZSTD_createDCtx()), out_.resize(1 << 18);
    if (!get(m, 7) || memcmp(m, "MMREC1\n", 7) || !get(&n, 4) || n > 1 << 26) throw std::runtime_error("not a capture file: " + path);
    string j(n, 0);
    if (!get(j.data(), n)) throw std::runtime_error("truncated header");
    syms = Json::parse(j).get<vector<Sym>>();
  }
  bool next(Event& e) {
    uint8_t h[4]; char b[18];
    if (!get(h, 4) || !get(b, 18)) return false;
    e = {};
    e.type = Ev(h[0]); e.side = int8_t(h[1]); e.nb = h[2]; e.na = h[3];
    memcpy(&e.sym, b, 2); memcpy(&e.t, b + 2, 8); memcpy(&e.x, b + 10, 8);
    if (h[0] < 1 || h[0] > 6 || e.nb > DEPTH || e.na > DEPTH || e.sym >= syms.size() || e.t < last)
      throw std::runtime_error("corrupt capture");
    if (!get(e.bid, sizeof(Lvl) * e.nb) || !get(e.ask, sizeof(Lvl) * e.na)) return false;
    last = e.t;
    return true;
  }

 private:
  struct Free { void operator()(ZSTD_DCtx* c) const { ZSTD_freeDCtx(c); } };
  std::unique_ptr<FILE, int (*)(FILE*)> file_;
  std::unique_ptr<ZSTD_DCtx, Free> z_;
  vector<char> in_, out_;
  size_t size_ = 0, pos_ = 0, osize_ = 0, opos_ = 0;
  bool more() {  // refills the buffer `get` reads from
    for (;;) {
      if (pos_ == size_) pos_ = 0, size_ = fread(in_.data(), 1, in_.size(), f);
      if (!z_) return size_ > 0;
      ZSTD_inBuffer i{in_.data(), size_, pos_};
      ZSTD_outBuffer o{out_.data(), out_.size(), 0};
      size_t r = ZSTD_decompressStream(z_.get(), &o, &i);
      if (ZSTD_isError(r)) throw std::runtime_error("corrupt capture");
      pos_ = i.pos; opos_ = 0; osize_ = o.pos;
      if (osize_) return true;
      if (!size_) return false;
    }
  }
  bool get(void* to, size_t n) {
    char* p = static_cast<char*>(to);
    while (n) {
      auto& buf = z_ ? out_ : in_;
      size_t &pos = z_ ? opos_ : pos_, have = (z_ ? osize_ : size_) - pos, k = std::min(n, have);
      memcpy(p, buf.data() + pos, k);
      pos += k; p += k; n -= k;
      if (n && !more()) return false;
    }
    return true;
  }
};
