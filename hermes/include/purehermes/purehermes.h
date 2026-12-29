#pragma once
#include <functional>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "purehermes/bytecode.h"

namespace purehermes {
struct FunctionSelector {
    uint32_t id;
};
struct StringSelector {
    uint32_t id;
};
struct Undefined {};
struct Null {};
using PrimitiveValue = std::variant<Undefined, Null, bool, double>;

class BeforeContext {
   public:
    size_t argument_count() const noexcept { return arguments_.size(); }
    std::optional<PrimitiveValue> argument(size_t index) const noexcept {
        if (index >= arguments_.size()) return std::nullopt;
        return changes_[index] ? changes_[index] : arguments_[index];
    }
    std::optional<PrimitiveValue> this_value() const noexcept { return this_; }
    bool set_argument(size_t index, PrimitiveValue value) noexcept {
        if (index >= changes_.size()) return false;
        changes_[index] = value;
        return true;
    }
    void skip(PrimitiveValue result) noexcept { skip_ = result; }

   private:
    friend struct RuntimeAccess;
    std::vector<std::optional<PrimitiveValue>> arguments_, changes_;
    std::optional<PrimitiveValue> this_, skip_;
};

class PropertyContext {
   public:
    enum class Operation { read, write };
    Operation operation() const noexcept { return operation_; }
    uint32_t function_id() const noexcept { return function_; }
    uint32_t instruction_offset() const noexcept { return offset_; }
    std::optional<uint32_t> string_id() const noexcept { return string_id_; }
    std::optional<PrimitiveValue> computed_key() const noexcept { return key_; }
    std::optional<PrimitiveValue> value() const noexcept { return value_; }
    bool replace(PrimitiveValue value) noexcept {
        if (!replaceable_) return false;
        replacement_ = value;
        return true;
    }

   private:
    friend struct RuntimeAccess;
    Operation operation_{};
    uint32_t function_{}, offset_{};
    std::optional<uint32_t> string_id_;
    std::optional<PrimitiveValue> key_, value_, replacement_;
    bool replaceable_{true};
};

struct ReturnOptions {
    bool capture_arguments{};
};

class ReturnContext {
   public:
    double number() const noexcept { return result_; }
    // These are copies of primitive values in the frame at normal return.
    std::optional<size_t> argument_count() const noexcept { return argument_count_; }
    std::optional<PrimitiveValue> argument(size_t index) const noexcept {
        return index < arguments_.size() ? arguments_[index] : std::nullopt;
    }
    std::optional<PrimitiveValue> this_value() const noexcept { return this_; }

    void set_number(double value) noexcept {
        result_ = value;
        changed_ = true;
    }

   private:
    friend struct RuntimeAccess;
    double result_{};
    bool changed_{};
    std::optional<size_t> argument_count_;
    std::vector<std::optional<PrimitiveValue>> arguments_;
    std::optional<PrimitiveValue> this_;
};
// ELF build-specific data, generated/verified offline; not selected by HBC alone.
struct RuntimeProfile {
    std::string build_id;
    uint32_t hbc_version{};
    uintptr_t factory_rva{}, map_string_rva{}, destructor_rva{};
    uintptr_t dispatch_table_rva{}, ret_handler_rva{};
    uint32_t factory_instruction{}, map_instruction{}, destructor_instruction{};
    uint8_t ip_register{}, frame_register{};
    bool factory_sret{};
    uintptr_t lazy_string_rva{}, symbol_handle_rva{};
    uint32_t lazy_instruction{}, symbol_handle_instruction{};
    bool lazy_has_runtime{};
    int32_t closure_offset{};
    uint32_t function_codeblock_offset{};
    uint32_t module_runtime_offset{}, pointer_key_offset{};
    struct ArgumentLayout {
        int32_t count_offset{}, this_offset{};
    } arguments{};
    struct DispatchLayout {
        uint16_t opcode_count{};
        uint8_t runtime_register{};
        int32_t new_target_offset{};
        uint64_t fingerprint{};
    } dispatch{};
};
enum class InstallState { installed, unsupported, rejected, protection_error };
struct InstallResult {
    InstallState state{InstallState::rejected};
    std::string message;
    bool hooks_active{};
    explicit operator bool() const noexcept { return state == InstallState::installed; }
};
struct HermesModule {
    uintptr_t base{};
    std::string build_id;
};
HermesModule module_at(uintptr_t base);
std::vector<RuntimeProfile> supported_profiles();
class HookPlan {
   public:
    // Configure before bundle execution. Copies are owned until process exit
    // after successful installation; destroying HookPlan never live-unhooks.
    explicit HookPlan(Bundle bundle);
    HookPlan& on_return(FunctionSelector, std::function<void(ReturnContext&)>);
    HookPlan& on_return(FunctionSelector, std::function<void(ReturnContext&)>, ReturnOptions);
    HookPlan& before(FunctionSelector, std::function<void(BeforeContext&)>);
    HookPlan& watch_properties(std::function<void(PropertyContext&)>);
    // Entire module string ID, including every shared use. UTF-8 ASCII initially.
    HookPlan& map_literal(StringSelector, std::string replacement);
    InstallResult install(HermesModule, const RuntimeProfile&) noexcept;
    InstallResult install(HermesModule) noexcept;

   private:
    friend struct RuntimeAccess;
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
}  // namespace purehermes
