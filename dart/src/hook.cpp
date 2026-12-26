#include "hook_internal.h"

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <new>
#include <purenative/hook.h>
#include <thread>
#include <utility>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

#include "puredart/puredart.h"

namespace {

#define PUREDART_HOOK_SLOT(number)
#include "hook_slots.inc"
#undef PUREDART_HOOK_SLOT

constexpr size_t kHookSlots = PUREDART_INTERNAL_HOOK_CAPACITY;

struct Slot {
    // The callback object is immutable after publication. The atomic pointer
    // establishes a happens-before edge from construction to dispatch without
    // putting a lock or a shared_ptr reference-count update on every hook call.
    std::unique_ptr<puredart::HookCallback> callback;
    std::atomic<puredart::HookCallback*> published_callback{nullptr};
    std::atomic<size_t> dispatchers{0};
    uintptr_t address{};
    purenative::Handle handle{};
};

std::array<Slot, kHookSlots> slots;
std::mutex slots_mutex;
std::atomic<size_t> active_slots{0};
struct DispatchFrame {
    size_t slot;
    const DispatchFrame* previous;
};

thread_local const DispatchFrame* current_dispatch = nullptr;

[[maybe_unused]] bool dispatching(size_t slot) noexcept {
    for (auto* frame = current_dispatch; frame != nullptr; frame = frame->previous) {
        if (frame->slot == slot) return true;
    }
    return false;
}

bool publish_callback(Slot& slot, puredart::HookCallback callback) noexcept {
    auto* value = new (std::nothrow) puredart::HookCallback(std::move(callback));
    if (value == nullptr) return false;
    slot.callback.reset(value);
    slot.published_callback.store(value, std::memory_order_release);
    return true;
}

void clear_callback(Slot& slot) noexcept {
    // A dispatcher and the clearing thread must agree on who arrived
    // first, even when they are observing different atomics.
    slot.published_callback.store(nullptr);
    while (slot.dispatchers.load() != 0) {
        std::this_thread::yield();
    }
    slot.callback.reset();
}

}  // namespace

extern "C" {
__attribute__((visibility("hidden"))) uintptr_t puredart_hook_originals[kHookSlots]{};

#if defined(__ANDROID__) && defined(__aarch64__)
#define PUREDART_HOOK_SLOT(number) void puredart_hook_proxy_##number();
#include "hook_slots.inc"
#undef PUREDART_HOOK_SLOT
#endif
}

