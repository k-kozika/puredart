#include "puredart_layout.h"

#include "puredart/collections.h"
#include "puredart/fields.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <variant>
#include <vector>

using namespace puredart::vm;

namespace {

void check(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

struct alignas(16) Fixture {
    std::array<unsigned char, 256> bytes{};

    template <class T>
    void write(size_t offset, T value) {
        check(offset + sizeof(value) <= bytes.size(), "fixture offset in bounds");
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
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
    check(found && std::holds_alternative<T>(*found), "expected exported field representation");
    return std::get<T>(*found);
}

}  // namespace

int main() {
    using Status = CollectionStatus;
    using Storage = FieldStorage;
    const auto& layout = puredart::generated::collection_layout;
    const auto& fields = puredart::generated::field_metadata;
    check(layout.canonical_tag_mask != 0, "exported collection canonical tag mask");
    check(layout.canonical_tag_mask == fields.canonical_tag_mask,
          "exported field and collection masks agree");

    const auto reader = CollectionReader::create(layout);
    check(reader.has_value(), "exported collection layout is accepted");
    const auto memory = MemoryMap::read();
    Fixture fixed, map, pairs;
    const uint64_t heap = fixed.tagged() & ~uint64_t{0xffffffff};
    const auto object = [&](const Fixture& fixture) {
        check((fixture.tagged() & ~uint64_t{0xffffffff}) == heap, "fixtures share compression heap");
        return Object(fixture.tagged(), heap, &memory);
    };

    fixed.tags(layout.list.array_cid, 0);
    fixed.write(layout.list.array_length_offset, uint32_t{2});
    fixed.write(layout.list.array_data_offset, uint32_t{10});
    check(reader->list_length(object(fixed)).value == 1, "exported fixed array length");
    check(reader->list_set_smi(object(fixed), 0, 21) == Status::ok &&
              reader->list_at(object(fixed), 0).value.integer() == 21,
          "exported list layout permits mutable writes");
    fixed.tags(layout.list.array_cid, layout.canonical_tag_mask);
    check(reader->list_set_smi(object(fixed), 0, 7) == Status::immutable &&
              reader->list_at(object(fixed), 0).value.integer() == 21,
          "exported canonical mask rejects list writes");
    fixed.tags(layout.list.array_cid, 0);

    map.tags(layout.map.map_cid, 0);
    map.write(layout.map.data_offset, pairs.ref());
    map.write(layout.map.used_data_offset, uint32_t{4});
    map.write(layout.map.deleted_keys_offset, uint32_t{0});
    pairs.tags(layout.list.array_cid, 0);
    pairs.write(layout.list.array_length_offset, uint32_t{4});
    pairs.write(layout.list.array_data_offset, uint32_t{14});
    pairs.write(layout.list.array_data_offset + 4, uint32_t{6});
    check(reader->map_replace_smi(object(map), MapKey{int64_t{7}}, 33) == Status::ok &&
              reader->map_find(object(map), MapKey{int64_t{7}}).value.integer() == 33,
          "exported map layout permits mutable writes");

    const auto field_reader = FieldReader::create(fields);
    check(field_reader.has_value(), "exported field layout is accepted");
    const auto& bundle = puredart::meta::puredart_bundle();
    size_t checked_fields = 0;
    for (size_t i = 0; i < fields.class_count; ++i) {
        const auto& cls = fields.classes[i];
        if (cls.size < sizeof(uint32_t)) continue;
        for (size_t j = 0; j < cls.field_count; ++j) {
            const auto& field = cls.fields[j];
            if (!field.writable) continue;
            std::vector<uint64_t> storage((cls.size + 7) / 8 + 1, 0);
            const auto field_memory = MemoryMap::read();
            const auto address = reinterpret_cast<uintptr_t>(storage.data());
            const Object instance(address | kHeapObjectTag,
                                  (address | kHeapObjectTag) & ~uint64_t{0xffffffff}, &field_memory);
            const auto tags = reinterpret_cast<uint32_t*>(storage.data());
            *tags = cls.cid << bundle.layout.class_id_tag_pos;
            if (field.storage == Storage::compressed_tagged) {
                const auto slot = reinterpret_cast<uint32_t*>(
                    reinterpret_cast<unsigned char*>(storage.data()) + field.offset);
                *slot = 4;
                check(field_reader->write_scalar(instance, cls.cid, field.offset, int64_t{11}) &&
                          field_value<Object>(field_reader->read(instance, cls.cid, field.offset))
                                  .integer() == 11,
                      "exported compressed field write");
                *tags |= layout.canonical_tag_mask;
                check(!field_reader->write_scalar(instance, cls.cid, field.offset, int64_t{12}) &&
                          *slot == 22,
                      "exported canonical mask rejects field writes");
                ++checked_fields;
            } else if (field.storage == Storage::int64) {
                check(field_reader->write_scalar(instance, cls.cid, field.offset, int64_t{1234}) &&
                          field_value<int64_t>(field_reader->read(instance, cls.cid, field.offset)) ==
                              1234,
                      "exported int64 field write");
                ++checked_fields;
            } else if (field.storage == Storage::float64) {
                check(field_reader->write_scalar(instance, cls.cid, field.offset, 2.5) &&
                          field_value<double>(field_reader->read(instance, cls.cid, field.offset)) ==
                              2.5,
                      "exported float64 field write");
                ++checked_fields;
            } else if (field.storage == Storage::int32) {
                check(field_reader->write_scalar(instance, cls.cid, field.offset, int64_t{-27}) &&
                          field_value<int64_t>(field_reader->read(instance, cls.cid, field.offset)) ==
                              -27,
                      "exported int32 field write");
                ++checked_fields;
            }
            if (checked_fields) break;
        }
        if (checked_fields) break;
    }
    if (!checked_fields) std::fputs("note: no writable fields selected\n", stderr);
    std::puts("puredart exported layout checks passed");
    return 0;
}
