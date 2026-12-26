#pragma once

#include <variant>

#include "puredart/vm.h"

namespace puredart::vm {

enum class FieldStorage : uint8_t { compressed_tagged, int32, int64, float64 };

struct InstanceField {
    // Empty when the snapshot did not retain a name.
    std::string_view name;
    uint32_t offset;
    FieldStorage storage;
    bool writable{};  // Proven mutable instance field in the snapshot metadata.
};

struct ClassFields {
    uint32_t cid;
    uint32_t parent_cid;  // Zero at the root of the described hierarchy.
    uint32_t size;       // End of the instance's fields, excluding alignment padding.
    const InstanceField* fields;  // Declared here and sorted by offset.
    size_t field_count;
};

struct FieldMetadata {
    static constexpr uint32_t kVersion = 2;

    uint32_t version;
    const ClassFields* classes;  // Sorted by strictly increasing CID.
    size_t class_count;
    uint32_t canonical_tag_mask{};
};

using FieldValue = std::variant<Object, int64_t, double>;
using ScalarFieldValue = std::variant<int64_t, double>;

// A borrowed view of exact-APK instance layout data. Keep the tables immutable
// and alive while the reader is in use.
class FieldReader {
public:
    static std::optional<FieldReader> create(const FieldMetadata&) noexcept;

    // Resolves the nearest declaration with this name. No getter is invoked.
    std::optional<FieldValue> read(const Object&, std::string_view name) const noexcept;
    // Selects an exact declaration, including fields whose names were stripped.
    std::optional<FieldValue> read(const Object&, uint32_t declaring_cid,
                                   uint32_t offset) const noexcept;

    bool write_scalar(const Object&, std::string_view name, ScalarFieldValue value) const noexcept;
    bool write_scalar(const Object&, uint32_t declaring_cid, uint32_t offset,
                      ScalarFieldValue value) const noexcept;

private:
    explicit FieldReader(FieldMetadata metadata) : metadata_(metadata) {}
    const InstanceField* find(const Object&, std::string_view name) const noexcept;
    const InstanceField* find(const Object&, uint32_t declaring_cid, uint32_t offset) const noexcept;
    bool store(const Object&, const InstanceField&, ScalarFieldValue) const noexcept;
    std::optional<FieldValue> load(const Object&, const InstanceField&) const noexcept;

    FieldMetadata metadata_;
};

}  // namespace puredart::vm
