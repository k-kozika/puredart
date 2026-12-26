// Compiled as part of Interpreter.cpp to use the exact VM types and configuration.
#include <purehermes/interpreter_hooks.h>
#include <cmath>

#if HERMESVM_JIT
#error The PureHermes interpreter adapter requires a build without JIT.
#endif

#include "hermes/VM/SmallHermesValue-inline.h"
#include "hermes/VM/StringView.h"

namespace purehermes {
namespace {
using namespace hermes::vm;

thread_local InterpreterHook* active_hook;
thread_local bool in_callback;

struct CallState {
    Runtime& runtime;
    StackFramePtr frame;
    bool before;
    std::optional<HermesValue> output;
    const PinnedHermesValue* return_slot{};
    bool property_exception{};

    std::optional<HermesValue> value(std::optional<size_t> index) const {
        if (!index) return frame.getThisArgRef();
        if (*index >= frame.getArgCount()) return std::nullopt;
        return frame.getArgRef(*index);
    }

    JSObject* object(std::optional<size_t> index) const {
        if (property_exception) return nullptr;
        auto receiver = value(index);
        if (!receiver || !receiver->isObject()) return nullptr;
        auto* object = vmcast<JSObject>(*receiver);
        if (object->getKind() != CellKind::JSObjectKind || object->isLazy() ||
            object->isHostObject() || object->isProxyObject()) return nullptr;
        return object;
    }
};

std::optional<PrimitiveValue> decode(HermesValue value) {
    if (value.isUndefined()) return Undefined{};
    if (value.isNull()) return Null{};
    if (value.isBool()) return value.getBool();
    if (value.isNumber()) return value.getNumber();
    return std::nullopt;
}

HermesValue encode(PrimitiveValue value) {
    if (auto* number = std::get_if<double>(&value))
        return HermesValue::encodeUntrustedNumberValue(*number);
    if (auto* boolean = std::get_if<bool>(&value))
        return HermesValue::encodeBoolValue(*boolean);
    if (std::holds_alternative<Null>(value)) return HermesValue::encodeNullValue();
    return HermesValue::encodeUndefinedValue();
}

std::optional<NamedPropertyDescriptor> own_descriptor(Runtime& runtime, JSObject* object,
                                                       std::u16string_view name) {
    GCScope handles(runtime);
    const auto marker = handles.createMarker();
    auto* shape = object->getClass(runtime);
    SymbolID symbol = SymbolID::empty();
    HiddenClass::forEachPropertyNoAlloc(
        shape, runtime, [&](SymbolID id, NamedPropertyDescriptor) {
            if (symbol.isValid() || !id.isUniqued()) return;
            if (runtime.getIdentifierTable().getStringView(runtime, id).equals(
                    llvh::ArrayRef<char16_t>(name.data(), name.size()))) symbol = id;
            handles.flushToMarker(marker);
        });
    if (!symbol.isValid()) return std::nullopt;
    auto descriptor = HiddenClass::findPropertyNoAlloc(shape, runtime, symbol);
    if (!descriptor) return std::nullopt;
    const auto flags = descriptor->flags;
    if (!flags.isValid() || flags.accessor || flags.indexed || flags.internalSetter ||
        flags.hostObject || flags.proxyObject || flags.flagsTransition)
        return std::nullopt;
#if PUREHERMES_ADAPTER_HBC_VERSION >= 99
    if (flags.privateName) return std::nullopt;
#endif
    return *descriptor;
}

bool can_store_without_allocation(HermesValue value) {
#if PUREHERMES_ADAPTER_HBC_VERSION == 96 && defined(HERMESVM_ALLOW_COMPRESSED_POINTERS)
#ifdef HERMESVM_SANITIZE_HANDLES
    if (!value.isPointer()) return false;
#endif
    if (!value.isNumber()) return true;
    // This range fits the old compressed small-integer slot without boxing.
    const double number = value.getNumber();
    constexpr double limit = 1 << 27;
    return number >= -limit && number < limit && number == std::trunc(number) &&
        (number != 0 || !std::signbit(number));
#elif PUREHERMES_ADAPTER_HBC_VERSION == 97 && defined(HERMESVM_BOXED_DOUBLES)
#ifdef HERMESVM_SANITIZE_HANDLES
    if (!value.isPointer()) return false;
#endif
    return !value.isNumber();
#elif PUREHERMES_ADAPTER_HBC_VERSION >= 99
    return !value.isNumber() || SmallHermesValue::canInlineDouble(value.getNumber());
#else
    (void)value;
    return true;
#endif
}

bool set_property(CallState& state, std::optional<size_t> index, std::u16string_view name,
                  HermesValue value) {
    auto* object = state.object(index);
    if (!object) return false;
    auto& runtime = state.runtime;
    const auto descriptor = own_descriptor(runtime, object, name);
    if (!descriptor || !descriptor->flags.writable) return false;
    if (state.before) {
        if (!can_store_without_allocation(value)) return false;
        JSObject::setNamedSlotValueUnsafe(
            object, runtime, *descriptor, SmallHermesValue::encodeHermesValue(value, runtime));
    } else {
        GCScope handles(runtime);
        const auto receiver = runtime.makeHandle(object);
        const auto rooted = runtime.makeHandle(value);
        const auto encoded = SmallHermesValue::encodeHermesValue(rooted.get(), runtime);
        JSObject::setNamedSlotValueUnsafe(receiver.get(), runtime, *descriptor, encoded);
    }
    return true;
}

bool define_property(CallState& state, std::optional<size_t> index, std::u16string_view name,
                     HermesValue value) {
    if (state.before || (!name.empty() && hermes::toArrayIndex(name.begin(), name.end())))
        return false;
    auto* object = state.object(index);
    if (!object || !object->isExtensible()) return false;

    auto& runtime = state.runtime;
    GCScope handles(runtime);
    const auto receiver = runtime.makeHandle(object);
    const auto rooted = runtime.makeHandle(value);
    auto symbol = runtime.getIdentifierTable().getSymbolHandle(
        runtime, UTF16Ref(name.data(), name.size()));
    if (symbol == ExecutionStatus::EXCEPTION) {
        state.property_exception = true;
        return false;
    }
    NamedPropertyDescriptor existing;
    if (JSObject::getOwnNamedDescriptor(receiver, runtime, (*symbol).get(), existing)) return false;
    const auto status = JSObject::defineNewOwnProperty(
        receiver, runtime, (*symbol).get(), PropertyFlags::defaultNewNamedPropertyFlags(), rooted);
    state.property_exception = status == ExecutionStatus::EXCEPTION;
    return !state.property_exception;
}

struct CallbackScope {
    CallbackScope() { in_callback = true; }
    ~CallbackScope() { in_callback = false; }
};
}  // namespace

struct InterpreterAccess {
    static bool active() { return active_hook && !in_callback; }

