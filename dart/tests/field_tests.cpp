#include "puredart/fields.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#if defined(__linux__)
#include <sys/mman.h>
#include <unistd.h>
#endif

using namespace puredart::vm;

namespace {

void expect(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", message);
        std::exit(1);
    }
}

template <typename T>
void write(unsigned char* bytes, size_t offset, T value) {
    std::memcpy(bytes + offset, &value, sizeof(value));
}

template <typename T>
T value(const std::optional<FieldValue>& found) {
    expect(found && std::holds_alternative<T>(*found), "expected field representation");
    return std::get<T>(*found);
}

}  // namespace

int main() {
    using Storage = FieldStorage;
    const InstanceField base[] = {
        {"count", 8, Storage::compressed_tagged, true},
        {"", 12, Storage::int32, true},
    };
    const InstanceField child[] = {
        {"count", 16, Storage::int64, true},
        {"score", 24, Storage::float64, true},
        {"nested", 32, Storage::compressed_tagged, true},
        {"missing_page", 36, Storage::compressed_tagged},
    };
    const ClassFields classes[] = {
        {100, 0, 16, base, std::size(base)},
        {110, 100, 40, child, std::size(child)},
    };
    const FieldMetadata metadata{FieldMetadata::kVersion, classes, std::size(classes), 2};
    auto reader = FieldReader::create(metadata);
    expect(reader.has_value(), "compatible field metadata");

    alignas(16) std::array<unsigned char, 48> bytes{};
    alignas(16) std::array<unsigned char, 16> nested{};
    const auto addr = reinterpret_cast<uintptr_t>(bytes.data());
    const auto nested_tagged = reinterpret_cast<uintptr_t>(nested.data()) | kHeapObjectTag;
    const auto heap = nested_tagged & ~uint64_t{0xffffffff};
    const auto& layout = puredart::meta::puredart_bundle().layout;
    const auto map = MemoryMap::read();
    write(bytes.data(), 0, 110u << layout.class_id_tag_pos);
    write(nested.data(), 0, 100u << layout.class_id_tag_pos);
    write(bytes.data(), 8, uint32_t{0xfffffffe});
    write(bytes.data(), 12, int32_t{-27});
    write(bytes.data(), 16, INT64_C(0x123456789a));
    write(bytes.data(), 24, 3.25);
    write(bytes.data(), 32, static_cast<uint32_t>(nested_tagged));
    // A tagged pointer below the first host page, viewed with heap base zero.
    write(bytes.data(), 36, uint32_t{1});
    write(nested.data(), 8, uint32_t{8});
    const Object object(addr | kHeapObjectTag, heap, &map);

    expect(value<int64_t>(reader->read(object, "count")) == INT64_C(0x123456789a),
           "nearest declaration shadows parent");
    expect(value<Object>(reader->read(object, 100, 8)).integer() == -1,
           "inherited compressed Smi distinguishes signed value");
    expect(value<int64_t>(reader->read(object, 100, 12)) == -27,
           "read unnamed field by declaring CID and offset");
    expect(value<double>(reader->read(object, "score")) == 3.25, "read unboxed double");
    const auto nested_object = value<Object>(reader->read(object, "nested"));
    expect(nested_object.tagged() == nested_tagged, "compressed reference is expanded");
    expect(value<Object>(reader->read(nested_object, "count")).integer() == 4,
           "nested instance remains readable");
    expect(!reader->read(Object(addr | kHeapObjectTag, 0, &map), "missing_page"),
           "unmapped nested reference is rejected");
    expect(!reader->read(object, 110, 8) && !reader->read(object, ""),
           "reject wrong owner and empty name lookup");
    expect(!reader->read(Object(0, 0), "count") && !reader->read(Object{}, "count"),
           "reject Smi and absent receiver");
    expect(reader->write_scalar(object, "count", int64_t{81}) &&
               value<int64_t>(reader->read(object, "count")) == 81, "replace int64");
    expect(reader->write_scalar(object, "score", 4.25) &&
               value<double>(reader->read(object, "score")) == 4.25, "replace double");
    expect(reader->write_scalar(object, 100, 12, int64_t{-31}) &&
               value<int64_t>(reader->read(object, 100, 12)) == -31, "replace int32");
    expect(reader->write_scalar(object, 100, 8, int64_t{-(1 << 30)}) &&
               value<Object>(reader->read(object, 100, 8)).integer() == -(1 << 30),
           "replace inherited Smi at its lower bound");
    expect(!reader->write_scalar(object, 100, 8, INT64_C(1) << 30) &&
               !reader->write_scalar(object, 100, 12, INT64_C(1) << 31) &&
               !reader->write_scalar(object, "score", int64_t{1}) &&
               !reader->write_scalar(object, "nested", int64_t{1}) &&
               !reader->write_scalar(object, "missing_page", int64_t{1}),
           "reject overflow, wrong type, reference and immutable descriptor");
    write(bytes.data(), 0, (110u << layout.class_id_tag_pos) | 2u);
    expect(!reader->write_scalar(object, "count", int64_t{1}), "reject canonical instance");
    write(bytes.data(), 0, 120u << layout.class_id_tag_pos);
    expect(!reader->read(object, "count"), "receiver CID must be described");

#if defined(__linux__)
    const size_t page = sysconf(_SC_PAGESIZE);
    auto* readonly = static_cast<unsigned char*>(mmap(nullptr, page, PROT_READ | PROT_WRITE,
                                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    expect(readonly != MAP_FAILED, "allocate field mapping");
    write(readonly, 0, 110u << layout.class_id_tag_pos);
    write(readonly, 16, int64_t{75});
    expect(mprotect(readonly, page, PROT_READ) == 0, "protect read-only field");
    const auto read_map = MemoryMap::read();
    const Object readonly_object(reinterpret_cast<uintptr_t>(readonly) | kHeapObjectTag,
                                 heap, &read_map);
    expect(value<int64_t>(reader->read(readonly_object, "count")) == 75 &&
               !reader->write_scalar(readonly_object, "count", int64_t{76}),
           "read-only pages can be inspected but reject writes");
    munmap(readonly, page);
#endif

    expect(!FieldReader::create({1, classes, std::size(classes)}),
           "incompatible field schema is rejected");
    const ClassFields missing_parent[] = {{110, 100, 40, child, std::size(child)}};
    expect(!FieldReader::create({FieldMetadata::kVersion, missing_parent, 1}),
           "missing parent is rejected");
    const ClassFields cycle[] = {{100, 110, 16, nullptr, 0}, {110, 100, 16, nullptr, 0}};
    expect(!FieldReader::create({FieldMetadata::kVersion, cycle, 2}), "parent cycle");
    const InstanceField invalid_field[] = {{"invalid", 12, Storage::float64}};
    const ClassFields invalid_size[] = {{100, 0, 16, invalid_field, 1}};
    expect(!FieldReader::create({FieldMetadata::kVersion, invalid_size, 1}),
           "reject field outside the declared object");
    std::puts("puredart instance field tests passed");
}
