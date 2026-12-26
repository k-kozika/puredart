#include "puredart/fields.h"

int main() {
    using namespace puredart;
    // A stale consumer can call lookup functions without calling install().
    if (meta::validate(meta::puredart_bundle())) return 1;
    if (!meta::string_at(1).empty()) return 2;
    if (meta::resolve("BillingType::fromCode")) return 3;
    if (meta::constant("BillingType", "name", "premium")) return 4;
    if (meta::class_of("Object")) return 5;
    if (meta::class_by_id(meta::puredart_bundle().classes[0].cid)) return 6;
    const vm::Object small(42, 0);
    if (small.cid() || small.integer() != 21) return 7;
    alignas(8) uint32_t words[8] = {61u << 12};
    const auto address = reinterpret_cast<uintptr_t>(words);
    const auto map = vm::MemoryMap::read();
    if (!map.mapped(address, sizeof(words))) return 8;
    const vm::Object boxed(address + vm::kHeapObjectTag, 0, &map);
    if (boxed.cid() || boxed.integer() || boxed.number() || boxed.boolean() ||
        boxed.string() || boxed.class_info()) return 9;
    if (vm::FieldReader::create({vm::FieldMetadata::kVersion, nullptr, 0})) return 10;
}
