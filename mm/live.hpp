// What a live venue must provide on top of Gateway. One implementation per exchange.
#pragma once
#include "feed.hpp"
struct Account {
  i64 t = 0;
  bool has_state = false, has_limit = false;
  double value = 0, requests_left = 0;
  std::unordered_map<int, double> pos;
};
struct Live : Gateway {
  // Called from network threads.
  std::function<void(const Report&)> on_report;
  std::function<void(const Account&)> on_account;
  std::function<void()> on_disconnect;
  std::function<void(const string&)> on_foreign = [](const string&) {};  // somebody else placed an order

  virtual void preflight() = 0;           // clock, account mode. Throws if trading would be unsafe
  virtual void start() = 0;
  virtual void stop() = 0;
  virtual void flush() = 0;               // send what place()/cancel() collected
  virtual int cancel_everything() = 0;    // synchronous; returns how many orders were open
  virtual Account state() = 0;            // synchronous; throws on positions outside the traded universe
  virtual double requests() = 0;          // remaining order allowance
  virtual void close_all() = 0;           // one synchronous attempt to close every position
};
