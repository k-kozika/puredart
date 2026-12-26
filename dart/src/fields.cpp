#include "puredart/fields.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace puredart::vm {
namespace {

const ClassFields* find_class(const FieldMetadata& metadata, uint32_t cid) noexcept {
    if (cid == 0 || metadata.class_count == 0) return nullptr;
    const auto* end = metadata.classes + metadata.class_count;
    const auto* found = std::lower_bound(metadata.classes, end, cid,
        [](const ClassFields& row, uint32_t key) { return row.cid < key; });
    return found != end && found->cid == cid ? found : nullptr;
}

size_t field_width(FieldStorage storage) noexcept {
    switch (storage) {
        case FieldStorage::compressed_tagged:
        case FieldStorage::int32:
            return sizeof(uint32_t);
        case FieldStorage::int64:
        case FieldStorage::float64:
            return sizeof(uint64_t);
    }
    return 0;
}

}  // namespace

std::optional<FieldReader> FieldReader::create(const FieldMetadata& metadata) noexcept {
    const auto& bundle = meta::puredart_bundle();
    if (metadata.version != FieldMetadata::kVersion ||
        (metadata.class_count && !metadata.classes) ||
        bundle.abi_version != PUREDART_META_VERSION ||
        bundle.layout.compressed_word_size != sizeof(uint32_t) ||
        bundle.layout.class_id_tag_pos >= 32 || bundle.layout.class_id_tag_mask == 0) {
        return std::nullopt;
    }

    uint32_t previous_cid = 0;
    for (size_t i = 0; i < metadata.class_count; ++i) {
        const auto& row = metadata.classes[i];
        if (row.cid <= previous_cid || row.cid > bundle.layout.class_id_tag_mask ||
            row.size < sizeof(uint32_t) || (row.field_count && !row.fields)) {
            return std::nullopt;
        }
        previous_cid = row.cid;
    }

    for (size_t i = 0; i < metadata.class_count; ++i) {
        const auto& row = metadata.classes[i];
        const auto* parent = find_class(metadata, row.parent_cid);
        if (row.parent_cid && (!parent || parent->size > row.size)) return std::nullopt;
        // Check parent links before read() traverses them.
        size_t depth = 0;
        for (const auto* ancestor = parent; ancestor;
             ancestor = find_class(metadata, ancestor->parent_cid)) {
            if (ancestor == &row || ++depth >= metadata.class_count) return std::nullopt;
        }

        size_t next_offset = parent ? parent->size : sizeof(uint32_t);
        for (size_t j = 0; j < row.field_count; ++j) {
            const auto& field = row.fields[j];
            const auto width = field_width(field.storage);
            // Fields are sorted by offset, so this also rejects overlaps.
            if (!width || field.offset % sizeof(uint32_t) || field.offset < next_offset ||
                field.offset > row.size || width > row.size - field.offset) {
                return std::nullopt;
            }
            next_offset = field.offset + width;
            if (!field.name.empty()) {
                for (size_t k = 0; k < j; ++k) {
                    if (field.name == row.fields[k].name) return std::nullopt;
                }
            }
        }
    }
    return FieldReader(metadata);
}

const InstanceField* FieldReader::find(const Object& object, std::string_view name) const noexcept {
    if (name.empty() || object.is_smi() || !object.valid()) return nullptr;
    for (auto* row = find_class(metadata_, object.cid()); row;
         row = find_class(metadata_, row->parent_cid)) {
        for (size_t i = 0; i < row->field_count; ++i) {
            if (row->fields[i].name == name) return &row->fields[i];
        }
    }
    return nullptr;
}

const InstanceField* FieldReader::find(const Object& object, uint32_t declaring_cid,
                                       uint32_t offset) const noexcept {
    if (object.is_smi() || !object.valid()) return nullptr;
    for (auto* row = find_class(metadata_, object.cid()); row;
         row = find_class(metadata_, row->parent_cid)) {
        if (row->cid != declaring_cid) continue;
        for (size_t i = 0; i < row->field_count; ++i) {
            if (row->fields[i].offset == offset) return &row->fields[i];
        }
        break;
    }
    return nullptr;
}

std::optional<FieldValue> FieldReader::read(const Object& object,
                                            std::string_view name) const noexcept {
    const auto* field = find(object, name);
    return field ? load(object, *field) : std::nullopt;
}

std::optional<FieldValue> FieldReader::read(const Object& object, uint32_t declaring_cid,
                                            uint32_t offset) const noexcept {
    const auto* field = find(object, declaring_cid, offset);
    return field ? load(object, *field) : std::nullopt;
}

bool FieldReader::write_scalar(const Object& object, std::string_view name,
                               ScalarFieldValue value) const noexcept {
    const auto* field = find(object, name);
    return field && store(object, *field, value);
}

bool FieldReader::write_scalar(const Object& object, uint32_t declaring_cid, uint32_t offset,
                               ScalarFieldValue value) const noexcept {
    const auto* field = find(object, declaring_cid, offset);
    return field && store(object, *field, value);
}

bool FieldReader::store(const Object& object, const InstanceField& field,
                        ScalarFieldValue value) const noexcept {
    if (!field.writable || !object.mutable_instance(metadata_.canonical_tag_mask) ||
        field.offset > std::numeric_limits<uintptr_t>::max() - object.address())
        return false;
    const auto* integer = std::get_if<int64_t>(&value);
    if (field.storage == FieldStorage::compressed_tagged)
        return integer && object.write_smi(field.offset, *integer);

    const auto address = object.address() + field.offset;
    if (!object.memory().writable(address, field_width(field.storage))) return false;
    auto* target = reinterpret_cast<void*>(address);
    if (field.storage == FieldStorage::float64) {
        const auto* number = std::get_if<double>(&value);
        if (!number) return false;
        std::memcpy(target, number, sizeof(*number));
    } else if (!integer) {
        return false;
    } else if (field.storage == FieldStorage::int64) {
        std::memcpy(target, integer, sizeof(*integer));
    } else {
        if (*integer < std::numeric_limits<int32_t>::min() ||
            *integer > std::numeric_limits<int32_t>::max()) return false;
        const auto narrowed = static_cast<int32_t>(*integer);
        std::memcpy(target, &narrowed, sizeof(narrowed));
    }
    return true;
}

std::optional<FieldValue> FieldReader::load(const Object& object,
                                           const InstanceField& field) const noexcept {
    if (field.offset > std::numeric_limits<uintptr_t>::max() - object.address())
        return std::nullopt;
    const auto address = object.address() + field.offset;
    const auto& memory = object.memory();
    if (!memory.mapped(address, field_width(field.storage))) return std::nullopt;
    const auto* source = reinterpret_cast<const void*>(address);
    switch (field.storage) {
        case FieldStorage::compressed_tagged: {
            uint32_t raw;
            std::memcpy(&raw, source, sizeof(raw));
            auto value = Object::from_compressed(raw, object.heap(), &memory);
            if (value.valid()) return FieldValue(value);
            break;
        }
        case FieldStorage::int32: {
            int32_t value;
            std::memcpy(&value, source, sizeof(value));
            return FieldValue(int64_t{value});
        }
        case FieldStorage::int64: {
            int64_t value;
            std::memcpy(&value, source, sizeof(value));
            return FieldValue(value);
        }
        case FieldStorage::float64: {
            double value;
            std::memcpy(&value, source, sizeof(value));
            return FieldValue(value);
        }
    }
    return std::nullopt;
}

}  // namespace puredart::vm
