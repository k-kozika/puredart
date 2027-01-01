#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <stdexcept>

#ifndef PUREHERMES_INTERPRETER_TEST_EXECUTABLE
#include <jni.h>
#endif

#include "hermes/hermes.h"
#include "jsi/instrumentation.h"
#include "purehermes/interpreter_hooks.h"

using facebook::jsi::Runtime;
using facebook::jsi::Value;
using namespace purehermes;

namespace {

void check(bool ok, const char* label) {
    if (!ok) throw std::runtime_error(label);
}

template <class T>
bool equals(std::optional<PrimitiveValue> value, T expected) {
    const auto* typed = value ? std::get_if<T>(&*value) : nullptr;
    return typed && *typed == expected;
}

template <class T>
bool has(std::optional<PrimitiveValue> value) {
    return value && std::holds_alternative<T>(*value);
}

struct Observations {
    unsigned entered{}, returned{};
    bool ok = true;

    void expect(bool value, const char* label) noexcept {
        if (!value) std::fprintf(stderr, "Callback check failed for %s\n", label);
        ok &= value;
    }
};

void change_before(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.entered;
    seen.expect(call.argument_count() == 4 && equals(call.argument(0), 5.0) &&
                    equals(call.argument(1), false) && has<Undefined>(call.argument(2)) &&
                    has<Null>(call.argument(3)) && !call.argument(4) &&
                    has<Undefined>(call.this_value()), "external frame");
    seen.expect(call.set_argument(0, 7.5) && call.set_argument(1, true) &&
                    call.set_argument(2, Null{}) && call.set_argument(3, Undefined{}) &&
                    !call.set_argument(4, 1.0) && !call.set_result(4.0), "argument changes");
}

void change_after(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.returned;
    seen.expect(equals(call.argument(0), 7.5) && equals(call.result(), 8.5) &&
                    !call.skip(false) && !call.set_argument(0, 0.0) && call.set_result(9.5),
                "normal return");
}

void skip_before(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.entered;
    seen.expect(call.skip(false), "skip");
}

void count_before(CallContext&, void* data) noexcept {
    ++static_cast<Observations*>(data)->entered;
}

void count_after(CallContext&, void* data) noexcept {
    ++static_cast<Observations*>(data)->returned;
}

void properties(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.entered;
    seen.expect(equals(call.own_property(0, u"x"), 2.0) &&
                    equals(call.own_property(0, u"値"), 3.0) &&
                    equals(call.own_property(std::nullopt, u"x"), 4.0) &&
                    equals(call.own_property(0, u"immutable"), true), "own data");
    seen.expect(!call.own_property(0, u"accessor") && !call.own_property(0, u"inherited") &&
                    !call.own_property(0, u"missing") && !call.own_property(9, u"x") &&
                    !call.own_property(1, u"0") && !call.own_property(2, u"x") &&
                    !call.set_own_property(1, u"0", false) &&
                    !call.set_own_property(2, u"x", false) &&
                    !call.set_own_property(0, u"immutable", false) &&
                    !call.set_own_property(0, u"accessor", false) &&
                    !call.set_own_property(0, u"inherited", false) &&
                    !call.set_own_property(0, u"missing", false), "property limits");
    seen.expect(call.set_own_property_from(0, u"child", 3) &&
                    !call.set_own_property_from(0, u"immutable", 3) &&
                    !call.set_own_property_from(0, u"child", 9) &&
                    !call.define_own_property(0, u"newChild", true), "barriered reference store");
    seen.expect(call.set_own_property(0, u"x", 10.0) &&
                    call.set_own_property(0, u"値", 6.0) &&
                    call.set_own_property(std::nullopt, u"x", 20.0), "existing writable data");
}

void properties_after(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.returned;
    seen.expect(call.define_own_property_from(0, u"newChild", 3) &&
                    call.define_own_property(0, u"新", 12.125) &&
                    call.set_own_property(0, u"x", 7.5), "rooted writes after return");
    seen.expect(!call.define_own_property(0, u"accessor", true) &&
                    !call.define_own_property(0, u"newChild", true) &&
                    !call.define_own_property(0, u"0", true) &&
                    !call.define_own_property(4, u"new", true) &&
                    equals(call.result(), 36.0), "property addition constraints");
}

void receiver(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.entered;
    seen.expect(equals(call.this_value(), true), "primitive receiver");
}

void receiver_result(CallContext& call, void* data) noexcept {
    auto& seen = *static_cast<Observations*>(data);
    ++seen.returned;
    seen.expect(equals(call.result(), true) && call.set_result(Null{}), "primitive return");
}

void run(const Bundle& bundle) {
    auto runtime = facebook::hermes::makeHermesRuntime();
    auto& rt = *runtime;
    auto code = std::make_shared<facebook::jsi::StringBuffer>(std::string(
        reinterpret_cast<const char*>(bundle.bytes().data()), bundle.bytes().size()));
    rt.evaluateJavaScript(code, "interpreter_fixture.hbc");
    auto function = [&](const char* name) { return rt.global().getPropertyAsFunction(rt, name); };
    auto selector = [&](const char* name) { return FunctionSelector{bundle.function(name).id}; };
    Observations change, skipped, twin, recursion, thrown, ctor, props, recv;
    {
        InterpreterHook a(bundle, selector("change"), change_before, change_after, &change);
        InterpreterHook b(bundle, selector("skip"), skip_before, count_after, &skipped);
        InterpreterHook c(bundle, selector("twinA"), count_before, count_after, &twin);
        InterpreterHook d(bundle, selector("recur"), count_before, count_after, &recursion);
        InterpreterHook e(bundle, selector("fails"), count_before, count_after, &thrown);
        InterpreterHook f(bundle, selector("Construct"), count_before, count_after, &ctor);
        InterpreterHook g(bundle, selector("props"), properties, properties_after, &props);
        InterpreterHook h(bundle, selector("primitiveReceiver"), receiver, receiver_result, &recv);
        check(a.active() && b.active() && c.active() && d.active() && e.active() && f.active() &&
                  g.active() && h.active(), "registration");

        const Value args[] = {5, false, Value::undefined(), Value::null()};
        check(function("change").call(rt, static_cast<const Value*>(args), size_t{4}).asNumber() ==
                  9.5, "external argument and result");
        check(change.entered == 1 && change.returned == 1, "JSI call events");
        check(function("callChange").call(rt).asNumber() == 9.5, "JS-to-JS argument and result");
        check(change.entered == 2 && change.returned == 2, "JS-to-JS call events");
        check(!function("skip").call(rt).getBool(), "external skip");
        check(!function("callSkip").call(rt).getBool(), "interpreter skip");
        check(function("twinA").call(rt, 7).asNumber() == 8 &&
                  function("twinB").call(rt, 7).asNumber() == 8, "distinct functions");
        check(function("recur").call(rt, 9).asNumber() == 9, "recursive calls");
        check(function("catchFailure").call(rt).asNumber() == 47, "caught throw");
        check(function("Construct").callAsConstructor(rt, 12).asObject(rt)
                  .getProperty(rt, "n").asNumber() == 12, "constructor");
        function("prepareProps").call(rt);
        rt.instrumentation().collectGarbage("promote property receiver");
        check(function("callProps").call(rt).asNumber() == 36, "property result");
        rt.instrumentation().collectGarbage("collect after property writes");
        check(function("checkHeldProps").call(rt).getBool(), "reference properties survive GC");
        auto bind = function("primitiveReceiver").getPropertyAsFunction(rt, "bind");
        auto bound = bind.callWithThis(rt, function("primitiveReceiver"), true);
        check(bound.asObject(rt).asFunction(rt).call(rt).isNull(), "bound receiver and return");
        check(rt.global().getProperty(rt, "effects").asNumber() == 0,
              "skip and property operations have no JS side effects");
    }
    check(change.ok && change.entered == 2 && change.returned == 2, "before/after once");
    check(skipped.ok && skipped.entered == 2 && skipped.returned == 0, "skip without after");
    check(twin.entered == 1 && twin.returned == 1, "only selected HBC ID");
    check(recursion.entered == 10 && recursion.returned == 10, "recursion count");
    check(thrown.entered == 1 && thrown.returned == 0, "throw without after");
    check(ctor.entered == 0 && ctor.returned == 0, "constructor without callbacks");
    check(props.ok && props.entered == 1 && props.returned == 1, "property operations");
    check(recv.ok && recv.entered == 1 && recv.returned == 1, "this and return values");
    check(function("skip").call(rt).asNumber() == -1, "scope restores baseline");
    // The generator factory and body can have different names or share a name.
    size_t generator_candidates = 0;
    for (const auto& entry : bundle.functions()) {
        if (!entry.generator) continue;
        ++generator_candidates;
        Observations generator;
        InterpreterHook hook(bundle, {entry.id}, count_before, count_after, &generator);
        check(function("callObservedGenerator").call(rt).asNumber() == 83, "generator execution");
        check(generator.entered == 0 && generator.returned == 0, "generator without callbacks");
    }
    check(generator_candidates == 2, "generator factory and body");
    check(std::equal(bundle.bytes().begin(), bundle.bytes().end(), code->data()),
          "bytecode remains unchanged");
}

std::string verify(const char* file) {
    try {
        auto bundle = Bundle::read_file(file);
        const auto& first = bundle.function("twinA");
        const auto& second = bundle.function("twinB");
        check(first.id != second.id && first.offset == second.offset, "shared bytecode fixture");
        run(bundle);
        run(bundle);
        return "PASS HBC " + std::to_string(bundle.version()) +
            " interpreter hooks, JSI and JS-to-JS, runtimes=2, page_size=" +
            std::to_string(sysconf(_SC_PAGESIZE));
    } catch (const std::exception& error) {
        return std::string("FAIL ") + error.what();
    }
}

}  // namespace

#ifdef PUREHERMES_INTERPRETER_TEST_EXECUTABLE
int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: %s fixture.hbc\n", argv[0]);
        return 2;
    }
    const auto result = verify(argv[1]);
    std::puts(result.c_str());
    return result.rfind("PASS ", 0) == 0 ? 0 : 1;
}
#else
extern "C" JNIEXPORT jstring JNICALL Java_org_purehermes_test_MainActivity_run(
    JNIEnv* env, jclass, jstring path) {
    const char* file = env->GetStringUTFChars(path, nullptr);
    if (!file) return nullptr;
    const auto result = verify(file);
    env->ReleaseStringUTFChars(path, file);
    return env->NewStringUTF(result.c_str());
}
#endif