    static void dispatch(CallState& state, hermes::vm::CodeBlock* code) {
        if (!active() || state.frame.isConstructorCall()) return;
#if PUREHERMES_ADAPTER_HBC_VERSION == 96
        // This bytecode format has no function kind. Use the VM's callee type
        // to exclude generator and async frames. Direct calls have no JS callee object.
        const auto callee = state.frame.getCalleeClosureOrCBRef();
        if (callee.isObject() && vmcast<JSObject>(callee)->getKind() != CellKind::JSFunctionKind)
            return;
#endif
        const auto bytecode = code->getRuntimeModule()->getBytecode()->getRawBuffer();
        if (bytecode.empty()) return;
        for (auto* hook = active_hook; hook; hook = hook->previous_) {
            if (code->getFunctionID() != hook->function_) continue;
            const auto& target = hook->bundle_->bytes();
            if (bytecode.size() != target.size() ||
                !std::equal(bytecode.begin(), bytecode.end(), target.begin())) continue;
            const auto callback = state.before ? hook->before_ : hook->after_;
            if (!callback) return;
            NoRJSScope no_js(state.runtime);
            CallContext context{&state};
            CallbackScope scope;
            callback(context, hook->user_data_);
            return;
        }
    }

    static std::optional<HermesValue> before(Runtime& runtime, hermes::vm::CodeBlock* code,
                                              StackFramePtr frame) {
        if (!active()) return std::nullopt;
        NoAllocScope no_alloc(runtime);
        CallState state{runtime, frame, true, std::nullopt};
        dispatch(state, code);
        return state.output;
    }

