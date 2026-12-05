#include "gravity/core/atom.h"
#include "gravity/core/arena.h"
#include "gravity/core/spec_constants.h"

#include <cstring>
#include <new>

namespace {

constexpr uint64_t kFnv1aOffsetBasis = 14695981039346656037ULL;
constexpr uint64_t kFnv1aPrime = 1099511628211ULL;
constexpr size_t kMinTableCapacity = 64U;
constexpr size_t kMaxLoadNumerator = 7U;
constexpr size_t kMaxLoadDenominator = 10U;
constexpr size_t kGrowthFactor = 2U;
constexpr uint32_t kEmptySlot = 0U;
constexpr size_t kEmptyListOffset = 0U;

struct BuiltinAtomDef {
    GravityBuiltinAtom id;
    const char* name;
};

constexpr BuiltinAtomDef kBuiltinAtoms[] = {
    {GRAVITY_ATOM_HTML, "html"},
    {GRAVITY_ATOM_HEAD, "head"},
    {GRAVITY_ATOM_BODY, "body"},
    {GRAVITY_ATOM_TITLE, "title"},
    {GRAVITY_ATOM_BASE, "base"},
    {GRAVITY_ATOM_BASEFONT, "basefont"},
    {GRAVITY_ATOM_BGSOUND, "bgsound"},
    {GRAVITY_ATOM_LINK, "link"},
    {GRAVITY_ATOM_META, "meta"},
    {GRAVITY_ATOM_STYLE, "style"},
    {GRAVITY_ATOM_SCRIPT, "script"},
    {GRAVITY_ATOM_NOSCRIPT, "noscript"},
    {GRAVITY_ATOM_TEMPLATE, "template"},
    {GRAVITY_ATOM_A, "a"},
    {GRAVITY_ATOM_ADDRESS, "address"},
    {GRAVITY_ATOM_APPLET, "applet"},
    {GRAVITY_ATOM_AREA, "area"},
    {GRAVITY_ATOM_ARTICLE, "article"},
    {GRAVITY_ATOM_ASIDE, "aside"},
    {GRAVITY_ATOM_B, "b"},
    {GRAVITY_ATOM_BIG, "big"},
    {GRAVITY_ATOM_BLOCKQUOTE, "blockquote"},
    {GRAVITY_ATOM_BR, "br"},
    {GRAVITY_ATOM_BUTTON, "button"},
    {GRAVITY_ATOM_CAPTION, "caption"},
    {GRAVITY_ATOM_CENTER, "center"},
    {GRAVITY_ATOM_CODE, "code"},
    {GRAVITY_ATOM_COL, "col"},
    {GRAVITY_ATOM_COLGROUP, "colgroup"},
    {GRAVITY_ATOM_DD, "dd"},
    {GRAVITY_ATOM_DETAILS, "details"},
    {GRAVITY_ATOM_DIALOG, "dialog"},
    {GRAVITY_ATOM_DIR, "dir"},
    {GRAVITY_ATOM_DIV, "div"},
    {GRAVITY_ATOM_DL, "dl"},
    {GRAVITY_ATOM_DT, "dt"},
    {GRAVITY_ATOM_EM, "em"},
    {GRAVITY_ATOM_EMBED, "embed"},
    {GRAVITY_ATOM_FIELDSET, "fieldset"},
    {GRAVITY_ATOM_FIGCAPTION, "figcaption"},
    {GRAVITY_ATOM_FIGURE, "figure"},
    {GRAVITY_ATOM_FONT, "font"},
    {GRAVITY_ATOM_FOOTER, "footer"},
    {GRAVITY_ATOM_FORM, "form"},
    {GRAVITY_ATOM_FRAME, "frame"},
    {GRAVITY_ATOM_FRAMESET, "frameset"},
    {GRAVITY_ATOM_H1, "h1"},
    {GRAVITY_ATOM_H2, "h2"},
    {GRAVITY_ATOM_H3, "h3"},
    {GRAVITY_ATOM_H4, "h4"},
    {GRAVITY_ATOM_H5, "h5"},
    {GRAVITY_ATOM_H6, "h6"},
    {GRAVITY_ATOM_HEADER, "header"},
    {GRAVITY_ATOM_HGROUP, "hgroup"},
    {GRAVITY_ATOM_HR, "hr"},
    {GRAVITY_ATOM_I, "i"},
    {GRAVITY_ATOM_IFRAME, "iframe"},
    {GRAVITY_ATOM_IMAGE, "image"},
    {GRAVITY_ATOM_IMG, "img"},
    {GRAVITY_ATOM_INPUT, "input"},
    {GRAVITY_ATOM_ISINDEX, "isindex"},
    {GRAVITY_ATOM_KEYGEN, "keygen"},
    {GRAVITY_ATOM_LABEL, "label"},
    {GRAVITY_ATOM_LI, "li"},
    {GRAVITY_ATOM_LISTING, "listing"},
    {GRAVITY_ATOM_MAIN, "main"},
    {GRAVITY_ATOM_MARQUEE, "marquee"},
    {GRAVITY_ATOM_MENU, "menu"},
    {GRAVITY_ATOM_MENUITEM, "menuitem"},
    {GRAVITY_ATOM_NAV, "nav"},
    {GRAVITY_ATOM_NOBR, "nobr"},
    {GRAVITY_ATOM_NOEMBED, "noembed"},
    {GRAVITY_ATOM_NOFRAMES, "noframes"},
    {GRAVITY_ATOM_OBJECT, "object"},
    {GRAVITY_ATOM_OL, "ol"},
    {GRAVITY_ATOM_OPTGROUP, "optgroup"},
    {GRAVITY_ATOM_OPTION, "option"},
    {GRAVITY_ATOM_P, "p"},
    {GRAVITY_ATOM_PARAM, "param"},
    {GRAVITY_ATOM_PLAINTEXT, "plaintext"},
    {GRAVITY_ATOM_PRE, "pre"},
    {GRAVITY_ATOM_RB, "rb"},
    {GRAVITY_ATOM_RP, "rp"},
    {GRAVITY_ATOM_RT, "rt"},
    {GRAVITY_ATOM_RTC, "rtc"},
    {GRAVITY_ATOM_RUBY, "ruby"},
    {GRAVITY_ATOM_S, "s"},
    {GRAVITY_ATOM_SEARCH, "search"},
    {GRAVITY_ATOM_SECTION, "section"},
    {GRAVITY_ATOM_SELECT, "select"},
    {GRAVITY_ATOM_SMALL, "small"},
    {GRAVITY_ATOM_SOURCE, "source"},
    {GRAVITY_ATOM_SPAN, "span"},
    {GRAVITY_ATOM_STRIKE, "strike"},
    {GRAVITY_ATOM_STRONG, "strong"},
    {GRAVITY_ATOM_SUMMARY, "summary"},
    {GRAVITY_ATOM_TABLE, "table"},
    {GRAVITY_ATOM_TBODY, "tbody"},
    {GRAVITY_ATOM_TD, "td"},
    {GRAVITY_ATOM_TEXTAREA, "textarea"},
    {GRAVITY_ATOM_TFOOT, "tfoot"},
    {GRAVITY_ATOM_TH, "th"},
    {GRAVITY_ATOM_THEAD, "thead"},
    {GRAVITY_ATOM_TR, "tr"},
    {GRAVITY_ATOM_TRACK, "track"},
    {GRAVITY_ATOM_TT, "tt"},
    {GRAVITY_ATOM_U, "u"},
    {GRAVITY_ATOM_UL, "ul"},
    {GRAVITY_ATOM_WBR, "wbr"},
    {GRAVITY_ATOM_XMP, "xmp"},
    {GRAVITY_ATOM_SVG, "svg"},
    {GRAVITY_ATOM_FOREIGN_OBJECT, "foreignObject"},
    {GRAVITY_ATOM_DESC, "desc"},
    {GRAVITY_ATOM_MATH, "math"},
    {GRAVITY_ATOM_MI, "mi"},
    {GRAVITY_ATOM_MO, "mo"},
    {GRAVITY_ATOM_MN, "mn"},
    {GRAVITY_ATOM_MS, "ms"},
    {GRAVITY_ATOM_MTEXT, "mtext"},
    {GRAVITY_ATOM_MGLYPH, "mglyph"},
    {GRAVITY_ATOM_MALIGNMARK, "malignmark"},
    {GRAVITY_ATOM_ANNOTATION_XML, "annotation-xml"},
    {GRAVITY_ATOM_ATTR_ID, "id"},
    {GRAVITY_ATOM_ATTR_CLASS, "class"},
    {GRAVITY_ATOM_ATTR_TYPE, "type"},
    {GRAVITY_ATOM_ATTR_NAME, "name"},
    {GRAVITY_ATOM_ATTR_VALUE, "value"},
    {GRAVITY_ATOM_ATTR_HREF, "href"},
    {GRAVITY_ATOM_ATTR_SRC, "src"},
    {GRAVITY_ATOM_ATTR_REL, "rel"},
    {GRAVITY_ATOM_ATTR_CHARSET, "charset"},
    {GRAVITY_ATOM_ATTR_HTTP_EQUIV, "http-equiv"},
    {GRAVITY_ATOM_ATTR_CONTENT, "content"},
    {GRAVITY_ATOM_ATTR_ENCODING, "encoding"},
    {GRAVITY_ATOM_ATTR_DEFINITION_URL, "definitionURL"},
    {GRAVITY_ATOM_OUTPUT, "output"},
    {GRAVITY_ATOM_SLOT, "slot"},
    {GRAVITY_ATOM_ATTR_SHADOWROOTMODE, "shadowrootmode"},
    {GRAVITY_ATOM_PREFIX_XLINK, "xlink"},
    {GRAVITY_ATOM_PREFIX_XML, "xml"},
    {GRAVITY_ATOM_PREFIX_XMLNS, "xmlns"},
};

uint8_t ascii_lower_byte(uint8_t ch) noexcept {
    if (ch >= static_cast<uint8_t>('A') && ch <= static_cast<uint8_t>('Z')) {
        return static_cast<uint8_t>(ch + (static_cast<uint8_t>('a') - static_cast<uint8_t>('A')));
    }
    return ch;
}

uint64_t hash_bytes(const char* str, size_t len, bool lower) noexcept {
    uint64_t h = kFnv1aOffsetBasis;
    for (size_t i = 0U; i < len; ++i) {
        const uint8_t b = lower ? ascii_lower_byte(static_cast<uint8_t>(str[i]))
                                : static_cast<uint8_t>(str[i]);
        h ^= b;
        h *= kFnv1aPrime;
    }
    return h;
}

size_t next_power_of_two(size_t value) noexcept {
    size_t p = kMinTableCapacity;
    while (p < value && p <= (SIZE_MAX / kGrowthFactor)) {
        p *= kGrowthFactor;
    }
    return p;
}

struct AtomEntry {
    const char* str;
    size_t len;
    uint64_t hash;
};

} /* namespace */

