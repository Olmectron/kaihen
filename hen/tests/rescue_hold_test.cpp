// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include "../source/rescue_hold.hpp"

int main() {
    RescueHold hold(0x3, 5000);
    assert(hold.matches(0x3) && hold.matches(0x7) && !hold.matches(0x1) && !hold.matches(0));
    assert(!RescueHold(0, 5000).matches(~0ull));
    uint64_t now = 100000;
    auto run = [&](bool held, int looks) { int fired = 0; while (looks--) now += 200, fired += hold.look(held, now); return fired; };
    assert(run(true, 25) == 0);   // 4.8 s: not yet
    assert(run(true, 1) == 1);    // 5 s
    assert(run(true, 200) == 0);  // still held: only once
    assert(run(false, 1) == 0);
    assert(run(true, 20) == 0 && run(false, 1) == 0 && run(true, 20) == 0);  // two short holds are not a long one
    assert(run(true, 6) == 1);
    run(false, 1);
    run(true, 1);
    now += 60000;                 // a thread stopped for a minute: the gap does not count as held
    assert(!hold.look(true, now));
    assert(run(true, 22) == 0 && run(true, 1) == 1);
}