    static CallResult<HermesValue> after(Runtime& runtime, hermes::vm::CodeBlock* code,
                                        StackFramePtr frame, const PinnedHermesValue& result) {
        CallState state{runtime, frame, false, std::nullopt, &result};
        dispatch(state, code);
        if (state.property_exception) return ExecutionStatus::EXCEPTION;
        // The interpreter register is a GC root and may have been relocated.
        return state.output.value_or(result);
    }
};

#define PUREHERMES_API __attribute__((visibility("default")))
PUREHERMES_API InterpreterHook::InterpreterHook(const Bundle& bundle, FunctionSelector selector,
                                                    CallCallback before, CallCallback after,
                                                    void* user_data) noexcept {
    const auto& functions = bundle.functions();
    if (bundle.version() != PUREHERMES_ADAPTER_HBC_VERSION || selector.id >= functions.size() ||
        functions[selector.id].kind != 0 || functions[selector.id].generator ||
        (!before && !after)) return;
    bundle_ = &bundle;
    function_ = selector.id;
    before_ = before;
    after_ = after;
    user_data_ = user_data;
    previous_ = active_hook;
    active_hook = this;
}

PUREHERMES_API InterpreterHook::~InterpreterHook() {
    if (!active()) return;
    // Enforce lexical destruction on the registering thread.
    if (active_hook != this) std::terminate();
    active_hook = previous_;
}

PUREHERMES_API size_t CallContext::argument_count() const noexcept {
    return static_cast<CallState*>(state_)->frame.getArgCount();
}
PUREHERMES_API std::optional<PrimitiveValue> CallContext::argument(size_t index) const noexcept {
    auto value = static_cast<CallState*>(state_)->value(index);
    return value ? decode(*value) : std::nullopt;
}
PUREHERMES_API std::optional<PrimitiveValue> CallContext::this_value() const noexcept {
    return decode(static_cast<CallState*>(state_)->frame.getThisArgRef());
}
PUREHERMES_API bool CallContext::set_argument(size_t index, PrimitiveValue value) noexcept {
    auto& state = *static_cast<CallState*>(state_);
    if (!state.before || index >= state.frame.getArgCount()) return false;
    state.frame.getArgRef(index) = encode(value);
    return true;
}
PUREHERMES_API bool CallContext::skip(PrimitiveValue result) noexcept {
    auto& state = *static_cast<CallState*>(state_);
    if (!state.before) return false;
    state.output.emplace(encode(result));
    return true;
}
PUREHERMES_API std::optional<PrimitiveValue> CallContext::result() const noexcept {
    auto& state = *static_cast<CallState*>(state_);
    if (state.before) return std::nullopt;
    return decode(state.output.value_or(*state.return_slot));
}
PUREHERMES_API bool CallContext::set_result(PrimitiveValue value) noexcept {
    auto& state = *static_cast<CallState*>(state_);
    if (state.before) return false;
    state.output.emplace(encode(value));
    return true;
}
PUREHERMES_API std::optional<PrimitiveValue> CallContext::own_property(
    std::optional<size_t> index, std::u16string_view name) const noexcept {
    auto& state = *static_cast<CallState*>(state_);
    auto* object = state.object(index);
    if (!object) return std::nullopt;
    auto descriptor = own_descriptor(state.runtime, object, name);
    if (!descriptor) return std::nullopt;
    return decode(JSObject::getNamedSlotValueUnsafe(object, state.runtime, *descriptor)
                      .unboxToHV(state.runtime));
}
PUREHERMES_API bool CallContext::set_own_property(
    std::optional<size_t> index, std::u16string_view name, PrimitiveValue value) noexcept {
    return set_property(*static_cast<CallState*>(state_), index, name, encode(value));
}
PUREHERMES_API bool CallContext::set_own_property_from(
    std::optional<size_t> index, std::u16string_view name, std::optional<size_t> source) noexcept {
    auto& state = *static_cast<CallState*>(state_);
    const auto value = state.value(source);
    return value && set_property(state, index, name, *value);
}
PUREHERMES_API bool CallContext::define_own_property(
    std::optional<size_t> index, std::u16string_view name, PrimitiveValue value) noexcept {
    return define_property(*static_cast<CallState*>(state_), index, name, encode(value));
}
PUREHERMES_API bool CallContext::define_own_property_from(
    std::optional<size_t> index, std::u16string_view name, std::optional<size_t> source) noexcept {
    auto& state = *static_cast<CallState*>(state_);
    const auto value = state.value(source);
    return value && define_property(state, index, name, *value);
}
#undef PUREHERMES_API
}  // namespace purehermes
