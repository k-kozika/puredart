#include <puredart/managed.h>

using puredart::managed::Handle;
using puredart::managed::Mutate;
using puredart::managed::Mutations;

extern "C" Handle mutation_test(Mutate dispatch, int32_t operation, intptr_t index, Handle receiver,
                                 Handle key, Handle value) {
    const Mutations mutations(dispatch);
    switch (operation) {
        case 0: return mutations.set_field(receiver, key, value);
        case 1: return mutations.set_list_element(receiver, index, value);
        case 2: return mutations.replace_map_value(receiver, key, value);
        case 3: return mutations.put_map_entry(receiver, key, value);
        case 4: return mutations.remove_map_entry(receiver, key);
        default: return nullptr;
    }
}
