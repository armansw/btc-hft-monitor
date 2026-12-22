// Hyperliquid L1 action signing. tests/ checks it byte for byte against the official Python SDK.
#pragma once
#include "types.hpp"
#include <array>
#include <bit>
#include <cstring>
#include <memory>
#include <secp256k1.h>
#include <secp256k1_recovery.h>
using Action = nlohmann::ordered_json;  // field order is part of the signed message
using Hash = std::array<uint8_t, 32>;

inline Hash keccak256(const uint8_t* in, size_t len) {
  static const u64 RC[24] = {
      0x1, 0x8082, 0x800000000000808aULL, 0x8000000080008000ULL, 0x808b, 0x80000001, 0x8000000080008081ULL,
      0x8000000000008009ULL, 0x8a, 0x88, 0x80008009, 0x8000000a, 0x8000808b, 0x800000000000008bULL,
      0x8000000000008089ULL, 0x8000000000008003ULL, 0x8000000000008002ULL, 0x8000000000000080ULL, 0x800a,
      0x800000008000000aULL, 0x8000000080008081ULL, 0x8000000000008080ULL, 0x80000001, 0x8000000080008008ULL};
  static const int R[24] = {1, 3, 6, 10, 15, 21, 28, 36, 45, 55, 2, 14, 27, 41, 56, 8, 25, 43, 62, 18, 39, 61, 20, 44};
  static const int P[24] = {10, 7, 11, 17, 18, 3, 5, 16, 8, 21, 24, 4, 15, 23, 19, 13, 12, 2, 20, 14, 22, 9, 6, 1};
  constexpr size_t rate = 136;
  vector<uint8_t> m(in, in + len);
  m.push_back(1);
  m.resize((m.size() + rate - 1) / rate * rate);
  m.back() |= 0x80;
  u64 a[25]{};
  for (size_t off = 0; off < m.size(); off += rate) {
    for (size_t i = 0; i < rate / 8; i++) { u64 w; memcpy(&w, &m[off + 8 * i], 8); a[i] ^= w; }
    for (u64 rc : RC) {
      u64 c[5];
      for (int i = 0; i < 5; i++) c[i] = a[i] ^ a[i + 5] ^ a[i + 10] ^ a[i + 15] ^ a[i + 20];
      for (int i = 0; i < 5; i++) {
        u64 d = c[(i + 4) % 5] ^ std::rotl(c[(i + 1) % 5], 1);
        for (int j = 0; j < 25; j += 5) a[j + i] ^= d;
      }
      u64 t = a[1];
      for (int i = 0; i < 24; i++) { u64 n = a[P[i]]; a[P[i]] = std::rotl(t, R[i]); t = n; }
      for (int j = 0; j < 25; j += 5) {
        u64 r[5];
        memcpy(r, a + j, 40);
        for (int i = 0; i < 5; i++) a[j + i] = r[i] ^ (~r[(i + 1) % 5] & r[(i + 2) % 5]);
      }
      a[0] ^= rc;
    }
  }
  Hash h;
  memcpy(h.data(), a, 32);
  return h;
}
inline Hash keccak256(const string& s) { return keccak256(reinterpret_cast<const uint8_t*>(s.data()), s.size()); }
inline string hex(const uint8_t* p, size_t n) {
  static const char* d = "0123456789abcdef";
  string s;
  for (size_t i = 0; i < n; i++) s += d[p[i] >> 4], s += d[p[i] & 15];
  return s;
}
inline vector<uint8_t> unhex(string s) {
  if (s.starts_with("0x")) s = s.substr(2);
  if (s.size() % 2 || s.find_first_not_of("0123456789abcdefABCDEF") != string::npos) throw std::runtime_error("bad hex");
  vector<uint8_t> v;
  for (size_t i = 0; i < s.size(); i += 2) v.push_back(uint8_t(std::stoi(s.substr(i, 2), nullptr, 16)));
  return v;
}

struct Signer {
  struct Free { void operator()(secp256k1_context* c) const { secp256k1_context_destroy(c); } };
  std::unique_ptr<secp256k1_context, Free> ctx{secp256k1_context_create(SECP256K1_CONTEXT_NONE)};
  vector<uint8_t> key;
  bool mainnet;
  Signer(const string& k, bool main) : key(unhex(k)), mainnet(main) {
    if (key.size() != 32 || !secp256k1_ec_seckey_verify(ctx.get(), key.data())) throw std::runtime_error("bad private key");
  }
  Json sign(const Action& action, u64 nonce, u64 expires) const {
    auto mp = Action::to_msgpack(action);
    auto be = [&](u64 v) { for (int i = 7; i >= 0; i--) mp.push_back(uint8_t(v >> (8 * i))); };
    be(nonce);
    mp.push_back(0);  // no vault address
    if (expires) mp.push_back(0), be(expires);
    Hash id = keccak256(mp.data(), mp.size());
    auto cat = [](std::initializer_list<Hash> v) {
      string s;
      for (auto& h : v) s.append(reinterpret_cast<const char*>(h.data()), 32);
      return keccak256(s);
    };
    Hash chain{}, zero{};
    chain[30] = 1337 >> 8; chain[31] = 1337 & 255;
    static const Hash domain = cat({keccak256("EIP712Domain(string name,string version,uint256 chainId,address verifyingContract)"),
                                    keccak256("Exchange"), keccak256("1"), chain, zero});
    Hash msg = cat({keccak256("Agent(string source,bytes32 connectionId)"), keccak256(mainnet ? "a" : "b"), id});
    string pre = "\x19\x01";
    pre.append(reinterpret_cast<const char*>(domain.data()), 32).append(reinterpret_cast<const char*>(msg.data()), 32);
    Hash digest = keccak256(pre);
    secp256k1_ecdsa_recoverable_signature sig;
    if (!secp256k1_ecdsa_sign_recoverable(ctx.get(), &sig, digest.data(), key.data(), nullptr, nullptr))
      throw std::runtime_error("signing failed");
    uint8_t rs[64]; int v;
    secp256k1_ecdsa_recoverable_signature_serialize_compact(ctx.get(), rs, &v, &sig);
    auto num = [](const uint8_t* p) {  // SDK style: no leading zeros
      string h = hex(p, 32);
      return "0x" + h.substr(std::min(h.find_first_not_of('0'), h.size() - 1));
    };
    return {{"r", num(rs)}, {"s", num(rs + 32)}, {"v", 27 + v}};
  }
};
