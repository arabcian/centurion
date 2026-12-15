#include "../src/healthrefresh.h"

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (false)

int main() {
    using health::Refresh;
    using Result = Refresh::Result;
    Refresh read;
    CHECK(!read.pending());
    CHECK(read.request());
    CHECK(read.pending());
    CHECK(read.finish() == Result::Publish);
    CHECK(!read.pending());

    // Rapid day changes coalesce, including a return to the original day.
    CHECK(read.request());
    for (int i = 0; i < 10000; ++i) CHECK(!read.request());
    CHECK(read.finish() == Result::Restart);
    CHECK(read.request());
    CHECK(read.finish() == Result::Publish);

    // Clearing the filter while reading must never repopulate the list.
    CHECK(read.request());
    CHECK(!read.request(false));
    CHECK(!read.pending());
    CHECK(read.finish() == Result::Discard);
    CHECK(!read.request(false));
    CHECK(read.request());
    CHECK(!read.request(false));
    CHECK(!read.request());
    CHECK(read.pending());
    CHECK(read.finish() == Result::Restart);
    CHECK(read.request());
    CHECK(read.finish() == Result::Publish);
}
