#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "purehermes/bytecode.h"

namespace purehermes {

// Compact, generated hook metadata. Unlike Bundle, Metadata does not own or
// copy the HBC bytecode. The runtime verifies the running bundle against the
// recorded length and SHA-256 digest and uses the recorded offsets/returns.
enum : uint8_t {
    kPropertyRead = 1u << 0,
    kPropertyNamed = 1u << 1,
    kPropertyLiteralIndex = 1u << 2,
    kPropertyPutWithReceiver = 1u << 3,
    kPropertyReplaceable = 1u << 4,
};

struct MetadataProperty {
    uint32_t offset;
    uint32_t next_offset;
    uint32_t value_index;
    uint32_t string_id;  // UINT32_MAX unless named
    uint32_t key_index;  // UINT32_MAX unless register key
    int64_t key_operand;
    uint8_t flags;
    uint8_t reserved[3];
};

struct MetadataFunction {
    uint32_t id;
    uint32_t offset;
    uint32_t size;
    uint32_t registers;
    uint32_t returns_begin;
    uint32_t returns_count;
    uint32_t properties_begin;
    uint32_t properties_count;
    uint8_t kind;
    uint8_t generator;
    uint8_t branches_to_entry;
    uint8_t reserved;
};

struct MetadataString {
    uint32_t id;
    uint32_t value_begin;
    uint32_t value_length;
    uint8_t identifier;
    uint8_t reserved[3];
};

struct Metadata {
    uint32_t version;
    uint32_t length;
    uint8_t digest[32];
    uint8_t ret_opcode;
    uint8_t has_ret;
    uint8_t properties_complete;
    uint8_t reserved;
    uint32_t function_count;
    const uint32_t* returns;
    uint32_t returns_count;
    const MetadataFunction* functions;
    uint32_t functions_count;
    const MetadataProperty* properties;
    uint32_t properties_count;
    const MetadataString* strings;
    uint32_t strings_count;
    const char* string_data;
    uint32_t string_data_length;
    const uint32_t* offsets;
    const uint32_t* sizes;
};

// SHA-256 over a byte range.
std::array<uint8_t, 32> sha256(const uint8_t* data, size_t size);

// Compact hook layout derived from decoded instructions.
std::vector<MetadataProperty> property_layout(const Function& function);
bool branches_to_entry(const Function& function);

}  // namespace purehermes
