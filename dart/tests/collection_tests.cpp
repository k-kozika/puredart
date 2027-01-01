#include "puredart/collections.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using namespace puredart::vm;

namespace {

void check(bool ok, const char* reason) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", reason);
        std::exit(1);
    }
}

struct alignas(16) Fixture {
    std::array<unsigned char, 64> bytes{};

    template <class T>
    void write(size_t offset, T value) {
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }

    void cid(uint32_t id) {
        write(0, id << puredart::meta::puredart_bundle().layout.class_id_tag_pos);
    }

    uintptr_t tagged() const { return reinterpret_cast<uintptr_t>(bytes.data()) | kHeapObjectTag; }
    uint32_t ref() const { return static_cast<uint32_t>(tagged()); }
};

}  // namespace

int main() {
    using Status = CollectionStatus;
    CollectionLayout layout{CollectionLayout::kVersion, 40,
                             {41, 42, 43, 8, 16, 8, 12},
                             {44, 45, 8, 12, 16}, 2};
    const auto reader = CollectionReader::create(layout);
    check(reader.has_value(), "valid standalone layout");
    Fixture fixed, immutable, growable, map, pairs, null_value, boolean, unknown;
    fixed.cid(41);
    immutable.cid(42);
    growable.cid(43);
    map.cid(44);
    pairs.cid(41);
    null_value.cid(40);
    boolean.cid(puredart::meta::puredart_bundle().layout.bool_cid);
    unknown.cid(46);
    const uint64_t heap = fixed.tagged() & ~uint64_t{0xffffffff};
    const auto memory = MemoryMap::read();
    const auto object = [&](const Fixture& f) {
        check((f.tagged() & ~uint64_t{0xffffffff}) == heap, "fixture shares compression heap");
        return Object(f.tagged(), heap, &memory);
    };

    fixed.write(8, uint32_t{6});
    fixed.write(16, uint32_t{0xfffffffe});
    fixed.write(20, null_value.ref());
    fixed.write(24, immutable.ref());
    immutable.write(8, uint32_t{2});
    immutable.write(16, uint32_t{8});
    growable.write(8, uint32_t{4});
    growable.write(12, fixed.ref());
    check(reader->list_length(object(fixed)).value == 3, "fixed array length");
    check(reader->list_length(object(growable)).value == 2, "growable logical length");
    check(reader->list_length(object(immutable)).value == 1, "immutable array length");
    check(reader->list_at(object(growable), 0).value.integer() == -1, "compressed Smi");
    const auto nil = reader->list_at(object(growable), 1);
    check(nil.status == Status::null_value && nil.value.tagged() == null_value.tagged(),
          "Dart null entry");
    check(reader->list_at(object(growable), 2).status == Status::out_of_range, "extant capacity");
    const auto inner = reader->list_at(object(fixed), 2);
    check(inner.status == Status::ok && reader->list_at(inner.value, 0).value.integer() == 4,
          "nested list");
    check(reader->list_length(object(null_value)).status == Status::null_value, "null list");
    check(reader->list_length(object(unknown)).status == Status::unsupported_cid, "unknown list CID");
    check(reader->list_set_smi(object(growable), 0, -21) == Status::ok &&
              reader->list_at(object(fixed), 0).value.integer() == -21, "replace backing Smi");
    check(reader->list_set_smi(object(immutable), 0, 0) == Status::immutable &&
              reader->list_set_smi(object(fixed), 1, 0) == Status::incompatible_value &&
              reader->list_set_smi(object(growable), 2, 0) == Status::out_of_range,
          "reject immutable, reference and out-of-range slots");
    growable.write(8, uint32_t{8});
    check(reader->list_length(object(growable)).status == Status::invalid_object,
          "logical length must be in capacity");
    fixed.write(8, uint32_t{0xfffffffe});
    check(reader->list_at(object(fixed), 0).status == Status::invalid_object, "negative length");
    fixed.write(8, uint32_t{6});

    map.write(8, pairs.ref());
    map.write(12, uint32_t{16});
    map.write(16, uint32_t{2});
    pairs.write(8, uint32_t{20});
    pairs.write(16, uint32_t{2});
    pairs.write(20, fixed.ref());
    pairs.write(24, pairs.ref());
    pairs.write(28, pairs.ref());
    pairs.write(32, null_value.ref());
    pairs.write(36, uint32_t{0xfffffffc});
    pairs.write(40, boolean.ref());
    pairs.write(44, null_value.ref());
    boolean.write(puredart::meta::puredart_bundle().layout.instance_size, uint8_t{1});
    const auto entries = reader->map_entries(object(map));
    check(entries.status == Status::ok && entries.value.size() == 3, "ignore deleted slot");
    check(entries.value[0].key.integer() == 1 &&
          entries.value[1].key.tagged() == null_value.tagged(), "insertion order");
    check(reader->map_find(object(map), MapKey{int64_t{1}}).value.tagged() == fixed.tagged(),
          "lookup with integer key");
    check(reader->map_find(object(map), MapKey{}).value.integer() == -2, "lookup with null key");
    check(reader->map_find(object(map), MapKey{true}).status == Status::null_value,
          "null map value distinguished from absent key");
    check(reader->map_find(object(map), MapKey{false}).status == Status::not_found, "missing key");

    check(reader->map_replace_smi(object(map), MapKey{}, 38) == Status::ok &&
              reader->map_find(object(map), MapKey{}).value.integer() == 38,
          "replace value with a Smi while keeping the null key");
    check(reader->map_replace_smi(object(map), MapKey{false}, 0) == Status::not_found &&
              reader->map_replace_smi(object(map), MapKey{int64_t{1}}, 0) ==
                  Status::incompatible_value,
          "reject new map key and existing reference");
    map.cid(45);
    check(reader->map_entries(object(map)).status == Status::invalid_object,
          "const map cannot contain deletions");
    map.write(12, uint32_t{4});
    map.write(16, uint32_t{0});
    check(reader->map_entries(object(map)).value.size() == 1, "const compact map");

    check(reader->map_replace_smi(object(map), MapKey{int64_t{1}}, 0) == Status::immutable,
          "reject const map");

    map.cid(44);
    map.write(12, uint32_t{6});
    check(reader->map_entries(object(map)).status == Status::invalid_object, "truncated map pair");
    check(reader->map_entries(object(unknown)).status == Status::unsupported_cid, "custom map");

    layout.list.array_length_offset = layout.list.array_data_offset;
    check(!CollectionReader::create(layout), "invalid array layout");
    std::puts("puredart collection tests passed");
}
