#pragma once
// For the test programs: a check that reports its place and counts, so the checks after it still run. main() returns
// testFailures != 0.
#include <cstdio>

inline int testFailures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++testFailures; \
        } \
    } while (false)
