#include <puredart/hook.h>
#include <puredart/managed.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

using puredart::managed::Handle;
using puredart::managed::RootedBody;
using puredart::managed::RootedInvocation;

namespace {

struct Observation {
    bool skip;
    int entered = 0;
    int returned = 0;
    const RootedInvocation* scope = nullptr;
};

void before(puredart::HookContext& ctx) {
    const auto* scope = RootedInvocation::current();
    if (!scope) return;
    auto& observation = *static_cast<Observation*>(scope->state());
    if (observation.scope && observation.scope != scope) std::abort();
    observation.scope = scope;
    ++observation.entered;
    if (observation.skip) ctx.set_return(0);
}

void post(puredart::PostHookContext&) {
    const auto* scope = RootedInvocation::current();
    if (!scope) return;
    auto& observation = *static_cast<Observation*>(scope->state());
    if (observation.scope != scope) std::abort();
    ++observation.returned;
}

bool install(int64_t start, int64_t end, const puredart::PostHookCallback& after,
             puredart::HookCallback entry = {}) {
    if (start < 0 || end <= start || start % 4 || end % 4) return false;
    FILE* maps = std::fopen("/proc/self/maps", "r");
    if (!maps) return false;
    uintptr_t first = 0, last = 0;
    char line[1024];
    while (std::fgets(line, sizeof(line), maps)) {
        if (!std::strstr(line, "/rooted_hook_test.aot")) continue;
        unsigned long begin = 0, limit = 0, offset = 0;
        char permissions[8]{};
        if (std::sscanf(line, "%lx-%lx %7s %lx", &begin, &limit, permissions, &offset) != 4 ||
            permissions[2] != 'x' || static_cast<uint64_t>(start) < offset ||
            static_cast<uint64_t>(end) > offset + limit - begin) {
            continue;
        }
        first = begin + start - offset;
        last = begin + end - offset;
        break;
    }
    std::fclose(maps);
    if (!first || (entry && !puredart::hook(first, entry))) return false;
    int sites = 0;
    for (uintptr_t pc = first; pc < last; pc += 4) {
        if (*reinterpret_cast<const uint32_t*>(pc) != 0xd65f03c0) continue;
        if (!puredart::hook_return(pc, after)) return false;
        ++sites;
    }
    return sites > 0;
}

}  // namespace

extern "C" Handle run_rooted_hook_test(RootedBody body, Handle root, int32_t entered,
                                       int32_t returned, bool skip) {
    Observation observation{skip};
    const auto* parent = RootedInvocation::current();
    Handle result = RootedInvocation::run(body, root, &observation);
    if (observation.entered != entered || observation.returned != returned ||
        RootedInvocation::current() != parent) {
        std::fprintf(stderr, "entry %d/%d return %d/%d parent restored %d\n",
                     observation.entered, entered, observation.returned, returned,
                     RootedInvocation::current() == parent);
        std::abort();
    }
    return result;
}

// Each pair describes a function range in the matching rooted_hook_test.aot.
extern "C" bool install_rooted_hook_test(int64_t start, int64_t end,
                                         int64_t fp_start, int64_t fp_end,
                                         int64_t tagged_start, int64_t tagged_end) {
    return install(start, end, post, before) &&
        install(fp_start, fp_end, [](puredart::PostHookContext& ctx) {
            if (ctx.fp_result<double>() == 6.5) ctx.set_fp_result(10.25);
        }) &&
        install(tagged_start, tagged_end, [](puredart::PostHookContext& ctx) {
            if (ctx.result() & 1) ctx.set_result(19u << 1);  // Tagged Smi 19.
        });
}
