// Compiled as part of Interpreter.cpp to use the exact VM types and configuration.
#include <purehermes/interpreter_hooks.h>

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

    std::optional<HermesValue> value(std::optional<size_t> index) const {
        if (!index) return frame.getThisArgRef();
        if (*index >= frame.getArgCount()) return std::nullopt;
        return frame.getArgRef(*index);
    }

    JSObject* object(std::optional<size_t> index) const {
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
        flags.hostObject || flags.proxyObject || flags.privateName || flags.flagsTransition)
        return std::nullopt;
    return *descriptor;
}

struct CallbackScope {
    CallbackScope() { in_callback = true; }
    ~CallbackScope() { in_callback = false; }
};
}  // namespace

struct InterpreterAccess {
    static std::optional<HermesValue> dispatch(Runtime& runtime, CodeBlock* code,
                                                StackFramePtr frame, bool before,
                                                std::optional<HermesValue> result = std::nullopt) {
        if (!active_hook || in_callback || frame.isConstructorCall()) return result;
        const auto* provider = code->getRuntimeModule()->getBytecode();
        if (!llvh::isa<hermes::hbc::BCProviderFromBuffer>(provider)) return result;
        const auto bytecode = provider->getRawBuffer();
        for (auto* hook = active_hook; hook; hook = hook->previous_) {
            if (code->getFunctionID() != hook->function_) continue;
            const auto& target = hook->bundle_->bytes();
            if (bytecode.size() != target.size() ||
                !std::equal(bytecode.begin(), bytecode.end(), target.begin())) continue;
            const auto callback = before ? hook->before_ : hook->after_;
            if (!callback) return result;
            NoAllocScope no_alloc(runtime);
            NoRJSScope no_js(runtime);
            CallState state{runtime, frame, before, result};
            CallContext context{&state};
            CallbackScope scope;
            callback(context, hook->user_data_);
            return state.output;
        }
        return result;
    }
};

#define PUREHERMES_API __attribute__((visibility("default")))
PUREHERMES_API InterpreterHook::InterpreterHook(const Bundle& bundle, FunctionSelector selector,
                                                    CallCallback before, CallCallback after,
                                                    void* user_data) noexcept {
    const auto& functions = bundle.functions();
    if (bundle.version() != 99 || selector.id >= functions.size() ||
        functions[selector.id].kind != 0 || (!before && !after)) return;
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
    return !state.before && state.output ? decode(*state.output) : std::nullopt;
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
    auto& state = *static_cast<CallState*>(state_);
    auto* object = state.object(index);
    if (!object) return false;
    auto descriptor = own_descriptor(state.runtime, object, name);
    if (!descriptor || !descriptor->flags.writable) return false;
    auto encoded = encode(value);
    if (encoded.isNumber() && !SmallHermesValue::canInlineDouble(encoded.getNumber())) return false;
    JSObject::setNamedSlotValueUnsafe(
        object, state.runtime, *descriptor, SmallHermesValue::encodeHermesValue(encoded, state.runtime));
    return true;
}
#undef PUREHERMES_API
}  // namespace purehermes
