#pragma once

#include <jsi/jsi.h>

#include <stdexcept>
#include <string_view>
#include <thread>

#include "purehermes/purehermes.h"

namespace purehermes {

// Owns JSI roots. Construct, use and destroy on the VM thread, before the
// JSI Runtime is destroyed. Hook callbacks may retain PreparedValue tokens.
class PreparedValues {
   public:
    PreparedValues(facebook::jsi::Runtime& runtime, const HookPlan& plan)
        : runtime_(runtime), plan_(plan), probe_(load_probe()), thread_(std::this_thread::get_id()) {}
    PreparedValues(const PreparedValues&) = delete;
    PreparedValues& operator=(const PreparedValues&) = delete;

    PreparedValue string(std::string_view utf8) {
        check_thread();
        const auto* chars = utf8.empty() ? "" : utf8.data();
        return add(facebook::jsi::String::createFromUtf8(
            runtime_, reinterpret_cast<const uint8_t*>(chars), utf8.size()));
    }

    // Create the object with this same JSI Runtime.
    PreparedValue object(facebook::jsi::Object value) {
        return add(std::move(value));
    }

   private:
    struct JsiAccess : facebook::jsi::Runtime {
        using Runtime::getPointerValue;
    };

    struct Root {
        facebook::jsi::Value value;
        std::shared_ptr<const detail::PreparedRoot> state;
    };

    facebook::jsi::Function load_probe() {
        const auto& bytes = plan_.preparation_probe().bytes();
        auto buffer = std::make_shared<facebook::jsi::StringBuffer>(
            std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        return runtime_.evaluateJavaScript(buffer, "purehermes-root-probe.hbc")
            .asObject(runtime_).asFunction(runtime_);
    }

    void check_thread() const {
        if (thread_ != std::this_thread::get_id())
            throw std::logic_error("prepare values on the registering VM thread");
        plan_.preparation_probe();
    }

    PreparedValue add(facebook::jsi::Value value) {
        check_thread();
        const auto kind = value.isString() ? ValueKind::string : ValueKind::object;
        auto state = plan_.prepare_root(JsiAccess::getPointerValue(value), kind,
                                       [&] { probe_.call(runtime_, value); });
        roots_.push_back({std::move(value), state});
        return PreparedValue(state);
    }

    facebook::jsi::Runtime& runtime_;
    HookPlan plan_;
    facebook::jsi::Function probe_;
    std::thread::id thread_;
    std::vector<Root> roots_;
};

}  // namespace purehermes
