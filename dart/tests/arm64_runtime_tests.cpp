#include <puredart/puredart.h>
#include <purenative/hook.h>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <sys/mman.h>
#include <unistd.h>

namespace {
void expect(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
struct Output {
    uintptr_t result, x16, x17, x18, thr, pp, heap, after_sp, before_sp;
    double fp;
    uintptr_t dart_sp;
};
extern "C" void test_dart_target();
extern "C" void test_dart_return();
extern "C" void test_recursive_target();
extern "C" void test_recursive_return();
extern "C" void test_call_dart(Output*, uintptr_t, uintptr_t, double);
extern "C" void test_call_dart_at(Output*, uintptr_t, uintptr_t, uintptr_t, double);
void registers(const Output& output) {
    expect(output.x16 == 0x1616 && output.x17 == 0x1717 && output.x18 == 0x1818,
           "IP/platform registers restored");
    expect(output.thr == 0x2626 && output.pp == 0x2727 && output.heap == 0x2828,
           "Dart reserved registers restored");
    expect(output.after_sp == output.before_sp, "CPU stack restored");
    expect(output.dart_sp == output.before_sp - 8, "Dart stack restored");
}
}
int main() {
    using namespace puredart;
    Output output{};
    const uintptr_t target = reinterpret_cast<uintptr_t>(&test_dart_target);
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 5, "unhooked target");
    expect(hook(target, [](HookContext& c) {
        expect(c.reg(16) == 0x1616 && c.reg(17) == 0x1717, "snapshot includes input IP values");
        expect(c.set_arg(0, 10), "set argument");
        // Stress C++ calls and allocation while the shim holds Dart registers.
        std::string scratch(128, 'x');
        expect(scratch.size() == 128, "callback runs C++");
    }), "install continuing hook");
    expect(!hook(target, [](HookContext&) {}), "reject duplicate hook");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 13 && output.fp == 1.5, "modified arguments and FP input continue");
    registers(output);
    expect(unhook(target) && hook_count() == 0, "remove continuing hook");
    expect(hook(target, [](HookContext& c) { c.set_return(42); }), "reinstall overriding hook");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 42, "integer return override");
    registers(output);
    expect(unhook(target), "remove override");
    expect(hook(target, [](HookContext& c) { c.set_fp_return(3.25); }), "install FP override");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.fp == 3.25, "FP return override");
    registers(output);
    expect(unhook(target), "remove FP override");
    expect(hook(target, [target](HookContext&) { expect(!unhook(target), "reject removal from callback"); }),
           "install callback removal test");
    test_call_dart(&output, 2, 3, 1.5);
    expect(unhook(target), "remove outside callback");

    const auto return_site = reinterpret_cast<uintptr_t>(&test_dart_return);
    expect(!hook_return(target, [](PostHookContext&) {}), "reject non-RET site");
    size_t post_calls = 0;
    expect(hook_return(return_site, [&](PostHookContext& c) {
        ++post_calls;
        expect(c.result() == 11 && c.fp_result<double>() == 1.5, "actual x0 and d0 results");
        expect(c.heap_register() == 0x2828, "post callback sees Dart heap register");
        c.set_result(21);
        c.set_fp_result(4.25);
    }), "install at exact RET");
    expect(hook(target, [](HookContext& c) { c.set_arg(0, 8); }), "before plus post");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 21 && output.fp == 4.25 && post_calls == 1, "post replaces return");
    registers(output);
    expect(unhook(target), "remove combined before hook");
    expect(hook(target, [](HookContext& c) { c.set_return(42); }), "before skip with post installed");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 42 && post_calls == 1, "skip does not run post");
    expect(unhook(target) && unhook(return_site), "remove skip and post");

    expect(hook_return(return_site, [](PostHookContext& c) {
        c.set_result(99);
        throw std::runtime_error("post callback");
    }), "install throwing post callback");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 5, "throwing callback preserves original result");
    registers(output);
    expect(unhook(return_site), "remove throwing post");

    const auto recursive = reinterpret_cast<uintptr_t>(&test_recursive_target);
    const auto recursive_return = reinterpret_cast<uintptr_t>(&test_recursive_return);
    post_calls = 0;
    expect(hook_return(recursive_return, [&](PostHookContext& c) {
        expect(c.result() == post_calls, "recursive return order");
        ++post_calls;
    }), "install recursive post");
    test_call_dart_at(&output, 6, 0, recursive, 1.5);
    expect(post_calls == 7 && output.result == 6, "one post for each recursive return");
    registers(output);
    expect(unhook(recursive_return), "remove recursive post");

    constexpr size_t kStride = 32;
    const size_t capacity = hook_capacity();
    const size_t size = (capacity + 1) * kStride;
    auto* code = static_cast<unsigned char*>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    expect(code != MAP_FAILED, "allocate slot targets");
    const auto address = [&](size_t slot) { return reinterpret_cast<uintptr_t>(code + slot * kStride); };
    const uint32_t instructions[] = {purenative::kBtiC, 0xa9bf79fd, 0xd2800020, 0xa8c179fd, purenative::kRet};
    for (size_t i = 0; i <= capacity; ++i)
        std::memcpy(code + i * kStride, instructions, sizeof(instructions));
    __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + size));
    expect(mprotect(code, size, PROT_READ | PROT_EXEC) == 0, "protect slot targets");

    bool nested_call = false;
    for (size_t i = 0; i < capacity; ++i) {
        expect(hook(address(i), [&, i](HookContext& c) {
            expect(!unhook(address(i)), "reject removal while the slot is active");
            if (nested_call) {
                expect(!unhook(address(capacity - 1)), "reject removal of an outer slot");
            }
            if (i + 1 == capacity && i != 0) {
                nested_call = true;
                Output nested{};
                test_call_dart_at(&nested, 2, 3, address(0), 1.5);
                nested_call = false;
                expect(nested.result == 100, "nested hook uses its own callback");
                expect(!unhook(address(i)), "outer slot is still active after nested dispatch");
            }
            c.set_return(100 + i);
        }), "fill slots");
    }
    expect(hook_count() == capacity, "all slots are active");
    expect(!hook(address(capacity), [](HookContext&) {}), "reject overflow");
    for (size_t i = 0; i < capacity; ++i) {
        test_call_dart_at(&output, 2, 3, address(i), 1.5);
        expect(output.result == 100 + i, "proxy uses its own callback");
        registers(output);
    }
    expect(unhook(address(capacity - 1)), "release last slot");
    test_call_dart_at(&output, 2, 3, address(capacity - 1), 1.5);
    expect(output.result == 1, "release restores original entry");
    size_t reused_calls = 0;
    expect(hook(address(capacity), [&](HookContext&) { ++reused_calls; }), "reuse last slot");
    test_call_dart_at(&output, 2, 3, address(capacity), 1.5);
    expect(output.result == 1 && reused_calls == 1, "reused slot dispatches and runs original");
    expect(unhook(address(capacity)), "release reused slot");
    for (size_t i = 0; i + 1 < capacity; ++i) expect(unhook(address(i)), "release slots");
    expect(hook_count() == 0, "no hooks remain active");
    test_call_dart(&output, 2, 3, 1.5);
    expect(output.result == 5, "original behavior restored");
    munmap(code, size);
    std::puts("puredart ARM64 runtime tests passed");
}
