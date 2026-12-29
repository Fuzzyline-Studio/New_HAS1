#!/usr/bin/env python3
"""Host regression for the reboot-reason report string (reset_trace.h).

The value goes into a GET query without URL encoding, so it must stay within
letters, digits and underscores and fit the firmware buffer.
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = r'''
#include <cassert>
#include <cctype>
#include <cstring>
#include <string>
#include "reset_trace.h"

static void assertQuerySafe(const char *text) {
    assert(*text);
    for (const char *p = text; *p; ++p)
        assert(isalnum((unsigned char)*p) || *p == '_');
}

int main() {
    char buf[96];

    int n = FormatResetReport(buf, sizeof(buf), "BROWNOUT", true, "BOX_OPENING", 1, 48213);
    assert(std::string(buf) == "reason_BROWNOUT_state_BOX_OPENING_box_1_uptime_48213ms");
    assert(n == (int)strlen(buf));
    assertQuerySafe(buf);

    // Power was cut: the RTC trace is gone, only the reason is known.
    FormatResetReport(buf, sizeof(buf), "POWERON", false, "", 7, 123);
    assert(std::string(buf) == "reason_POWERON_state_none");
    assertQuerySafe(buf);

    // Longest reason + longest state name + maximum uptime still fits.
    n = FormatResetReport(buf, sizeof(buf), "DEEPSLEEP", true, "ITEM_FAIL_ANIM", 2, 0xFFFFFFFFu);
    assert(n > 0 && n < (int)sizeof(buf));
    assert(std::string(buf) == "reason_DEEPSLEEP_state_ITEM_FAIL_ANIM_box_2_uptime_4294967295ms");
    assertQuerySafe(buf);

    ResetTrace trace{};
    assert(trace.magic != RESET_TRACE_MAGIC);
    return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp) / 'reset_trace_test.cpp'
    exe = Path(tmp) / 'reset_trace_test'
    src.write_text(source)
    subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Wextra',
                    '-Werror', f'-I{ROOT}', str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print('reset trace tests passed')
