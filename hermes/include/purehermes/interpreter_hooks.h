#pragma once

#include <string_view>

#include "purehermes/purehermes.h"

namespace purehermes {

class CallContext {
   public:
    CallContext(const CallContext&) = delete;
    CallContext& operator=(const CallContext&) = delete;

    size_t argument_count() const noexcept;
    std::optional<PrimitiveValue> argument(size_t index) const noexcept;
    std::optional<PrimitiveValue> this_value() const noexcept;
    bool set_argument(size_t index, PrimitiveValue value) noexcept;
    bool skip(PrimitiveValue result) noexcept;
    std::optional<PrimitiveValue> result() const noexcept;
    bool set_result(PrimitiveValue value) noexcept;

    // An absent argument selects this. Names are UTF-16 JavaScript keys.
    std::optional<PrimitiveValue> own_property(std::optional<size_t> argument,
                                               std::u16string_view name) const noexcept;
    bool set_own_property(std::optional<size_t> argument, std::u16string_view name,
                          PrimitiveValue value) noexcept;
    bool set_own_property_from(std::optional<size_t> argument, std::u16string_view name,
                               std::optional<size_t> source) noexcept;
    // Creation may allocate. Call it from the normal-return callback.
    bool define_own_property(std::optional<size_t> argument, std::u16string_view name,
                             PrimitiveValue value) noexcept;
    bool define_own_property_from(std::optional<size_t> argument, std::u16string_view name,
                                  std::optional<size_t> source) noexcept;

   private:
    friend struct InterpreterAccess;
    explicit CallContext(void* state) noexcept : state_(state) {}
    void* state_;
};

using CallCallback = void (*)(CallContext&, void*) noexcept;

// A thread-local, lexical registration in an interpreter built with the adapter.
// Destroy registrations in reverse order on the registering thread.
// Callbacks must not reenter Hermes. Context and user data are borrowed.
class InterpreterHook {
   public:
    InterpreterHook(const Bundle& bundle, FunctionSelector selector, CallCallback before,
                    CallCallback after = nullptr, void* user_data = nullptr) noexcept;
    InterpreterHook(const Bundle&&, FunctionSelector, CallCallback, CallCallback = nullptr,
                    void* = nullptr) = delete;
    ~InterpreterHook();
    InterpreterHook(const InterpreterHook&) = delete;
    InterpreterHook& operator=(const InterpreterHook&) = delete;
    bool active() const noexcept { return bundle_ != nullptr; }

   private:
    friend struct InterpreterAccess;
    const Bundle* bundle_{};
    uint32_t function_{};
    CallCallback before_{}, after_{};
    void* user_data_{};
    InterpreterHook* previous_{};
};

}  // namespace purehermes
