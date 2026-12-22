// Capture files: "MMREC1\n", u32 length, JSON symbol table, then packed events.
// A crash truncates the tail only; the reader stops at the last complete event.
#pragma once
#include "types.hpp"
#include <cstring>
struct Writer {
  FILE* f;
  i64 bytes = 0;
  Writer(const string& path, const vector<Sym>& syms) : f(path == "-" ? stdout : fopen(path.c_str(), "wbx")) {
    if (!f) throw std::runtime_error("cannot create " + path + " (existing files are never overwritten)");
    string j = Json(syms).dump();
    uint32_t n = uint32_t(j.size());
    raw("MMREC1\n", 7); raw(&n, 4); raw(j.data(), n);
  }
  ~Writer() { if (f != stdout) fclose(f); else fflush(f); }
  void raw(const void* p, size_t n) {
    if (fwrite(p, 1, n, f) != n) throw std::runtime_error("capture write failed, disk full?");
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
};
struct Reader {
  FILE* f;
  vector<Sym> syms;
  i64 last = 0;
  Reader(const string& path) : f(path == "-" ? stdin : fopen(path.c_str(), "rb")) {
    char m[7]; uint32_t n;
    if (!f || fread(m, 1, 7, f) != 7 || memcmp(m, "MMREC1\n", 7) || fread(&n, 4, 1, f) != 1 || n > 1 << 26)
      throw std::runtime_error("not a capture file: " + path);
    string j(n, 0);
    if (fread(j.data(), 1, n, f) != n) throw std::runtime_error("truncated header");
    syms = Json::parse(j).get<vector<Sym>>();
  }
  ~Reader() { if (f != stdin) fclose(f); }
  bool next(Event& e) {
    uint8_t h[4]; char b[18];
    if (fread(h, 1, 4, f) != 4 || fread(b, 1, 18, f) != 18) return false;
    e = {};
    e.type = Ev(h[0]); e.side = int8_t(h[1]); e.nb = h[2]; e.na = h[3];
    memcpy(&e.sym, b, 2); memcpy(&e.t, b + 2, 8); memcpy(&e.x, b + 10, 8);
    if (h[0] < 1 || h[0] > 5 || e.nb > DEPTH || e.na > DEPTH || e.sym >= syms.size() || e.t < last)
      throw std::runtime_error("corrupt capture");
    if (fread(e.bid, sizeof(Lvl), e.nb, f) != e.nb || fread(e.ask, sizeof(Lvl), e.na, f) != e.na) return false;
    last = e.t;
    return true;
  }
};
