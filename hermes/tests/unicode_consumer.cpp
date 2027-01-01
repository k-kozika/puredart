#include "unicode_meta.h"

#include <cstdint>
#include <cstring>

int main() {
    const auto metadata = purehermes_generated::metadata();
    const unsigned char expected[] = {0xf0, 0x9f, 0x90, 0x98, 0xe6, 0x97, 0xa5, 0xe6, 0x9c, 0xac};
    for (uint32_t i = 0; i < metadata.strings_count; ++i) {
        const auto& string = metadata.strings[i];
        if (string.id != purehermes_generated::unicode.id) continue;
        if (string.value_length != sizeof(expected) ||
            string.value_begin > metadata.string_data_length ||
            sizeof(expected) > metadata.string_data_length - string.value_begin ||
            std::memcmp(metadata.string_data + string.value_begin, expected,
                        sizeof(expected)) != 0) {
            return 2;
        }
        return 0;
    }
    return 1;
}