namespace puredart {

namespace detail {

void dispatch_hook(size_t slot, HookContext& context) noexcept {
    if (slot >= kHookSlots) return;
    Slot& state = slots[slot];
    state.dispatchers.fetch_add(1);
    HookCallback* callback = state.published_callback.load();
    if (callback == nullptr) {
        state.dispatchers.fetch_sub(1, std::memory_order_release);
        return;
    }
    const DispatchFrame frame{slot, current_dispatch};
    current_dispatch = &frame;
    try {
        (*callback)(context);
    } catch (...) {
#if defined(__ANDROID__)
        __android_log_print(ANDROID_LOG_ERROR, "Puredart",
                            "exception escaped hook callback %zu", slot);
#endif
    }
    current_dispatch = frame.previous;
    state.dispatchers.fetch_sub(1, std::memory_order_release);
}

}  // namespace detail

extern "C" __attribute__((visibility("hidden"))) void
puredart_dispatch_hook(size_t slot, HookContext* context) noexcept {
    if (context != nullptr) detail::dispatch_hook(slot, *context);
}

static bool hook_impl(uintptr_t address, HookCallback callback, void** original,
                      bool return_site) noexcept {
#if defined(__ANDROID__) && defined(__aarch64__)
    if (original) *original = nullptr;
    if (address == 0 || !callback || !install()) return false;
    static void* const proxies[kHookSlots] = {
#define PUREDART_HOOK_SLOT(number) reinterpret_cast<void*>(&puredart_hook_proxy_##number),
#include "hook_slots.inc"
#undef PUREDART_HOOK_SLOT
    };

    std::lock_guard lock(slots_mutex);
    for (const auto& existing : slots) {
        if (existing.address == address) return false;
    }
    size_t slot = kHookSlots;
    for (size_t i = 0; i < kHookSlots; ++i) {
        if (!slots[i].callback) {
            slot = i;
            break;
        }
    }
    if (slot == kHookSlots) return false;
    if (!publish_callback(slots[slot], std::move(callback))) return false;
    std::vector<purenative::Handle> handles;
    bool redirected = false;
    try {
        redirected = purenative::redirect_all(
            {{address, reinterpret_cast<uintptr_t>(proxies[slot]),
              return_site ? nullptr : &puredart_hook_originals[slot], true, 15,
              return_site ? purenative::kRet : 0}}, &handles);
    } catch (...) {
        // Vector preparation can fail before entering the noexcept engine.
    }
    if (!redirected) {
        clear_callback(slots[slot]);
        puredart_hook_originals[slot] = 0;
        return false;
    }
    slots[slot].address = address;
    slots[slot].handle = handles.front();
    active_slots.fetch_add(1, std::memory_order_release);
    if (original != nullptr) *original = reinterpret_cast<void*>(puredart_hook_originals[slot]);
    return true;
#else
    (void)address;
    (void)callback;
    if (original != nullptr) *original = nullptr;
    return false;
#endif
}

bool hook(uintptr_t address, HookCallback callback, void** original) noexcept {
    return hook_impl(address, std::move(callback), original, false);
}

struct PostHookAccess {
    static void invoke(const PostHookCallback& callback, HookContext& registers) {
        // Restore the original caller directly even if the callback throws.
        registers.return_overridden = 1;
        PostHookContext context;
        context.result_ = registers.x[0];
        context.heap_ = registers.heap_register();
        std::memcpy(context.fp_, registers.q[0], sizeof(context.fp_));
        callback(context);
        registers.x[0] = context.result_;
        std::memcpy(registers.q[0], context.fp_, sizeof(context.fp_));
    }
};

bool hook_return(uintptr_t return_site, PostHookCallback callback) noexcept {
    if (!callback) return false;
    try {
        return hook_impl(return_site, [callback = std::move(callback)](HookContext& registers) {
            PostHookAccess::invoke(callback, registers);
        }, nullptr, true);
    } catch (...) {
        return false;
    }
}

bool unhook(uintptr_t address) noexcept {
#if defined(__ANDROID__) && defined(__aarch64__)
    if (address == 0) return false;
    std::lock_guard lock(slots_mutex);
    size_t slot = kHookSlots;
    for (size_t i = 0; i < kHookSlots; ++i) {
        if (slots[i].address == address && slots[i].handle.id != 0) {
            slot = i;
            break;
        }
    }
    if (slot == kHookSlots || dispatching(slot)) return false;
    if (!purenative::remove(slots[slot].handle)) return false;

    clear_callback(slots[slot]);
    slots[slot].address = 0;
    slots[slot].handle = {};
    puredart_hook_originals[slot] = 0;
    active_slots.fetch_sub(1, std::memory_order_release);
    return true;
#else
    (void)address;
    return false;
#endif
}

size_t hook_capacity() noexcept { return kHookSlots; }
size_t hook_count() noexcept { return active_slots.load(std::memory_order_acquire); }

#if defined(PUREDART_TESTING)
namespace detail {

bool publish_hook_callback_for_testing(size_t slot, HookCallback callback) noexcept {
    if (slot >= kHookSlots || !callback) return false;
    std::lock_guard lock(slots_mutex);
    if (slots[slot].callback) return false;
    return publish_callback(slots[slot], std::move(callback));
}

void clear_hook_callback_for_testing(size_t slot) noexcept {
    if (slot >= kHookSlots) return;
    if (dispatching(slot)) return;
    std::lock_guard lock(slots_mutex);
    clear_callback(slots[slot]);
}

}  // namespace detail
#endif

}  // namespace puredart
