#include <dlfcn.h>
#include <hermes/hermes.h>
#include <jsi/jsi.h>
#include <purehermes/purehermes.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#ifdef PUREHERMES_GENERATED_STOCK_PROFILE
#include "profile.h"
#endif
#ifdef PUREHERMES_STOCK_TEST_JNI
#include <jni.h>
#endif

namespace ph = purehermes;
namespace jsi = facebook::jsi;

static void check(bool condition, const char* label) {
    if (!condition) throw std::runtime_error(label);
}

static std::string run(const char* path) {
    const auto bundle = ph::Bundle::read_file(path);
    const auto& bytes = bundle.bytes();
    auto buffer = std::make_shared<jsi::StringBuffer>(
        std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
    auto runtime = facebook::hermes::makeHermesRuntime();
    auto& rt = *runtime;
    const auto call = [&](const char* name, auto&&... args) {
        return rt.global().getPropertyAsFunction(rt, name).call(rt, args...);
    };
    Dl_info info{};
    check(dladdr(reinterpret_cast<const void*>(&facebook::hermes::makeHermesRuntime), &info),
          "locate stock VM");
    auto module = ph::module_at(reinterpret_cast<uintptr_t>(info.dli_fbase));
    auto hits = std::make_shared<unsigned>(0);
    const auto write_catch_id = bundle.function("writeAndCatch").id;
    const auto read_id = bundle.function("propertyRead").id;
    const auto write_id = bundle.function("propertyWrite").id;
    const auto index_read_id = bundle.function("indexRead").id;
    const auto index_write_id = bundle.function("indexWrite").id;
    const auto fixed_index_read_id = bundle.function("fixedIndexRead").id;
    ph::HookPlan plan(bundle);
    plan.before({bundle.function("update").id}, [](ph::BeforeContext& context) {
        const auto arg = context.argument(0);
        if (!arg || !std::holds_alternative<double>(*arg)) return;
        const auto input = std::get<double>(*arg);
        if (input < 0) context.skip(42.);
        else context.set_argument(0, input + 9);
    });
    plan.on_return({bundle.function("update").id}, [hits](ph::ReturnContext&) { ++*hits; });
    plan.watch_properties([=](ph::PropertyContext& context) {
        const auto id = context.function_id();
        if (id != read_id && id != write_id && id != write_catch_id &&
            id != index_read_id && id != index_write_id && id != fixed_index_read_id) return;
        const auto value = context.value();
        if (!value || !std::holds_alternative<double>(*value)) return;
        const bool read = context.operation() == ph::PropertyContext::Operation::read;
        context.replace(std::get<double>(*value) + (read ? 100 : 10));
    });
#ifdef PUREHERMES_GENERATED_STOCK_PROFILE
    const auto profile = generated_profile();
#else
    const auto profiles = ph::supported_profiles();
    const auto selected = std::find_if(profiles.begin(), profiles.end(),
        [&](const auto& profile) { return profile.build_id == module.build_id; });
    check(selected != profiles.end() && selected->dispatch.opcode_count, "stock profile");
    const auto profile = *selected;
#endif
    auto mismatched = profile;
    mismatched.dispatch.fingerprint ^= 1;
    const auto rejected = plan.install(module, mismatched);
    check(rejected.state == ph::InstallState::rejected && !rejected.hooks_active,
          "mismatched dispatch fingerprint rejected before publication");
#ifdef PUREHERMES_GENERATED_STOCK_PROFILE
    const auto result = plan.install(module, profile);
#else
    const auto result = plan.install(module);
#endif
    if (!result) throw std::runtime_error(result.message);
    rt.evaluateJavaScript(buffer, path);
    check(call("update", 1.).asNumber() == 11, "before from JSI");
    check(call("callFromJS", 2.).asNumber() == 12, "before from JS");
    check(call("update", -1.).asNumber() == 42 &&
              call("callFromJS", -1.).asNumber() == 42 && *hits == 2 &&
              rt.global().getProperty(rt, "calls").asNumber() == 2,
          "skip side effects and on_return");
    jsi::Object object(rt);
    object.setProperty(rt, "value", 1.);
    for (int i = 0; i < 20; ++i) {
        const auto value = double(i);
        check(call("propertyWrite", object, value).asNumber() == value, "preserve write input");
        check(object.getProperty(rt, "value").asNumber() == value + 10, "named write");
        check(call("propertyRead", object).asNumber() == value + 110, "named read");
    }
    jsi::Array array(rt, 1);
    check(call("indexWrite", array, 0., 2.).asNumber() == 2, "preserve computed write input");
    check(array.getValueAtIndex(rt, 0).asNumber() == 12, "computed write");
    check(call("indexRead", array, 0.).asNumber() == 112, "computed read");
    check(call("fixedIndexRead", array).asNumber() == 112, "literal array index read");
    auto getter = call("getterObject").asObject(rt);
    check(call("propertyRead", getter).asNumber() == 103, "getter re-enters the interpreter");
    auto setter = call("throwingObject").asObject(rt);
    check(call("writeAndCatch", setter, 37.).asNumber() == 37, "restore on caught setter exception");
    check(rt.global().getProperty(rt, "setterInput").asNumber() == 47, "setter receives replacement");
    auto second = facebook::hermes::makeHermesRuntime();
    second->evaluateJavaScript(buffer, path);
    check(second->global().getPropertyAsFunction(*second, "update").call(*second, 2.).asNumber() ==
              12 && *hits == 3, "independent runtime");
    check(std::equal(bytes.begin(), bytes.end(), buffer->data()), "original HBC bytes");
    return "PASS HBC " + std::to_string(bundle.version()) +
        " stock before/skip and property access, page size " + std::to_string(sysconf(_SC_PAGESIZE));
}

#ifdef PUREHERMES_STOCK_TEST_JNI
extern "C" JNIEXPORT jstring JNICALL Java_org_purehermes_test_MainActivity_run(
    JNIEnv* env, jclass, jstring path) {
    const char* file = env->GetStringUTFChars(path, nullptr);
    if (!file) return nullptr;
    std::string result;
    try {
        result = run(file);
    } catch (const std::exception& error) {
        result = std::string("FAIL ") + error.what();
    }
    env->ReleaseStringUTFChars(path, file);
    return env->NewStringUTF(result.c_str());
}
#else
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        std::puts(run(argv[1]).c_str());
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        return 1;
    }
}
#endif
