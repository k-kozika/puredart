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

// The fixture runs from rooted_hook_test.aot. Pass the file offsets obtained
// from the DWARF range for rootedHookTarget in its matching debug file.
extern "C" bool install_rooted_hook_test(int64_t start, int64_t end) {
    FILE* maps = std::fopen("/proc/self/maps", "r");
    if (!maps) return false;
    uintptr_t first = 0, last = 0;
    char line[1024];
    while (std::fgets(line, sizeof(line), maps)) {
        if (!std::strstr(line, "/rooted_hook_test.aot")) continue;
        unsigned long begin = 0, limit = 0, offset = 0;
        char permissions[8]{};
        if (std::sscanf(line, "%lx-%lx %7s %lx", &begin, &limit, permissions, &offset) != 4 ||
            permissions[2] != 'x' || start < 0 || end <= start ||
            static_cast<uint64_t>(start) < offset || static_cast<uint64_t>(end) > offset + limit - begin) {
            continue;
        }
        first = begin + start - offset;
        last = begin + end - offset;
        break;
    }
    std::fclose(maps);
    if (!first || !puredart::hook(first, before)) return false;
    int sites = 0;
    for (uintptr_t pc = first; pc < last; pc += 4) {
        if (*reinterpret_cast<const uint32_t*>(pc) != 0xd65f03c0) continue;
        if (!puredart::hook_return(pc, post)) return false;
        ++sites;
    }
    return sites > 0;
}
