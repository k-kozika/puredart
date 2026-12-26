#pragma once

#include <cstdint>

// The opaque handle type used by Dart's embedding and FFI APIs.
struct _Dart_Handle;

namespace puredart::managed {

using Handle = ::_Dart_Handle*;
using Mutate = Handle (*)(uint32_t operation, intptr_t index, Handle receiver,
                         Handle key, Handle value);
using RootedBody = Handle (*)(Handle root);

// Bridge a synchronous, non-leaf Dart FFI call back to its owning isolate.
// The FFI handle roots the object while the Dart body executes. Raw hooks
// on that thread can use current() to correlate observations without reading
// the handle or entering Dart. The scope and its state are borrowed.
class RootedInvocation {
public:
    static Handle run(RootedBody body, Handle root, void* state = nullptr) {
        const RootedInvocation invocation(state);
        return body(root);
    }

    static const RootedInvocation* current() noexcept { return current_; }
    void* state() const noexcept { return state_; }

    RootedInvocation(const RootedInvocation&) = delete;
    RootedInvocation& operator=(const RootedInvocation&) = delete;

private:
    explicit RootedInvocation(void* state) noexcept : state_(state), previous_(current_) {
        current_ = this;
    }

    ~RootedInvocation() { current_ = previous_; }

    void* const state_;
    const RootedInvocation* const previous_;
    inline static thread_local const RootedInvocation* current_ = nullptr;
};

// Borrow the dispatcher for the duration of the enclosing non-leaf FFI call.
// Pass it handles from that call and invoke it on the same thread and isolate.
class Mutations {
public:
    explicit Mutations(Mutate dispatch) noexcept : dispatch_(dispatch) {}
    Mutations(const Mutations&) = delete;
    Mutations& operator=(const Mutations&) = delete;

    Handle set_field(Handle receiver, Handle field, Handle value) const {
        return dispatch_(0, 0, receiver, field, value);
    }

    Handle set_list_element(Handle list, intptr_t index, Handle value) const {
        return dispatch_(1, index, list, list, value);
    }

    Handle replace_map_value(Handle map, Handle key, Handle value) const {
        return dispatch_(2, 0, map, key, value);
    }

    Handle put_map_entry(Handle map, Handle key, Handle value) const {
        return dispatch_(3, 0, map, key, value);
    }

    Handle remove_map_entry(Handle map, Handle key) const {
        return dispatch_(4, 0, map, key, map);
    }

private:
    Mutate dispatch_;
};

}  // namespace puredart::managed
