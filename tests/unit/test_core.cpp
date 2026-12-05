#include "gravity/gravity.hpp"
#include "test_harness.h"

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

namespace {

struct TrackingAllocState {
    size_t alloc_calls = 0;
    size_t free_calls = 0;
    size_t live_bytes = 0;
};

void* tracking_alloc(size_t size, size_t alignment, void* ctx) {
    auto* state = static_cast<TrackingAllocState*>(ctx);
    const GravityAllocator* def = gravity_default_allocator();
    void* p = def->alloc(size, alignment, nullptr);
    if (p != nullptr) {
        state->alloc_calls += 1U;
        state->live_bytes += size;
    }
    return p;
}

void tracking_free(void* ptr, size_t size, size_t alignment, void* ctx) {
    auto* state = static_cast<TrackingAllocState*>(ctx);
    if (ptr != nullptr) {
        state->free_calls += 1U;
        if (state->live_bytes >= size) {
            state->live_bytes -= size;
        }
    }
    const GravityAllocator* def = gravity_default_allocator();
    def->free(ptr, size, alignment, nullptr);
}

int test_checked_overflow_math() {
    size_t out = 0U;
    GRAVITY_TEST_CHECK(gravity_checked_add_size(10U, 20U, &out) && out == 30U);
    GRAVITY_TEST_CHECK(!gravity_checked_add_size((std::numeric_limits<size_t>::max)(), 1U, &out));
    GRAVITY_TEST_CHECK(gravity_checked_mul_size(7U, 6U, &out) && out == 42U);
    GRAVITY_TEST_CHECK(!gravity_checked_mul_size((std::numeric_limits<size_t>::max)() / 2U + 1U, 2U, &out));
    return 0;
}

int test_arena_budget_and_custom_allocator() {
    TrackingAllocState state{};
    GravityAllocator custom{&tracking_alloc, nullptr, &tracking_free, &state};

    GravityArenaConfig cfg = gravity_arena_default_config();
    cfg.initial_block_bytes = 256U;
    cfg.max_total_bytes = 512U;
    cfg.allocator = &custom;

    {
        gravity::Arena arena(&cfg);
        GRAVITY_TEST_CHECK(arena.valid());
        auto* p1 = arena.alloc<uint64_t>(8U);
        GRAVITY_TEST_CHECK(p1 != nullptr);
        auto s = arena.intern_copy("hello-gravity");
        GRAVITY_TEST_CHECK(s == "hello-gravity");
        /* Exceeding max_total_bytes budget must return nullptr safely */
        auto* too_big = arena.alloc<uint8_t>(1024U);
        GRAVITY_TEST_CHECK(too_big == nullptr);
        arena.reset();
        auto* p2 = arena.alloc<uint64_t>(4U);
        GRAVITY_TEST_CHECK(p2 != nullptr);
    }

    GRAVITY_TEST_CHECK(state.alloc_calls > 0U);
    GRAVITY_TEST_CHECK(state.alloc_calls == state.free_calls);
    GRAVITY_TEST_CHECK(state.live_bytes == 0U);
    return 0;
}

int test_atom_table_builtins_and_dynamic() {
    gravity::AtomTable atoms;
    GRAVITY_TEST_CHECK(atoms.valid());
    GRAVITY_TEST_CHECK(atoms.intern_ascii_lower("HTML") == GRAVITY_ATOM_HTML);
    GRAVITY_TEST_CHECK(atoms.intern_ascii_lower("BoDy") == GRAVITY_ATOM_BODY);
    GRAVITY_TEST_CHECK(atoms.intern("foreignObject") == GRAVITY_ATOM_FOREIGN_OBJECT);
    GRAVITY_TEST_CHECK(atoms.name(GRAVITY_ATOM_TBODY) == "tbody");

    const GravityAtom a1 = atoms.intern("x-custom-card");
    const GravityAtom a2 = atoms.intern("x-custom-card");
    const GravityAtom a3 = atoms.intern_ascii_lower("X-CUSTOM-CARD");
    GRAVITY_TEST_CHECK(a1 >= GRAVITY_ATOM_BUILTIN_COUNT);
    GRAVITY_TEST_CHECK(a1 == a2);
    GRAVITY_TEST_CHECK(a1 == a3);
    GRAVITY_TEST_CHECK(atoms.name(a1) == "x-custom-card");

    for (int i = 0; i < 2500; ++i) {
        const std::string tag = "custom-tag-" + std::to_string(i);
        const GravityAtom atom = atoms.intern(tag);
        GRAVITY_TEST_CHECK(atom != GRAVITY_ATOM_INVALID);
        GRAVITY_TEST_CHECK(atoms.name(atom) == tag);
    }
    return 0;
}

int test_simd_matches_scalar_reference() {
    const std::string sample =
        "0123456789abcdef0123456789abcdef plain ascii text before &amp; and <div>tag</div>";
    const auto* bytes = reinterpret_cast<const uint8_t*>(sample.data());

    const size_t pos = gravity_simd_scan_ascii_html_text(bytes, sample.size());
    GRAVITY_TEST_CHECK(pos == sample.find('&'));

    /* Differential check across offsets and lengths including 0..95 bytes */
    std::vector<uint8_t> buf(128U, static_cast<uint8_t>('a'));
    for (size_t target = 0U; target < buf.size(); ++target) {
        std::fill(buf.begin(), buf.end(), static_cast<uint8_t>('a'));
        for (uint8_t special : {uint8_t{0x00U}, uint8_t{0x0DU}, uint8_t{'&'}, uint8_t{'<'}, uint8_t{0x7FU}, uint8_t{0xC3U}}) {
            buf[target] = special;
            const size_t got = gravity_simd_scan_ascii_html_text(buf.data(), buf.size());
            GRAVITY_TEST_CHECK(got == target);
        }
    }

    const size_t first4 = gravity_simd_find_first_of4(bytes, sample.size(), '<', '>', '=', '!');
    GRAVITY_TEST_CHECK(first4 == sample.find('<'));
    GRAVITY_TEST_CHECK(gravity_simd_find_non_ascii(bytes, sample.size()) == sample.size());

    const uint8_t utf8_bytes[] = {'h', 'i', 0xC3U, 0xA7U};
    GRAVITY_TEST_CHECK(gravity_simd_find_non_ascii(utf8_bytes, sizeof(utf8_bytes)) == 2U);
    return 0;
}

} /* namespace */

int main() {
    GRAVITY_RUN_TEST(test_checked_overflow_math);
    GRAVITY_RUN_TEST(test_arena_budget_and_custom_allocator);
    GRAVITY_RUN_TEST(test_atom_table_builtins_and_dynamic);
    GRAVITY_RUN_TEST(test_simd_matches_scalar_reference);
    GRAVITY_TEST_SUMMARY();
}
