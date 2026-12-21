#!/usr/bin/env python3
"""Drive the production Wi-Fi rejoin policy through drop, rejoin, give-up and restart sequences."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r'''
#include <cassert>
#include <cstring>
#include <iostream>
#include "wifi_link.h"

using WifiLink::Action;
using WifiLink::Policy;

// Models wifi_link.ino + WifiTimerFunc: while the policy is recovering the library's
// scan/restart path (has2wifi.Loop) must not run; after it gives up, it must.
struct Altar {
  Policy policy;
  bool connected = true;
  bool have_ap = true;
  uint32_t now = 1000;
  int pinned = 0, any = 0, library_loops = 0;
  Action step(uint32_t advance_ms) {
    now += advance_ms;
    const Action a = policy.tick(connected, have_ap, now);
    if (a == WifiLink::JoinPinned) ++pinned;
    if (a == WifiLink::JoinAny) ++any;
    return a;
  }
  // The 2-second timer.
  void timer() { if (!policy.recovering()) ++library_loops; }
};

int main() {
  // Connected: nothing to do, the library loop runs.
  {
    Altar a;
    assert(a.step(10) == WifiLink::Idle && !a.policy.recovering() && !a.policy.gaveUp());
    a.timer();
    assert(a.library_loops == 1);
  }

  // A short drop: the first action is a join to the same AP, with no scan and no restart, and
  // the library path stays out of the way until the link is back.
  {
    Altar a;
    a.step(10);
    a.connected = false;
    assert(a.step(5) == WifiLink::JoinPinned && a.policy.attempts() == 1);
    assert(a.policy.recovering());
    a.timer();
    assert(a.library_loops == 0);
    assert(a.step(500) == WifiLink::Wait && a.step(500) == WifiLink::Wait);
    a.connected = true;
    assert(a.step(300) == WifiLink::Recovered);
    assert(a.policy.downMs(a.now) == 1300 && a.policy.attempts() == 1);
    assert(!a.policy.recovering() && !a.policy.gaveUp());
    assert(a.step(10) == WifiLink::Idle);
    a.timer();
    assert(a.library_loops == 1 && a.pinned == 1 && a.any == 0);
  }

  // The same AP does not answer: two pinned tries, one on any AP of that SSID, then the
  // library path. Each try gets its full time and nothing is started while one is running.
  {
    Altar a;
    a.step(10);
    a.connected = false;
    assert(a.step(0) == WifiLink::JoinPinned);
    assert(a.step(WifiLink::kAttemptTimeoutMs - 1) == WifiLink::Wait);
    assert(a.step(1) == WifiLink::JoinPinned && a.policy.attempts() == 2);
    assert(a.step(WifiLink::kAttemptTimeoutMs) == WifiLink::JoinAny && a.policy.attempts() == 3);
    a.timer();
    assert(a.library_loops == 0);
    assert(a.step(WifiLink::kAttemptTimeoutMs - 1) == WifiLink::Wait);
    assert(a.step(1) == WifiLink::GiveUp);
    assert(a.policy.gaveUp() && !a.policy.recovering());
    assert(a.policy.downMs(a.now) == 3 * WifiLink::kAttemptTimeoutMs);
    assert(a.pinned == WifiLink::kPinnedAttempts);
    assert(a.any == WifiLink::kFastAttempts - WifiLink::kPinnedAttempts);
    // GiveUp is reported once; afterwards the library owns the link.
    assert(a.step(100) == WifiLink::Wait && a.step(5000) == WifiLink::Wait);
    a.timer();
    assert(a.library_loops == 1 && a.pinned == 2 && a.any == 1);
    // The library scan found an AP without restarting.
    a.connected = true;
    assert(a.step(100) == WifiLink::Recovered && !a.policy.gaveUp());
    // The next drop starts over with the same AP first.
    a.connected = false;
    assert(a.step(100) == WifiLink::JoinPinned && a.policy.attempts() == 1);
  }

  // Dropped before the AP was ever recorded: hand over to the library at once.
  {
    Altar a;
    a.have_ap = false;
    a.connected = false;
    assert(a.step(10) == WifiLink::GiveUp && a.policy.gaveUp());
    a.timer();
    assert(a.library_loops == 1 && a.pinned == 0 && a.any == 0);
  }

  // millis() rollover in the middle of a try.
  {
    Altar a;
    a.now = 0xFFFFFFFFu - 1000;
    a.step(10);
    a.connected = false;
    assert(a.step(0) == WifiLink::JoinPinned);
    assert(a.step(2000) == WifiLink::Wait);          // wrapped past zero
    assert(a.step(WifiLink::kAttemptTimeoutMs - 2000) == WifiLink::JoinPinned);
    assert(a.policy.downMs(a.now) == WifiLink::kAttemptTimeoutMs);
  }

  // The worst case before the old path takes over stays short.
  assert(WifiLink::kFastAttempts * WifiLink::kAttemptTimeoutMs <= 12000);
  assert(WifiLink::kPinnedAttempts >= 1 && WifiLink::kPinnedAttempts <= WifiLink::kFastAttempts);

  // The record that crosses a restart.
  {
    WifiLinkCarry c;
    std::memset(&c, 0xA7, sizeof(c));                 // RTC no-init memory after power-on
    assert(!WifiLink::valid(c));
    WifiLink::clear(c);
    assert(!WifiLink::valid(c));
    WifiLink::store(c, 200, -74, 3, 12000);
    assert(WifiLink::valid(c));
    assert(c.reason == 200 && c.rssi == -74 && c.tries == 3 && c.down_ms == 12000);
    WifiLinkCarry bad = c; bad.rssi = -60;
    assert(!WifiLink::valid(bad));
    bad = c; bad.down_ms += 1;
    assert(!WifiLink::valid(bad));
    bad = c; bad.reason = 8;
    assert(!WifiLink::valid(bad));
    WifiLink::clear(c);
    assert(!WifiLink::valid(c));
  }
  std::cout << "PASS wifi link\n";
}
'''

with tempfile.TemporaryDirectory(prefix="altar-wifi-link-") as temp:
    source, executable = Path(temp) / "test.cpp", Path(temp) / "test"
    source.write_text(SOURCE)
    subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I", str(ROOT), str(source), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
