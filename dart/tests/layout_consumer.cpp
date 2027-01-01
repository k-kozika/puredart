#include "puredart_layout.h"

#include "puredart/collections.h"
#include "puredart/fields.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <variant>

using namespace puredart::vm;

namespace {

void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

struct alignas(16) Fixture {
    std::array<unsigned char, 128> bytes{};

    template <class T>
    void write(size_t offset, T value) {
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    }

    void cid(uint32_t id) {
        const auto pos = puredart::meta::puredart_bundle().layout.class_id_tag_pos;
        write(0, id << pos);
    }

    void tags(uint32_t id, uint32_t extra) {
        const auto pos = puredart::meta::puredart_bundle().layout.class_id_tag_pos;
        write(0, (id << pos) | extra);
    }

    uintptr_t tagged() const { return reinterpret_cast<uintptr_t>(bytes.data()) | kHeapObjectTag; }
    uint32_t ref() const { return static_cast<uint32_t>(tagged()); }
};

template <typename T>
T field_value(const std::optional<FieldValue>& found) {
    check(found && std::holds_alternative<T>(*found), "expected generated field representation");
    return std::get<T>(*found);
}

}  // namespace

int main() {
    using Status = CollectionStatus;
    const auto& generated = puredart::generated::collection_layout;
    const auto& fields = puredart::generated::field_metadata;
    check(generated.canonical_tag_mask != 0, "generated collection canonical tag mask");
    check(generated.canonical_tag_mask == fields.canonical_tag_mask,
          "generated field and collection masks agree");

    Fixture header, fixed, map, pairs;
    const auto memory = MemoryMap::read();
    const uint64_t heap = fixed.tagged() & ~uint64_t{0xffffffff};
    const auto object = [&](const Fixture& fixture) {
        check((fixture.tagged() & ~uint64_t{0xffffffff}) == heap, "fixtures share compression heap");
        return Object(fixture.tagged(), heap, &memory);
    };

    // Generated collection layout is writable for mutable objects and rejects
    // canonical ones through its emitted canonical tag mask.
    const auto reader = CollectionReader::create(generated);
    check(reader.has_value(), "generated collection layout is accepted");
    fixed.cid(generated.list.array_cid);
    fixed.write(generated.list.array_length_offset, uint32_t{2});
    fixed.write(generated.list.array_data_offset, uint32_t{10});
    check(reader->list_length(object(fixed)).value == 1, "generated fixed array length");
    check(reader->list_set_smi(object(fixed), 0, 21) == Status::ok &&
              reader->list_at(object(fixed), 0).value.integer() == 21,
          "generated list layout permits mutable writes");
    fixed.tags(generated.list.array_cid, generated.canonical_tag_mask);
    check(reader->list_set_smi(object(fixed), 0, 7) == Status::immutable &&
              reader->list_at(object(fixed), 0).value.integer() == 21,
          "generated canonical mask rejects writes");
    fixed.cid(generated.list.array_cid);

    map.cid(generated.map.map_cid);
    map.write(generated.map.data_offset, pairs.ref());
    map.write(generated.map.used_data_offset, uint32_t{4});
    map.write(generated.map.deleted_keys_offset, uint32_t{0});
    pairs.cid(generated.list.array_cid);
    pairs.write(generated.list.array_length_offset, uint32_t{4});
    pairs.write(generated.list.array_data_offset, uint32_t{14});
    pairs.write(generated.list.array_data_offset + 4, uint32_t{6});
    check(reader->map_replace_smi(object(map), MapKey{int64_t{7}}, 33) == Status::ok &&
              reader->map_find(object(map), MapKey{int64_t{7}}).value.integer() == 33,
          "generated map layout permits mutable writes");

    // Generated field metadata also drives reads and scalar writes.
    const auto field_reader = FieldReader::create(fields);
    check(field_reader.has_value(), "generated field layout is accepted");
    header.cid(100);
    header.write(8, uint32_t{10});
    header.write(12, uint32_t{4});
    header.write(16, int64_t{123});
    header.write(24, 1.5);
    const auto instance = object(header);
    check(field_value<Object>(field_reader->read(instance, "count")).integer() == 5,
          "generated field read");
    check(field_reader->write_scalar(instance, "count", int64_t{21}) &&
              field_value<Object>(field_reader->read(instance, "count")).integer() == 21,
          "generated compressed field write");
    check(field_reader->write_scalar(instance, "total", int64_t{456}) &&
              field_value<int64_t>(field_reader->read(instance, "total")) == 456,
          "generated int64 field write");
    check(field_reader->write_scalar(instance, "ratio", 2.5) &&
              field_value<double>(field_reader->read(instance, "ratio")) == 2.5,
          "generated float64 field write");
    check(!field_reader->write_scalar(instance, "fixed", int64_t{9}) &&
              field_value<Object>(field_reader->read(instance, "fixed")).integer() == 2,
          "generated immutable field rejects writes");
    header.tags(100, generated.canonical_tag_mask);
    check(!field_reader->write_scalar(instance, "total", int64_t{1}) &&
              field_value<int64_t>(field_reader->read(instance, "total")) == 456,
          "generated canonical mask rejects field writes");

    std::puts("puredart generated layout tests passed");
    return 0;
}
