// Loads an alpha: "none", a linear-weights JSON file, or a shared library implementing alpha.h.
#pragma once
#include "alpha.h"
#include "types.hpp"
#include <array>
#include <dlfcn.h>
#include <memory>
inline const std::array<const char*, F_COUNT> FEATURES = {
    "imb1", "imb5", "micro", "ofi", "flow1", "flow10", "refgap", "ret1", "ret10",
    "btc1", "btcref", "funding", "premium", "spread", "sigma"};

struct Alpha {
  virtual ~Alpha() = default;
  virtual void predict(const mm_features&, mm_signal&) {}
};
struct Linear : Alpha {
  double w[F_COUNT]{}, clip = 10;
  Linear(const Json& j, const string& sym) {
    clip = j.value("clip_bp", 10.);
    auto load = [&](const Json& c) {
      for (auto& [k, v] : c.items()) {
        auto it = std::find(FEATURES.begin(), FEATURES.end(), k);
        if (it == FEATURES.end()) throw std::runtime_error("alpha uses unknown feature " + k);
        w[it - FEATURES.begin()] = v;
      }
    };
    load(j.at("coef"));
    if (j.contains("per_symbol") && j["per_symbol"].contains(sym)) load(j["per_symbol"][sym]);
  }
  void predict(const mm_features& in, mm_signal& out) override {
    double p = 0;
    for (int i = 0; i < F_COUNT; i++) p += w[i] * in.f[i];
    out.pred_bp = std::clamp(p, -clip, clip);
  }
};
struct Plugin : Alpha {
  std::shared_ptr<void> lib;
  void* self;
  decltype(&mm_predict) fn;
  decltype(&mm_destroy) destroy;
  Plugin(std::shared_ptr<void> l, const string& sym) : lib(std::move(l)) {
    auto get = [&](const char* n) {
      void* p = dlsym(lib.get(), n);
      if (!p) throw std::runtime_error(string("alpha plugin lacks ") + n);
      return p;
    };
    if (((decltype(&mm_abi))get("mm_abi"))() != MM_ABI) throw std::runtime_error("alpha plugin ABI mismatch");
    fn = (decltype(fn))get("mm_predict");
    destroy = (decltype(destroy))get("mm_destroy");
    self = ((decltype(&mm_create))get("mm_create"))(sym.c_str());
  }
  ~Plugin() override { destroy(self); }
  void predict(const mm_features& in, mm_signal& out) override { fn(self, &in, &out); }
};
inline vector<std::unique_ptr<Alpha>> load_alpha(const string& path, const vector<Sym>& syms) {
  vector<std::unique_ptr<Alpha>> v;
  if (path == "none") {
    for (size_t i = 0; i < syms.size(); i++) v.push_back(std::make_unique<Alpha>());
  } else if (path.ends_with(".json")) {
    auto j = Json::parse(slurp(path));
    for (auto& s : syms) v.push_back(std::make_unique<Linear>(j, s.name));
  } else {
    void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!h) throw std::runtime_error(dlerror());
    std::shared_ptr<void> lib(h, [](void* p) { dlclose(p); });
    for (auto& s : syms) v.push_back(std::make_unique<Plugin>(lib, s.name));
  }
  return v;
}
