#include "puredart/collections.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <utility>

namespace puredart::vm {
namespace {

using Status = CollectionStatus;
constexpr size_t kWordSize = sizeof(uint32_t);

bool valid_offsets(std::initializer_list<uint32_t> offsets) noexcept {
    for (const auto offset : offsets) {
        if (offset < kWordSize || offset % kWordSize) return false;
        if (std::count(offsets.begin(), offsets.end(), offset) != 1) return false;
    }
    return true;
}

std::optional<uint32_t> read_word(const MemoryMap& memory, uintptr_t base,
                                  size_t offset) noexcept {
    if (offset > std::numeric_limits<uintptr_t>::max() - base) return std::nullopt;
    const auto address = base + offset;
    if (!memory.mapped(address, kWordSize)) return std::nullopt;
    uint32_t word;
    std::memcpy(&word, reinterpret_cast<const void*>(address), sizeof(word));
    return word;
}

}  // namespace

std::optional<CollectionReader> CollectionReader::create(CollectionLayout layout) noexcept {
    const auto& bundle = meta::puredart_bundle();
    if (layout.version != CollectionLayout::kVersion ||
        bundle.abi_version != PUREDART_META_VERSION ||
        bundle.layout.compressed_word_size != kWordSize ||
        bundle.layout.class_id_tag_pos >= 32 || bundle.layout.class_id_tag_mask == 0) {
        return std::nullopt;
    }
    const auto& l = layout.list;
    const auto& m = layout.map;
    std::array<uint32_t, 6> cids = {layout.null_cid, l.array_cid, l.immutable_array_cid,
                                   l.growable_array_cid, m.map_cid, m.const_map_cid};
    std::sort(cids.begin(), cids.end());
    if (!cids.front() || cids.back() > bundle.layout.class_id_tag_mask ||
        std::adjacent_find(cids.begin(), cids.end()) != cids.end() ||
        l.array_length_offset >= l.array_data_offset ||
        !valid_offsets({l.array_length_offset, l.array_data_offset}) ||
        !valid_offsets({l.growable_length_offset, l.growable_data_offset}) ||
        !valid_offsets({m.data_offset, m.used_data_offset, m.deleted_keys_offset})) {
        return std::nullopt;
    }
    return CollectionReader(layout);
}

Status CollectionReader::object_status(const Object& object) const noexcept {
    if (!object.valid()) return Status::invalid_object;
    if (object.is_smi()) return Status::unsupported_cid;
    return object.cid() == layout_.null_cid ? Status::null_value : Status::ok;
}

std::optional<size_t> CollectionReader::read_smi(const Object& object,
                                                uint32_t offset) const noexcept {
    const auto slot = read_word(object.memory(), object.address(), offset);
    if (!slot || is_heap_object(*slot)) return std::nullopt;
    const auto value = static_cast<int32_t>(*slot);
    return value < 0 ? std::nullopt : std::optional<size_t>(value / 2);
}

std::optional<Object> CollectionReader::read_ref(const Object& object,
                                                 size_t offset) const noexcept {
    const auto& map = object.memory();
    const auto raw = read_word(map, object.address(), offset);
    if (!raw) return std::nullopt;
    const auto value = Object::from_compressed(*raw, object.heap(), &map);
    return value.valid() ? std::optional<Object>(value) : std::nullopt;
}

CollectionResult<CollectionReader::Array> CollectionReader::fixed_array(
        const Object& storage) const noexcept {
    if (!storage.valid() || storage.is_smi() ||
        (storage.cid() != layout_.list.array_cid &&
         storage.cid() != layout_.list.immutable_array_cid)) {
        return {Status::invalid_object};
    }
    const auto count = read_smi(storage, layout_.list.array_length_offset);
    const auto offset = layout_.list.array_data_offset;
    if (!count || offset > std::numeric_limits<uintptr_t>::max() - storage.address() ||
        *count > (std::numeric_limits<size_t>::max() - offset) / kWordSize ||
        !storage.memory().mapped(storage.address() + offset, *count * kWordSize)) {
        return {Status::invalid_object};
    }
    return {Status::ok, {storage, *count}};
}

CollectionResult<CollectionReader::Array> CollectionReader::list(
        const Object& object) const noexcept {
    const auto status = object_status(object);
    if (status != Status::ok) return {status};
    const auto cid = object.cid();
    const auto& layout = layout_.list;
    if (cid == layout.array_cid || cid == layout.immutable_array_cid)
        return fixed_array(object);
    if (cid != layout.growable_array_cid) return {Status::unsupported_cid};
    const auto size = read_smi(object, layout.growable_length_offset);
    const auto storage = read_ref(object, layout.growable_data_offset);
    if (!size || !storage) return {Status::invalid_object};
    auto result = fixed_array(*storage);
    if (result.status != Status::ok || *size > result.value.length)
        return {Status::invalid_object};
    result.value.length = *size;
    return result;
}

CollectionResult<Object> CollectionReader::element(const Array& array,
                                                    size_t index) const noexcept {
    if (index >= array.length) return {Status::out_of_range};
    const auto value = read_ref(array.storage, layout_.list.array_data_offset + index * kWordSize);
    if (!value) return {Status::invalid_object};
    const auto status = value->cid() == layout_.null_cid ? Status::null_value : Status::ok;
    return {status, *value};
}

CollectionResult<size_t> CollectionReader::list_length(const Object& object) const noexcept {
    const auto result = list(object);
    return {result.status, result.value.length};
}

CollectionResult<Object> CollectionReader::list_at(const Object& object,
                                                    size_t index) const noexcept {
    const auto result = list(object);
    return result.status == Status::ok ? element(result.value, index)
                                      : CollectionResult<Object>{result.status};
}

CollectionResult<CollectionReader::MapData> CollectionReader::map_data(
        const Object& object) const noexcept {
    const auto status = object_status(object);
    if (status != Status::ok) return {status};
    const auto& layout = layout_.map;
    const auto cid = object.cid();
    if (cid != layout.map_cid && cid != layout.const_map_cid) return {Status::unsupported_cid};

    const auto used = read_smi(object, layout.used_data_offset);
    const auto deleted = read_smi(object, layout.deleted_keys_offset);
    const auto data = read_ref(object, layout.data_offset);
    if (!used || !deleted || !data || *used % 2 || *deleted > *used / 2 ||
        (cid == layout.const_map_cid && *deleted)) return {Status::invalid_object};
    const auto array = fixed_array(*data);
    if (array.status != Status::ok || *used > array.value.length) return {Status::invalid_object};

    return {Status::ok, {array.value, *used, *used / 2 - *deleted}};
}

CollectionResult<std::vector<MapEntry>> CollectionReader::map_entries(const Object& object) const {
    const auto map = map_data(object);
    if (map.status != Status::ok) return {map.status};
    const auto& [array, used, count] = map.value;
    std::vector<MapEntry> entries;
    entries.reserve(count);
    for (size_t i = 0; i < used; i += 2) {
        const auto key = element(array, i);
        if (key.status == Status::invalid_object) return {Status::invalid_object};
        // Dart marks a deleted compact-map slot with a reference to the data array.
        if (key.value.tagged() == array.storage.tagged()) continue;
        if (entries.size() == count) return {Status::invalid_object};
        const auto value = element(array, i + 1);
        if (value.status == Status::invalid_object) return {Status::invalid_object};
        entries.push_back({key.value, value.value});
    }
    if (entries.size() != count) return {Status::invalid_object};
    return {Status::ok, std::move(entries)};
}

bool CollectionReader::matches(const Object& object, const MapKey& key) const noexcept {
    if (const auto* i = std::get_if<int64_t>(&key)) return object.integer() == *i;
    if (const auto* b = std::get_if<bool>(&key)) return object.boolean() == *b;
    return object.cid() == layout_.null_cid;
}

CollectionResult<Object> CollectionReader::map_find(const Object& object, const MapKey& key) const {
    const auto result = map_entries(object);
    if (result.status != Status::ok) return {result.status};
    for (const auto& entry : result.value) {
        if (matches(entry.key, key)) {
            const auto status = entry.value.cid() == layout_.null_cid ? Status::null_value : Status::ok;
            return {status, entry.value};
        }
    }
    return {Status::not_found};
}

Status CollectionReader::store_smi(const Array& array, size_t index, int64_t value) const noexcept {
    if (index >= array.length) return Status::out_of_range;
    if (array.storage.cid() != layout_.list.array_cid ||
        !array.storage.mutable_instance(layout_.canonical_tag_mask)) return Status::immutable;
    const auto offset = layout_.list.array_data_offset + index * kWordSize;
    return array.storage.write_smi(offset, value) ? Status::ok : Status::incompatible_value;
}

Status CollectionReader::list_set_smi(const Object& object, size_t index, int64_t value) const noexcept {
    const auto array = list(object);
    if (array.status != Status::ok) return array.status;
    if (!object.mutable_instance(layout_.canonical_tag_mask)) return Status::immutable;
    return store_smi(array.value, index, value);
}

Status CollectionReader::map_replace_smi(const Object& object, const MapKey& key,
                                          int64_t value) const noexcept {
    const auto map = map_data(object);
    if (map.status != Status::ok) return map.status;
    if (object.cid() != layout_.map.map_cid ||
        !object.mutable_instance(layout_.canonical_tag_mask)) return Status::immutable;
    const auto& [array, used, expected] = map.value;
    size_t count = 0;
    std::optional<size_t> slot;
    for (size_t i = 0; i < used; i += 2) {
        const auto entry = element(array, i);
        if (entry.status == Status::invalid_object) return Status::invalid_object;
        if (entry.value.tagged() == array.storage.tagged()) continue;
        if (++count > expected || element(array, i + 1).status == Status::invalid_object)
            return Status::invalid_object;
        if (!matches(entry.value, key)) continue;
        if (slot) return Status::invalid_object;
        slot = i + 1;
    }
    if (count != expected) return Status::invalid_object;
    return slot ? store_smi(array, *slot, value) : Status::not_found;
}

}  // namespace puredart::vm