struct GravityAtomTable {
    const GravityAllocator* allocator;
    GravityArena* string_arena;
    AtomEntry* entries;
    size_t entry_count;
    size_t entry_capacity;
    uint32_t* buckets;
    size_t bucket_capacity;
};

namespace {

bool matches_entry(const AtomEntry& entry, const char* str, size_t len, uint64_t h, bool lower) noexcept {
    if (entry.hash != h || entry.len != len) {
        return false;
    }
    if (!lower) {
        return len == 0U || std::memcmp(entry.str, str, len) == 0;
    }
    for (size_t i = 0U; i < len; ++i) {
        if (static_cast<uint8_t>(entry.str[i]) != ascii_lower_byte(static_cast<uint8_t>(str[i]))) {
            return false;
        }
    }
    return true;
}

bool grow_buckets(GravityAtomTable* table, size_t new_cap) {
    size_t bytes = 0U;
    if (!gravity_checked_mul_size(new_cap, sizeof(uint32_t), &bytes)) {
        return false;
    }
    auto* new_buckets = static_cast<uint32_t*>(
        gravity_alloc_aligned(table->allocator, bytes, alignof(uint32_t)));
    if (new_buckets == nullptr) {
        return false;
    }
    std::memset(new_buckets, 0, bytes);

    const size_t mask = new_cap - 1U;
    for (size_t id = 1U; id < table->entry_count; ++id) {
        if (table->entries[id].str == nullptr) {
            continue;
        }
        size_t idx = static_cast<size_t>(table->entries[id].hash) & mask;
        while (new_buckets[idx] != kEmptySlot) {
            idx = (idx + 1U) & mask;
        }
        new_buckets[idx] = static_cast<uint32_t>(id);
    }

    if (table->buckets != nullptr) {
        gravity_free_aligned(table->allocator,
                             table->buckets,
                             table->bucket_capacity * sizeof(uint32_t),
                             alignof(uint32_t));
    }
    table->buckets = new_buckets;
    table->bucket_capacity = new_cap;
    return true;
}

bool ensure_entry_capacity(GravityAtomTable* table, size_t needed) {
    if (needed <= table->entry_capacity) {
        return true;
    }
    size_t new_cap = table->entry_capacity == 0U ? kMinTableCapacity : table->entry_capacity;
    while (new_cap < needed) {
        if (!gravity_checked_mul_size(new_cap, kGrowthFactor, &new_cap)) {
            return false;
        }
    }
    size_t old_bytes = 0U;
    size_t new_bytes = 0U;
    if (!gravity_checked_mul_size(table->entry_capacity, sizeof(AtomEntry), &old_bytes) ||
        !gravity_checked_mul_size(new_cap, sizeof(AtomEntry), &new_bytes)) {
        return false;
    }
    auto* resized = static_cast<AtomEntry*>(gravity_realloc_aligned(
        table->allocator, table->entries, old_bytes, new_bytes, alignof(AtomEntry)));
    if (resized == nullptr) {
        return false;
    }
    std::memset(resized + table->entry_capacity, 0, new_bytes - old_bytes);
    table->entries = resized;
    table->entry_capacity = new_cap;
    return true;
}

GravityAtom intern_internal(GravityAtomTable* table, const char* str, size_t len, bool lower) {
    if (table == nullptr || (str == nullptr && len > 0U)) {
        return GRAVITY_ATOM_INVALID;
    }
    const char* safe_str = str != nullptr ? str : "";
    const uint64_t h = hash_bytes(safe_str, len, lower);

    const size_t mask = table->bucket_capacity - 1U;
    size_t idx = static_cast<size_t>(h) & mask;
    while (table->buckets[idx] != kEmptySlot) {
        const uint32_t id = table->buckets[idx];
        if (matches_entry(table->entries[id], safe_str, len, h, lower)) {
            return static_cast<GravityAtom>(id);
        }
        idx = (idx + 1U) & mask;
    }

    if (table->entry_count * kMaxLoadDenominator >= table->bucket_capacity * kMaxLoadNumerator) {
        size_t next_cap = 0U;
        if (!gravity_checked_mul_size(table->bucket_capacity, kGrowthFactor, &next_cap) ||
            !grow_buckets(table, next_cap)) {
            return GRAVITY_ATOM_INVALID;
        }
        const size_t new_mask = table->bucket_capacity - 1U;
        idx = static_cast<size_t>(h) & new_mask;
        while (table->buckets[idx] != kEmptySlot) {
            idx = (idx + 1U) & new_mask;
        }
    }

    if (!ensure_entry_capacity(table, table->entry_count + 1U)) {
        return GRAVITY_ATOM_INVALID;
    }

    char* stored = gravity_arena_strdup_n(table->string_arena, safe_str, len);
    if (stored == nullptr) {
        return GRAVITY_ATOM_INVALID;
    }
    if (lower) {
        for (size_t i = 0U; i < len; ++i) {
            stored[i] = static_cast<char>(ascii_lower_byte(static_cast<uint8_t>(stored[i])));
        }
    }

    const uint32_t new_id = static_cast<uint32_t>(table->entry_count);
    table->entries[new_id] = AtomEntry{stored, len, h};
    table->entry_count += 1U;
    table->buckets[idx] = new_id;
    return new_id;
}

} /* namespace */

