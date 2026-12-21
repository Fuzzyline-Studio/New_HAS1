#!/usr/bin/env python3
"""Drive the production chip ledger through crank, send-failure and reboot sequences."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

SOURCE = r'''
#include <cassert>
#include <cstring>
#include <iostream>
#include "chip_ledger.h"

// Models chip_ledger.ino + MicroSwLoop: the server counts a chip only when a request reaches
// it, and a crank opens the solenoid only when no chip is unreported.
struct Altar {
  ChipLedgerState rtc;
  bool orphan = false;
  bool defer = false;   // this boot postponed its purge until the resend
  bool hold = false;    // crank count not received by the server: chip kept in the hopper
  bool hopper = false;  // a chip is physically inside
  int server = 0;       // chips the server counted
  int dropped = 0;      // chips released by a crank (not by the boot purge)
  int purged = 0;       // chips released by the boot purge
  int link = 200;       // HTTP result of the next request
  bool busy() const { return rtc.pending > 0 || hold; }
  void purge() { if (hopper) { hopper = false; ++purged; } }
  // One boot up to the point where the purge either ran or was postponed.
  void boot(bool trusted) {
    const ChipLedger::BootResult r = ChipLedger::begin(rtc, trusted);
    orphan = r.orphan;
    defer = r.defer_purge;
    hold = false;
    if (!defer) purge();
  }
  // The postponed purge: Wi-Fi is up, carried chips are sent first, then the solenoid moves.
  void reachPurge() {
    assert(defer);
    for (int tries = 0; rtc.pending && tries < 3; ++tries) {
      if (link == 200) ++server;
      if (ChipLedger::classify(link) != ChipLedger::NotSent) ChipLedger::settle(rtc);
    }
    ChipLedger::purged(rtc);
    purge();
    defer = false;
  }
  // A warm restart that gets all the way through setup().
  void restart() { boot(true); if (defer) reachPurge(); }
  void open() { assert(hopper && !busy()); hopper = false; ++dropped; }
  void chip() { hopper = true; ChipLedger::load(rtc); }
  void tag() { ChipLedger::arm(rtc); }
  // Returns true if the solenoid opened.
  bool crank() {
    if (busy()) return false;
    if (link == 200) ++server;
    if (ChipLedger::classify(link) == ChipLedger::NotSent) { hold = true; return false; }
    ChipLedger::unload(rtc);
    open();
    return true;
  }
  void service() {
    if (!busy()) return;
    const bool from_boot = rtc.pending > 0;
    if (link == 200) ++server;
    if (ChipLedger::classify(link) == ChipLedger::NotSent) return;
    if (from_boot) { ChipLedger::settle(rtc); return; }
    ChipLedger::unload(rtc);
    hold = false;
    open();
  }
  void taggerAfterBoot(uint32_t uptime) {
    if (!orphan) return;
    orphan = false;
    if (ChipLedger::orphanClaimable(uptime)) ChipLedger::claimOrphan(rtc);
  }
};

int main() {
  // Garbage RTC memory (power-on, or first boot after an OTA from older firmware): empty.
  for (int trusted = 0; trusted < 2; ++trusted) {
    for (int fill : {0x00, 0xff, 0x5a, 0x01}) {
      Altar a;
      std::memset(&a.rtc, fill, sizeof(a.rtc));
      a.boot(trusted);
      assert(ChipLedger::valid(a.rtc) && !a.rtc.pending && !a.rtc.loaded && !a.rtc.armed && !a.orphan);
    }
  }

  // Normal chip: counted once, nothing left behind, a reboot after it adds nothing.
  {
    Altar a; a.boot(false);
    a.chip(); a.tag();
    assert(a.crank());
    assert(a.server == 1 && a.dropped == 1 && !a.busy());
    a.boot(true); a.service();
    assert(a.server == 1 && !a.orphan && a.purged == 0);
  }

  // Wi-Fi dead at the crank (connection failed): the solenoid stays closed and the chip
  // stays inside, more cranks do nothing, and it is released only after the server got it.
  {
    Altar a; a.boot(false);
    a.link = -1;
    a.chip(); a.tag();
    assert(!a.crank());
    assert(a.server == 0 && a.dropped == 0 && a.hopper && a.busy());
    a.service(); assert(!a.crank()); a.service();
    assert(a.server == 0 && a.dropped == 0 && a.hopper);
    a.link = 200; a.service(); a.service();
    assert(a.server == 1 && a.dropped == 1 && !a.hopper && !a.busy());
  }

  // Same, but the altar restarts (Wi-Fi recovery, watchdog) before it could resend.
  {
    Altar a; a.boot(false);
    a.link = ChipLedger::kNotAttempted;
    a.chip(); a.tag();
    assert(!a.crank());
    a.boot(true);
    assert(a.defer && a.hopper && a.purged == 0);   // solenoid has not moved yet
    a.reachPurge();                            // server still unreachable: purge anyway
    assert(a.rtc.pending == 1 && a.purged == 1 && a.busy());
    // Until that chip is reported, a new chip's crank does not open the solenoid.
    a.chip(); a.tag();
    assert(!a.crank() && a.hopper && a.dropped == 0 && a.server == 0);
    a.link = 200; a.service();
    assert(a.server == 1 && a.rtc.pending == 0 && !a.busy());
    assert(a.crank());
    assert(a.server == 2 && a.dropped == 1);
  }

  // Reset after tag + chip but before the crank: the boot purge releases it, so it is counted.
  {
    Altar a; a.boot(false);
    a.chip(); a.tag();
    a.boot(true);
    assert(a.rtc.pending == 1 && !a.rtc.loaded && !a.rtc.armed && !a.orphan);
    assert(a.defer && a.hopper && a.server == 0);
    a.reachPurge();                            // reported first, released second
    assert(a.server == 1 && a.rtc.pending == 0 && a.purged == 1 && !a.hopper);
    a.restart(); a.service();
    assert(a.server == 1);                     // not counted again by a second reboot
  }

  // Reset with a chip loaded but no tag yet: counted only if the tagger tags soon after boot.
  {
    Altar a; a.boot(false);
    a.chip(); a.boot(true);
    assert(a.orphan && a.rtc.pending == 0);
    a.taggerAfterBoot(5000); a.service();
    assert(a.server == 1 && !a.orphan);
    a.taggerAfterBoot(6000); a.service();
    assert(a.server == 1);                     // one claim per purge
  }
  {
    Altar a; a.boot(false);
    a.chip(); a.boot(true);
    a.taggerAfterBoot(ChipLedger::kOrphanClaimMs); a.service();
    assert(a.server == 0 && !a.orphan);        // too late: an unrelated later tag
  }

  // Power cycle (staff unplugged it, may already have offered the chip by hand): dropped.
  {
    Altar a; a.boot(false);
    a.link = -1;
    a.chip(); a.tag(); a.crank();
    a.boot(false);
    a.link = 200; a.service();
    assert(a.server == 0 && a.rtc.pending == 0 && !a.orphan && !a.busy());
  }

  // Response lost after the request may have been applied: never resent (no double count).
  for (int code : {-11, -5, -4, -3, 500, 403}) {
    Altar a; a.boot(false);
    a.link = code;
    a.chip(); a.tag();
    assert(a.crank());                         // released: the server may already have it
    assert(!a.busy());
    a.link = 200; a.service();
    a.boot(true); a.service();
    assert(a.server == 0 && a.dropped == 1);
  }

  // A chip ejected without a count (setting) or a finished game leaves nothing to resend.
  {
    Altar a; a.boot(false);
    a.chip(); a.tag(); ChipLedger::unload(a.rtc); a.hopper = false;
    a.boot(true);
    assert(a.rtc.pending == 0 && !a.orphan);
    a.link = -1; a.chip(); a.tag(); a.crank();
    ChipLedger::clear(a.rtc); a.hold = false;  // game over
    a.link = 200; a.service();
    assert(a.server == 0 && a.hopper);         // stays inside for the setting-mode eject
  }

  // Reset while a count request was on the wire (the server may have applied it): that chip
  // is not carried over, whether it was the hopper chip or a carried one.
  {
    Altar a; a.boot(false);
    a.chip(); a.tag();
    ChipLedger::sendBegin(a.rtc, ChipLedger::kSendingHopper);
    a.boot(true);
    assert(a.rtc.pending == 0 && !a.orphan && !a.defer && a.rtc.sending == 0);
  }
  {
    Altar a; a.boot(false);
    a.chip(); a.tag(); a.boot(true);
    assert(a.rtc.pending == 1);
    ChipLedger::sendBegin(a.rtc, ChipLedger::kSendingCarried);
    a.boot(true);
    assert(a.rtc.pending == 0 && !a.defer);
    // A finished request leaves no mark.
    a.chip(); a.tag();
    ChipLedger::sendBegin(a.rtc, ChipLedger::kSendingHopper); ChipLedger::sendEnd(a.rtc);
    a.boot(true);
    assert(a.rtc.pending == 1);
  }

  // A second IR edge (chatter, another chip) does not undo the tag confirmation.
  {
    Altar a; a.boot(false);
    a.chip(); a.tag(); a.chip();
    a.boot(true);
    assert(a.rtc.pending == 1 && !a.orphan);
  }

  // Automatic resends are short-lived (staff may have offered the chip by hand meanwhile).
  assert(!ChipLedger::holdExpired(ChipLedger::kHoldMaxMs - 1) && ChipLedger::holdExpired(ChipLedger::kHoldMaxMs));
  assert(!ChipLedger::pendingExpired(ChipLedger::kPendingMaxMs - 1) && ChipLedger::pendingExpired(ChipLedger::kPendingMaxMs));
  assert(ChipLedger::classify(200) == ChipLedger::Delivered);
  assert(ChipLedger::classify(-1) == ChipLedger::NotSent && ChipLedger::classify(-2) == ChipLedger::NotSent);
  assert(ChipLedger::classify(-4) == ChipLedger::Unknown);

  // A tag without a chip arms nothing.
  {
    Altar a; a.boot(false);
    a.tag(); a.boot(true);
    assert(a.rtc.pending == 0 && !a.orphan);
  }

  // Repeated outages and restarts: every chip that left the hopper is counted exactly once,
  // and at most one chip is ever unreported because the crank is refused meanwhile.
  {
    Altar a; a.boot(false);
    for (int i = 0; i < 100; ++i) {
      a.link = -1;
      a.chip(); a.tag();
      assert(!a.crank());
      if (i % 2) a.restart();
      assert(a.rtc.pending <= 1 && ChipLedger::valid(a.rtc));
      a.link = 200; a.service(); a.service();
      assert(!a.busy() && !a.hopper);
      assert(a.server == i + 1 && a.dropped + a.purged == i + 1);
    }
  }
  // The cap holds even if the state is driven past it.
  {
    Altar a; a.boot(false);
    for (int i = 0; i < 100; ++i) ChipLedger::claimOrphan(a.rtc);
    assert(a.rtc.pending == ChipLedger::kMaxPending && ChipLedger::valid(a.rtc));
  }

  // A flipped bit in RTC memory is rejected, not trusted.
  {
    Altar a; a.boot(false);
    a.chip(); a.tag();
    a.rtc.pending ^= 4;
    a.boot(true);
    assert(a.rtc.pending == 0 && !a.orphan);
  }

  // Solenoid stays still while chips are unreported: the boot purge waits for the resend...
  {
    Altar a; a.boot(false);
    assert(!a.defer);
    a.link = -1; a.chip(); a.tag(); a.crank();
    a.boot(true);
    assert(a.defer && a.rtc.pending == 1);
    a.link = 200; a.reachPurge();
    assert(a.server == 1 && a.rtc.pending == 0 && a.rtc.deferred == 0);
    a.boot(true);
    assert(!a.defer);                          // nothing left: purge first, as before
  }
  // ...also for a chip the purge itself is about to release (reset before the crank)...
  {
    Altar a; a.boot(false);
    a.chip(); a.tag(); a.boot(true);
    assert(a.defer && a.rtc.pending == 1);
  }
  // ...but not forever: when boots keep dying before the server is reached (Wi-Fi never
  // connects), the purge goes first again so a stuck chip is still released.
  {
    Altar a; a.boot(false);
    a.link = -1; a.chip(); a.tag(); a.crank();
    for (int i = 0; i < ChipLedger::kMaxDeferredBoots; ++i) { a.boot(true); assert(a.defer); }
    a.boot(true);
    assert(!a.defer && a.rtc.pending == 1);    // purge first, chip still owed to the server
    a.boot(true);
    assert(a.defer);                           // and the allowance starts over
    a.link = 200; a.reachPurge();
    assert(a.server == 1);
  }
  // A power cycle never defers.
  {
    Altar a; a.boot(false);
    a.link = -1; a.chip(); a.tag(); a.crank();
    a.boot(false);
    assert(!a.defer);
  }
  assert(ChipLedger::retryDelayMs(0) == 2000 && ChipLedger::retryDelayMs(1) == 2000);
  assert(ChipLedger::retryDelayMs(2) == 4000 && ChipLedger::retryDelayMs(3) == 8000);
  assert(ChipLedger::retryDelayMs(4) == 10000 && ChipLedger::retryDelayMs(255) == 10000);
  std::cout << "PASS chip ledger\n";
}
'''

with tempfile.TemporaryDirectory(prefix="altar-ledger-") as temp:
    source, executable = Path(temp) / "test.cpp", Path(temp) / "test"
    source.write_text(SOURCE)
    subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                    "-I", str(ROOT), str(source), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
