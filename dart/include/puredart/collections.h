#pragma once

#include <variant>

#include "puredart/vm.h"

namespace puredart::vm {

struct ListLayout {
    uint32_t array_cid, immutable_array_cid, growable_array_cid;
    uint32_t array_length_offset, array_data_offset;
    uint32_t growable_length_offset, growable_data_offset;
};

struct MapLayout {
    uint32_t map_cid, const_map_cid;
    uint32_t data_offset, used_data_offset, deleted_keys_offset;
};

struct CollectionLayout {
    static constexpr uint32_t kVersion = 2;
    uint32_t version;
    uint32_t null_cid;
    ListLayout list;
    MapLayout map;
    uint32_t canonical_tag_mask{};
};

enum class CollectionStatus {
    ok, null_value, unsupported_cid, invalid_object, out_of_range, not_found,
    immutable, incompatible_value
};

template <class T>
struct CollectionResult {
    CollectionStatus status;
    T value{};
};

struct MapEntry {
    Object key;
    Object value;
};

// Raw lookup supports null, integer and bool keys. It never runs Dart equality
// or hash code. A monostate key selects Dart null.
using MapKey = std::variant<std::monostate, int64_t, bool>;

class CollectionReader {
public:
    static std::optional<CollectionReader> create(CollectionLayout) noexcept;
    CollectionResult<size_t> list_length(const Object&) const noexcept;
    CollectionResult<Object> list_at(const Object&, size_t index) const noexcept;
    CollectionResult<std::vector<MapEntry>> map_entries(const Object&) const;
    CollectionResult<Object> map_find(const Object&, const MapKey&) const;

    // Replace an existing Smi with a new Smi of the same Dart type.
    CollectionStatus list_set_smi(const Object&, size_t index, int64_t value) const noexcept;
    CollectionStatus map_replace_smi(const Object&, const MapKey&, int64_t value) const noexcept;

private:
    struct Array {
        Object storage;
        size_t length{};
    };

    struct MapData {
        Array array;
        size_t used{}, count{};
    };

    explicit CollectionReader(CollectionLayout layout) : layout_(layout) {}
    CollectionStatus object_status(const Object&) const noexcept;
    CollectionResult<Array> fixed_array(const Object&) const noexcept;
    CollectionResult<Array> list(const Object&) const noexcept;
    CollectionResult<MapData> map_data(const Object&) const noexcept;
    CollectionStatus store_smi(const Array&, size_t index, int64_t value) const noexcept;
    CollectionResult<Object> element(const Array&, size_t index) const noexcept;
    std::optional<size_t> read_smi(const Object&, uint32_t offset) const noexcept;
    std::optional<Object> read_ref(const Object&, size_t offset) const noexcept;
    bool matches(const Object&, const MapKey&) const noexcept;

    CollectionLayout layout_;
};

}  // namespace puredart::vm
