// The window of SeenMessages: a repeated pair is refused, and the oldest pair is forgotten once 256 newer
// distinct pairs have come in (CAPACITY in dedup.hpp). Pure, needs no broker.
#include "../dedup.hpp"

#include <cassert>

namespace
{
// expect() is the check: it asserts its argument. insert() has a side effect, so the caller evaluates
// it before expect() runs, outside any assert; the bool itself is checked by assert (CMake passes -UNDEBUG).
void expect(bool ok)
{
    assert(ok);
    (void)ok;
}

void a_repeat_is_refused()
{
    SeenMessages seen;
    expect(seen.insert(0x1234, 7));
    expect(!seen.insert(0x1234, 7));
    expect(seen.insert(0x1234, 8));
    expect(seen.insert(0x5678, 7));
}

void the_oldest_pair_is_forgotten_after_256_newer_ones()
{
    SeenMessages seen;
    expect(seen.insert(1, 1));
    for (uint32_t sequence = 1; sequence <= 256; ++sequence)
    {
        expect(seen.insert(2, sequence));
    }
    expect(!seen.insert(2, 256));
    expect(seen.insert(1, 1));
}

// The window holds 256 pairs: with 255 newer ones the oldest is still there, with the 256th it is gone.
// A window of 255 forgets it one pair early; a window of 257 forgets it one pair late.
void the_oldest_pair_is_kept_until_the_256th_newer_one()
{
    SeenMessages seen;
    expect(seen.insert(1, 1));
    for (uint32_t sequence = 1; sequence <= 255; ++sequence)
    {
        expect(seen.insert(2, sequence));
    }
    expect(!seen.insert(1, 1));
    expect(seen.insert(2, 256));
    expect(seen.insert(1, 1));
}
} // namespace

int main()
{
    a_repeat_is_refused();
    the_oldest_pair_is_forgotten_after_256_newer_ones();
    the_oldest_pair_is_kept_until_the_256th_newer_one();
    return 0;
}
