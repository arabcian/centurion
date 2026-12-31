#!/usr/bin/env python3
"""Independent native flight bookkeeping/cache test; no Qt or hardware."""
from native_runner import CHOSEN, run

code=r'''
#include "telemetrybroker.h"
#include <cassert>
int main() {
    telemetry::Flights<6> f;
    auto first=f.begin(0); assert(first && !f.begin(0));
    auto other=f.begin(1); assert(other && *other!=*first);
    assert(!f.finish(0,*other) && !f.begin(0));
    // Timeout/cancel does not release an acquisition. Only the matching token does.
    assert(!f.begin(0));
    assert(f.finish(0,*first));
    auto next=f.begin(0); assert(next && *next!=*first);
    assert(!f.finish(0,*first) && !f.begin(0));
    assert(f.finish(0,*next) && f.finish(1,*other));
    assert(!f.begin(6) && !f.finish(6,1));
    for(std::size_t i=0;i<6;++i) assert(f.begin(i));
    for(std::size_t i=0;i<6;++i) assert(!f.begin(i));
}
'''
run(code, [CHOSEN])
print('PASS shared telemetry flight tokens')