extern "C" {

GravityAtomTable* gravity_atom_table_create(const GravityAllocator* allocator, size_t initial_capacity) {
    const GravityAllocator* alloc =
        allocator != nullptr ? allocator : gravity_default_allocator();
    const size_t min_needed =
        initial_capacity > static_cast<size_t>(GRAVITY_ATOM_BUILTIN_COUNT) * kGrowthFactor
            ? initial_capacity
            : static_cast<size_t>(GRAVITY_DEFAULT_ATOM_TABLE_INIT_CAPACITY);
    const size_t bucket_cap = next_power_of_two(min_needed);

    void* mem = gravity_alloc_aligned(alloc, sizeof(GravityAtomTable), alignof(GravityAtomTable));
    if (mem == nullptr) {
        return nullptr;
    }
    auto* table = new (mem) GravityAtomTable{};
    table->allocator = alloc;

    GravityArenaConfig arena_cfg = gravity_arena_default_config();
    arena_cfg.allocator = alloc;
    table->string_arena = gravity_arena_create(&arena_cfg);
    if (table->string_arena == nullptr) {
        gravity_atom_table_destroy(table);
        return nullptr;
    }

    const size_t builtin_slots = static_cast<size_t>(GRAVITY_ATOM_BUILTIN_COUNT);
    if (!ensure_entry_capacity(table, builtin_slots + kMinTableCapacity) ||
        !grow_buckets(table, bucket_cap)) {
        gravity_atom_table_destroy(table);
        return nullptr;
    }

    /* Slot 0 is reserved for GRAVITY_ATOM_INVALID */
    table->entry_count = builtin_slots;
    for (const BuiltinAtomDef& def : kBuiltinAtoms) {
        const size_t len = std::strlen(def.name);
        const uint64_t h = hash_bytes(def.name, len, false);
        table->entries[def.id] = AtomEntry{def.name, len, h};

        const size_t mask = table->bucket_capacity - 1U;
        size_t idx = static_cast<size_t>(h) & mask;
        while (table->buckets[idx] != kEmptySlot) {
            idx = (idx + 1U) & mask;
        }
        table->buckets[idx] = static_cast<uint32_t>(def.id);
    }

    (void)kEmptyListOffset;
    return table;
}

void gravity_atom_table_destroy(GravityAtomTable* table) {
    if (table == nullptr) {
        return;
    }
    const GravityAllocator* alloc = table->allocator;
    if (table->buckets != nullptr) {
        gravity_free_aligned(
            alloc, table->buckets, table->bucket_capacity * sizeof(uint32_t), alignof(uint32_t));
    }
    if (table->entries != nullptr) {
        gravity_free_aligned(
            alloc, table->entries, table->entry_capacity * sizeof(AtomEntry), alignof(AtomEntry));
    }
    if (table->string_arena != nullptr) {
        gravity_arena_destroy(table->string_arena);
    }
    gravity_free_aligned(alloc, table, sizeof(GravityAtomTable), alignof(GravityAtomTable));
}

GravityAtom gravity_atom_intern(GravityAtomTable* table, const char* str, size_t len) {
    return intern_internal(table, str, len, false);
}

GravityAtom gravity_atom_intern_ascii_lower(GravityAtomTable* table, const char* str, size_t len) {
    return intern_internal(table, str, len, true);
}

GravityAtom gravity_atom_lookup(const GravityAtomTable* table, const char* str, size_t len) {
    if (table == nullptr || (str == nullptr && len > 0U) || table->bucket_capacity == 0U) {
        return GRAVITY_ATOM_INVALID;
    }
    const char* safe_str = str != nullptr ? str : "";
    const uint64_t h = hash_bytes(safe_str, len, false);
    const size_t mask = table->bucket_capacity - 1U;
    size_t idx = static_cast<size_t>(h) & mask;
    while (table->buckets[idx] != kEmptySlot) {
        const uint32_t id = table->buckets[idx];
        if (matches_entry(table->entries[id], safe_str, len, h, false)) {
            return static_cast<GravityAtom>(id);
        }
        idx = (idx + 1U) & mask;
    }
    return GRAVITY_ATOM_INVALID;
}

GravityStrSpan gravity_atom_name(const GravityAtomTable* table, GravityAtom atom) {
    GravityStrSpan empty{nullptr, 0U};
    if (table == nullptr || atom == GRAVITY_ATOM_INVALID || atom >= table->entry_count) {
        return empty;
    }
    const AtomEntry& entry = table->entries[atom];
    if (entry.str == nullptr) {
        return empty;
    }
    return GravityStrSpan{entry.str, entry.len};
}

size_t gravity_atom_count(const GravityAtomTable* table) {
    if (table == nullptr || table->entry_count == 0U) {
        return 0U;
    }
    return table->entry_count - 1U;
}

} /* extern "C" */
