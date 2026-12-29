#include <algorithm>
#include <limits>
#include <stdexcept>

#include "purehermes/purehermes.h"
namespace purehermes {
#include "profiles.inc"
std::vector<RuntimeProfile> supported_profiles() { return builtin_profiles(); }
InstallResult HookPlan::install(HermesModule module) noexcept {
    try {
        for (const auto& profile : builtin_profiles())
            if (profile.build_id == module.build_id) return install(module, profile);
        return {InstallState::unsupported, "no verified profile for this VM build ID"};
    } catch (...) {
        return {InstallState::rejected, "profile lookup failed"};
    }
}

struct HookPlan::Impl {
    Bundle bundle;
    struct Hook {
        uint32_t id;
        std::function<void(ReturnContext&)> callback;
        ReturnOptions options;
    };
    std::vector<Hook> hooks;
    struct BeforeHook {
        uint32_t id;
        std::function<void(BeforeContext&)> callback;
    };
    std::vector<BeforeHook> before_hooks;
    std::function<void(PropertyContext&)> property_hook;
    std::optional<Bundle> probe;
    size_t probe_return{};
    std::vector<std::pair<uint32_t, std::string>> strings;
    bool sealed = false;
    explicit Impl(Bundle b) : bundle(std::move(b)) {}
};
HookPlan::HookPlan(Bundle b) : impl_(std::make_shared<Impl>(std::move(b))) {}
HookPlan& HookPlan::on_return(FunctionSelector s, std::function<void(ReturnContext&)> fn) {
    return on_return(s, std::move(fn), {});
}
HookPlan& HookPlan::on_return(FunctionSelector s, std::function<void(ReturnContext&)> fn,
                              ReturnOptions options) {
    if (impl_->sealed) throw std::logic_error("plan already installed");
    const auto& f = impl_->bundle.function(s.id);
    if (f.kind != 0)
        throw std::invalid_argument("only ordinary interpreted functions are supported");
    if (!fn || f.returns.empty()) throw std::invalid_argument("callback or return sites missing");
    for (auto& h : impl_->hooks)
        if (h.id == s.id) throw std::invalid_argument("duplicate function hook");
    impl_->hooks.push_back({s.id, std::move(fn), options});
    return *this;
}
HookPlan& HookPlan::map_literal(StringSelector s, std::string text) {
    if (impl_->sealed) throw std::logic_error("plan already installed");
    if (s.id >= impl_->bundle.strings().size()) throw std::out_of_range("string ID");
    if (impl_->bundle.is_identifier(s.id))
        throw std::invalid_argument("identifier mappings require an earlier VM load hook");
    for (unsigned char c : impl_->bundle.strings()[s.id])
        if (c >= 128) throw std::invalid_argument("original literal must be ASCII");
    for (unsigned char c : text)
        if (c >= 128) throw std::invalid_argument("replacement must be ASCII");
    for (auto& v : impl_->strings)
        if (v.first == s.id) throw std::invalid_argument("duplicate string mapping");
    impl_->strings.emplace_back(s.id, std::move(text));
    return *this;
}
HookPlan& HookPlan::before(FunctionSelector s, std::function<void(BeforeContext&)> fn) {
    if (impl_->sealed) throw std::logic_error("plan already installed");
    const auto& function = impl_->bundle.function(s.id);
    if (!fn || s.id == 0 || function.kind != 0 || function.generator ||
        function.returns.empty())
        throw std::invalid_argument("before hook requires an ordinary function with a Ret");
    for (const auto& ins : function.instructions) {
        if (ins.name == "SwitchImm" ||
            ((!ins.name.empty() && ins.name[0] == 'J') && !ins.operands.empty() &&
             int64_t(ins.offset) + ins.operands.front() == 0))
            throw std::invalid_argument("function can branch to its entry");
    }
    for (const auto& hook : impl_->before_hooks)
        if (hook.id == s.id) throw std::invalid_argument("duplicate before hook");
    impl_->before_hooks.push_back({s.id, std::move(fn)});
    return *this;
}
HookPlan& HookPlan::watch_properties(std::function<void(PropertyContext&)> fn) {
    if (impl_->sealed) throw std::logic_error("plan already installed");
    if (!fn || impl_->property_hook) throw std::invalid_argument("invalid property hook");
    impl_->property_hook = std::move(fn);
    return *this;
}
HookPlan& HookPlan::enable_prepared_values(Bundle probe) {
    if (impl_->sealed) throw std::logic_error("plan already installed");
    if (impl_->probe || probe.version() != impl_->bundle.version() ||
        probe.bytes() == impl_->bundle.bytes() || probe.functions().size() != 2)
        throw std::invalid_argument("prepared values require a separate, matching HBC probe");
    const auto& function = probe.function("purehermesRootProbe");
    const auto& instructions = function.instructions;
    if (function.id != 1 || function.kind != 0 || instructions.size() != 2 ||
        instructions[0].name != "LoadParam" ||
        instructions[0].operands != std::vector<int64_t>{0, 1} ||
        instructions[1].name != "Ret" || instructions[1].operands != std::vector<int64_t>{0})
        throw std::invalid_argument("invalid prepared value probe instructions");
    impl_->probe_return = size_t(function.offset) + instructions[1].offset;
    impl_->probe.emplace(std::move(probe));
    return *this;
}
#ifndef PUREHERMES_ANDROID_RUNTIME
InstallResult HookPlan::install(HermesModule, const RuntimeProfile&) noexcept {
    return {InstallState::unsupported, "runtime hooks require Android ARM64"};
}
std::shared_ptr<const detail::PreparedRoot> HookPlan::prepare_root(
    const void*, ValueKind, const std::function<void()>&) const {
    throw std::runtime_error("prepared values require Android ARM64");
}
const Bundle& HookPlan::preparation_probe() const {
    throw std::runtime_error("prepared values require Android ARM64");
}
#endif
}  // namespace purehermes
#ifdef PUREHERMES_ANDROID_RUNTIME
#include <dlfcn.h>
#include <elf.h>
#include <purenative/hook.h>
#include <sys/mman.h>
#include <unistd.h>

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <unordered_map>
namespace purehermes {
struct detail::PreparedRoot {
    const uint64_t* value;
    const void* plan;
    uintptr_t runtime;
    std::thread::id thread;
};
namespace {
struct AsciiRef {
    const char* data;
    size_t size;
};
// A nontrivial one-pointer return uses the same AAPCS64 x8 sret lowering as
// the VM factory's unique_ptr<CodeBlock>. A trivial struct would use x0 instead.
struct Owner {
    void* pointer{};
    ~Owner() {}
};
thread_local const std::string* replacement = nullptr;
thread_local bool in_callback = false;
struct ReplacementScope {
    const std::string* previous = replacement;
    ReplacementScope() { replacement = nullptr; }
    ~ReplacementScope() { replacement = previous; }
};
bool mapped(uintptr_t p, size_t n, int* protection = nullptr) {
    p &= 0x00ffffffffffffffULL;  // Android tagged malloc pointers (TBI).
    FILE* f = fopen("/proc/self/maps", "re");
    if (!f) return false;
    char line[1024], perms[8];
    unsigned long long lo, hi;
    bool found = false;
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) == 3 && p >= lo && p <= hi &&
            n <= hi - p && perms[0] == 'r') {
            if (protection)
                *protection = PROT_READ | (perms[1] == 'w' ? PROT_WRITE : 0) |
                              (perms[2] == 'x' ? PROT_EXEC : 0);
            found = true;
            break;
        }
    fclose(f);
    return found;
}
bool supported_arguments(const RuntimeProfile::ArgumentLayout& layout) {
    return layout.count_offset <= -8 && layout.count_offset >= -256 &&
        layout.count_offset % 8 == 0 && layout.this_offset >= -256 &&
        layout.this_offset < layout.count_offset && layout.this_offset % 8 == 0;
}
std::optional<PrimitiveValue> primitive_value(uint64_t bits) {
    // HV64 layouts for the checked Android ARM64 interpreter shapes.
    switch (bits) {
        case 0xfffa000000000000ULL: return Undefined{};
        case 0xfffa800000000000ULL: return Null{};
        case 0xfffb000000000000ULL: return false;
        case 0xfffb000000000001ULL: return true;
        case 0xfffb400000000000ULL: return true;
        default: break;
    }
    if (bits >= 0xfff9000000000000ULL) return std::nullopt;
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
ValueKind value_kind(uint64_t bits, const std::optional<PrimitiveValue>& primitive) noexcept {
    if (primitive) {
        if (std::holds_alternative<double>(*primitive)) return ValueKind::number;
        if (std::holds_alternative<bool>(*primitive)) return ValueKind::boolean;
        if (std::holds_alternative<Null>(*primitive)) return ValueKind::null;
        return ValueKind::undefined;
    }
    if (bits >> 48 == 0xfffd) return ValueKind::string;
    if (bits >> 48 == 0xffff) return ValueKind::object;
    return ValueKind::other;
}
uint64_t primitive_bits(const PrimitiveValue& value, uint32_t hbc_version) noexcept {
    if (std::holds_alternative<Undefined>(value)) return 0xfffa000000000000ULL;
    if (std::holds_alternative<Null>(value)) return 0xfffa800000000000ULL;
    if (auto b = std::get_if<bool>(&value)) {
        // The supported 96/97 VMs use bit zero. 98/99 use bit 46.
        const uint64_t truth = hbc_version <= 97 ? 1 : (uint64_t{1} << 46);
        return 0xfffb000000000000ULL | (*b ? truth : 0);
    }
    double number = std::get<double>(value);
    if (std::isnan(number)) number = std::numeric_limits<double>::quiet_NaN();
    uint64_t bits;
    memcpy(&bits, &number, sizeof(bits));
    return bits;
}
std::optional<uint64_t> replacement_bits(const detail::ResultReplacement& replacement,
                                         uintptr_t frame,
                                         const RuntimeProfile& profile) noexcept {
    if (const auto* primitive = std::get_if<PrimitiveValue>(&replacement))
        return primitive_bits(*primitive, profile.hbc_version);
    const auto source = std::get_if<detail::FrameSource>(&replacement);
    if (!source) return std::nullopt;
    const auto* receiver = reinterpret_cast<const uint64_t*>(
        frame + profile.arguments.this_offset);
    // The context checked this slot against the captured frame. Read it only
    // at commit, while the VM still roots any referenced string or object.
    const uint64_t bits = source->argument ? *(receiver - *source->argument - 1) : *receiver;
    const auto tag = bits >> 48;
    if (tag == 0xfff9 || tag == 0xfffc) return std::nullopt;  // Empty/invalid, native.
    return bits;
}
uint32_t hash(AsciiRef s) {
    uint32_t h = 0;
    for (size_t i = 0; i < s.size; ++i) {
        h += uint8_t(s.data[i]);
        h += h << 10;
        h ^= h >> 6;
    }
    return h;
}
void substitute(AsciiRef& s, uint32_t& h) {
    if (replacement) {
        s = {replacement->data(), replacement->size()};
        h = hash(s);
    }
}
}  // namespace
HermesModule module_at(uintptr_t base) {
    if (!mapped(base, sizeof(Elf64_Ehdr))) throw std::runtime_error("unmapped ELF header");
    const auto* e = reinterpret_cast<const Elf64_Ehdr*>(base);
    if (memcmp(e->e_ident, ELFMAG, SELFMAG) != 0 || e->e_machine != EM_AARCH64 ||
        e->e_phentsize != sizeof(Elf64_Phdr))
        throw std::runtime_error("not an ARM64 ELF");
    if (!mapped(base + e->e_phoff, size_t(e->e_phnum) * sizeof(Elf64_Phdr)))
        throw std::runtime_error("unmapped ELF program headers");
    const auto* ph = reinterpret_cast<const Elf64_Phdr*>(base + e->e_phoff);
    for (size_t i = 0; i < e->e_phnum; ++i)
        if (ph[i].p_type == PT_NOTE && mapped(base + ph[i].p_vaddr, ph[i].p_memsz)) {
            size_t p = 0;
            const auto* data = reinterpret_cast<const uint8_t*>(base + ph[i].p_vaddr);
            while (p + 12 <= ph[i].p_memsz) {
                Elf64_Nhdr n;
                memcpy(&n, data + p, 12);
                p += 12;
                const size_t names = (size_t(n.n_namesz) + 3) & ~size_t(3),
                             desc = (size_t(n.n_descsz) + 3) & ~size_t(3);
                if (names > ph[i].p_memsz - p || desc > ph[i].p_memsz - p - names) break;
                if (n.n_type == NT_GNU_BUILD_ID && n.n_namesz == 4 && !memcmp(data + p, "GNU", 4)) {
                    static const char hex[] = "0123456789abcdef";
                    std::string id;
                    for (size_t j = 0; j < n.n_descsz; ++j) {
                        auto c = data[p + names + j];
                        id += hex[c >> 4];
                        id += hex[c & 15];
                    }
                    return {base, id};
                }
                p += names + desc;
            }
        }
    throw std::runtime_error("ELF GNU build ID missing");
}
extern "C" {
void ph_ret_0();
void ph_ret_1();
void ph_ret_2();
void ph_ret_3();
void ph_ret_4();
void ph_ret_5();
void ph_ret_6();
void ph_ret_7();
}
struct RuntimeAccess {
    struct Binding {
        void* module;
        void* codeblock;
        uintptr_t ip;
        size_t hook;
    };
    struct ExecutionBinding {
        void* module;
        void* codeblock;
        uintptr_t start;
        const Function* function;
        const HookPlan::Impl::BeforeHook* before;
    };
    struct Slot {
        std::shared_ptr<HookPlan::Impl> plan;
        RuntimeProfile profile;
        uintptr_t base{}, factory{}, symbol{}, destructor{}, lazy{}, handle{};
        std::vector<Binding> bindings;
        std::unordered_map<uintptr_t, ExecutionBinding> execution;
        std::multimap<std::pair<uintptr_t, uintptr_t>, ExecutionBinding> execution_by_ip;
        std::unordered_map<void*, uintptr_t> modules;
        std::array<uintptr_t, 256> handlers{};
        std::vector<bool> distinct_bodies;
    };
    struct RootProbe {
        const HookPlan::Impl* plan;
        const void* managed_value;
        ValueKind kind;
        const uint64_t* value{};
        uintptr_t runtime{};
    };
    static RootProbe*& active_probe() noexcept {
        static thread_local RootProbe* probe = nullptr;
        return probe;
    }
    static bool capture_probe(Slot& s, const uint64_t* regs, uintptr_t ip,
                              uintptr_t frame) noexcept {
        auto* probe = active_probe();
        if (!probe || probe->plan != s.plan.get() || ip < s.plan->probe_return) return false;
        const auto base = ip - s.plan->probe_return;
        const auto& bytes = s.plan->probe->bytes();
        if (!mapped(base, bytes.size()) ||
            memcmp(reinterpret_cast<const void*>(base), bytes.data(), bytes.size()))
            return false;

        // The stock JSI ManagedValue has a vptr, a refcount, then the pinned HV64 slot.
        // Verify both ownership and the actual live slot against the probe Ret.
        constexpr size_t value_offset = 16;
        const auto address = reinterpret_cast<uintptr_t>(probe->managed_value);
        if (!mapped(address, value_offset + sizeof(uint64_t))) return true;
        const void* vtable = nullptr;
        memcpy(&vtable, probe->managed_value, sizeof(vtable));
        Dl_info owner{};
        if (!dladdr(vtable, &owner) || reinterpret_cast<uintptr_t>(owner.dli_fbase) != s.base)
            return true;
        const auto* slot = reinterpret_cast<const uint64_t*>(address + value_offset);
        uint64_t rooted;
        memcpy(&rooted, slot, sizeof(rooted));
        uint64_t returned;
        memcpy(&returned, reinterpret_cast<const void*>(frame), sizeof(returned));
        if (rooted == returned && value_kind(rooted, std::nullopt) == probe->kind) {
            probe->value = slot;
            probe->runtime = regs[s.profile.dispatch.runtime_register];
        }
        return true;
    }
    static std::optional<uint64_t> resolve_replacement(
        const detail::ResultReplacement& replacement, const Slot& s,
        const uint64_t* regs, uintptr_t frame) noexcept {
        const auto* token = std::get_if<PreparedValue>(&replacement);
        if (!token) return replacement_bits(replacement, frame, s.profile);
        const auto root = token->root_.lock();
        if (!root || root->plan != s.plan.get() || root->thread != std::this_thread::get_id() ||
            root->runtime != regs[s.profile.dispatch.runtime_register])
            return std::nullopt;
        uint64_t bits;
        memcpy(&bits, root->value, sizeof(bits));
        return bits;
    }
    static std::array<Slot, 8>& slots() {
        static auto* a = new std::array<Slot, 8>;
        return *a;
    }
    static std::mutex& mutex() {
        static auto* m = new std::mutex;
        return *m;
    }
    static uintptr_t module_runtime(const Slot& s, const void* module) noexcept {
        return *reinterpret_cast<const uintptr_t*>(
            reinterpret_cast<uintptr_t>(module) + s.profile.module_runtime_offset);
    }
    static void bind(size_t index, void* module, void* cb, const uint8_t* bc,
                     uint32_t id) noexcept {
        try {
            auto& s = slots()[index];
            if (id >= s.plan->bundle.functions().size() || !bc || !cb) return;
            bool wanted = (id == 0 && !s.plan->strings.empty());
            bool has_return_hook = false;
            for (const auto& hook : s.plan->hooks) has_return_hook |= hook.id == id;
            wanted |= has_return_hook;
            const HookPlan::Impl::BeforeHook* before = nullptr;
            for (const auto& hook : s.plan->before_hooks)
                if (hook.id == id) before = &hook;
            const bool wants_execution = before || bool(s.plan->property_hook) ||
                (has_return_hook && !s.profile.function_codeblock_offset);
            const bool execution = wants_execution &&
                (s.distinct_bodies.empty() || s.distinct_bodies[id]);
            wanted = wanted || execution;
            if (!wanted) return;
            const auto& f = s.plan->bundle.function(id);
            const auto& bytes = s.plan->bundle.bytes();
            uintptr_t base = reinterpret_cast<uintptr_t>(bc) - f.offset;
            std::lock_guard<std::mutex> lock(mutex());
            const auto binding = s.modules.find(module);
            if (binding == s.modules.end()) {
                // Compare the entire immutable buffer once per matching RuntimeModule.
                if (!mapped(base, bytes.size()) ||
                    memcmp(reinterpret_cast<void*>(base), bytes.data(), bytes.size()))
                    return;
                s.modules.emplace(module, base);
            } else if (binding->second != base) {
                return;
            }
            if (execution) {
                ExecutionBinding entry{module, cb, reinterpret_cast<uintptr_t>(bc), &f, before};
                if (s.distinct_bodies.empty())
                    s.execution.emplace(reinterpret_cast<uintptr_t>(cb), entry);
                else
                    s.execution_by_ip.emplace(
                        std::make_pair(module_runtime(s, module), entry.start), entry);
            }
            for (size_t h = 0; h < s.plan->hooks.size(); ++h)
                if (s.plan->hooks[h].id == id)
                    for (auto offset : f.returns)
                        s.bindings.push_back(
                            {module, cb, reinterpret_cast<uintptr_t>(bc) + offset, h});
        } catch (...) {
        }  // Never unwind through the VM's exception-disabled code.
    }
    template <size_t I>
    static void* factory_raw(void* module, uintptr_t header, const uint8_t* bc, uint32_t id) {
        auto f = reinterpret_cast<void* (*)(void*, uintptr_t, const uint8_t*, uint32_t)>(
            slots()[I].factory);
        void* cb = f(module, header, bc, id);
        bind(I, module, cb, bc, id);
        return cb;
    }
    template <size_t I>
    static Owner factory_owner(void* module, uintptr_t header, const uint8_t* bc, uint32_t id) {
        auto f = reinterpret_cast<Owner (*)(void*, uintptr_t, const uint8_t*, uint32_t)>(
            slots()[I].factory);
        Owner cb = f(module, header, bc, id);
        bind(I, module, cb.pointer, bc, id);
        return cb;
    }
    template <size_t I>
    static uint32_t symbol(void* module, uint32_t id, const void* entry, uint64_t opt_hash) {
        ReplacementScope scope;
        auto& s = slots()[I];
        {
            std::lock_guard<std::mutex> lock(mutex());
            if (s.modules.find(module) != s.modules.end())
                for (const auto& v : s.plan->strings)
                    if (v.first == id) replacement = &v.second;
        }
        auto f = reinterpret_cast<uint32_t (*)(void*, uint32_t, const void*, uint64_t)>(s.symbol);
        return f(module, id, entry, opt_hash);
    }
    template <size_t I>
    static uintptr_t handle(void* self, void* rt, AsciiRef str, uint32_t h) {
        substitute(str, h);
        return reinterpret_cast<uintptr_t (*)(void*, void*, AsciiRef, uint32_t)>(slots()[I].handle)(
            self, rt, str, h);
    }
    template <size_t I>
    static uint32_t lazy_new(void* self, void* rt, AsciiRef str, uint32_t h) {
        substitute(str, h);
        return reinterpret_cast<uint32_t (*)(void*, void*, AsciiRef, uint32_t)>(slots()[I].lazy)(
            self, rt, str, h);
    }
    template <size_t I>
    static uint32_t lazy_old(void* self, AsciiRef str, uint32_t h) {
        substitute(str, h);
        return reinterpret_cast<uint32_t (*)(void*, AsciiRef, uint32_t)>(slots()[I].lazy)(self, str,
                                                                                          h);
    }
    template <size_t I>
    static void destroy(void* module) {
        auto& s = slots()[I];
        {
            std::lock_guard<std::mutex> lock(mutex());
            s.bindings.erase(std::remove_if(s.bindings.begin(), s.bindings.end(),
                                            [&](auto& b) { return b.module == module; }),
                             s.bindings.end());
            for (auto it = s.execution.begin(); it != s.execution.end();) {
                if (it->second.module == module) it = s.execution.erase(it);
                else ++it;
            }
            for (auto it = s.execution_by_ip.begin(); it != s.execution_by_ip.end();) {
                if (it->second.module == module) it = s.execution_by_ip.erase(it);
                else ++it;
            }
            if (s.profile.dispatch.opcode_count) {
                auto& pending = pending_properties();
                pending.erase(std::remove_if(pending.begin(), pending.end(), [&](const auto& op) {
                    return op.slot == &s && op.module == module &&
                        s.execution_by_ip.count({op.runtime, op.entry_ip}) == 0;
                }), pending.end());
            }
            s.modules.erase(module);
        }
        reinterpret_cast<void (*)(void*)>(s.destructor)(module);
    }
    static void snapshot_arguments(ReturnContext& context, uintptr_t frame,
                                   const RuntimeProfile::ArgumentLayout& layout) {
        const auto this_distance = static_cast<uintptr_t>(-layout.this_offset);
        if (frame < this_distance) return;
        const auto count_address = frame - static_cast<uintptr_t>(-layout.count_offset);
        if (!mapped(count_address, sizeof(uint32_t))) return;
        uint32_t count;
        memcpy(&count, reinterpret_cast<const void*>(count_address), sizeof(count));
        const auto this_address = frame - this_distance;
        const auto bytes = size_t(count) * sizeof(uint64_t);
        if (this_address < bytes || !mapped(this_address - bytes, bytes + sizeof(uint64_t)))
            return;
        const auto copy_value = [](uintptr_t address) {
            uint64_t bits;
            memcpy(&bits, reinterpret_cast<const void*>(address), sizeof(bits));
            return primitive_value(bits);
        };
        context.arguments_.reserve(count);
        context.this_ = copy_value(this_address);
        for (size_t i = 1; i <= count; ++i)
            context.arguments_.push_back(copy_value(this_address - i * sizeof(uint64_t)));
        context.argument_count_ = count;
    }
    static uintptr_t codeblock(const Slot& s, void* module, uintptr_t frame) noexcept {
        auto closure = *reinterpret_cast<const uint64_t*>(frame + s.profile.closure_offset);
        if ((closure >> 48) != 0xffff) return closure;
        auto cb = *reinterpret_cast<const uintptr_t*>(
            (closure & 0x0000ffffffffffffULL) + s.profile.function_codeblock_offset);
        if (s.profile.pointer_key_offset) {
            auto runtime = *reinterpret_cast<const uintptr_t*>(
                reinterpret_cast<uintptr_t>(module) + s.profile.module_runtime_offset);
            cb ^= *reinterpret_cast<const uintptr_t*>(runtime + s.profile.pointer_key_offset);
        }
        return cb;
    }
    struct PendingProperty {
        const Slot* slot;
        uintptr_t runtime, frame, entry_ip, next_ip;
        uint32_t body_size;
        void* module;
        void* codeblock;
        uint64_t* value;
        std::optional<uint64_t> restore;
        PropertyContext context;
    };
    static std::vector<PendingProperty>& pending_properties() {
        static thread_local std::vector<PendingProperty> pending;
        return pending;
    }
    static void notify_property(const Slot& s, PropertyContext& context) {
        in_callback = true;
        try {
            s.plan->property_hook(context);
        } catch (...) {
            context.replacement_.reset();
        }
        in_callback = false;
    }
    static uintptr_t dispatch_extended(Slot& s, uint64_t* regs, uintptr_t ip, uintptr_t frame) {
        const auto runtime = regs[s.profile.dispatch.runtime_register];
        const bool match_by_ip = !s.distinct_bodies.empty();
        auto& pending = pending_properties();
        for (auto it = pending.begin(); it != pending.end();) {
            if (it->slot != &s || it->runtime != runtime || frame > it->frame) {
                ++it;
                continue;
            }
            const auto operation = *it;
            it = pending.erase(it);
            if (frame != operation.frame || ip <= operation.entry_ip ||
                ip - operation.entry_ip >= operation.body_size ||
                (!match_by_ip && codeblock(s, operation.module, frame) !=
                    reinterpret_cast<uintptr_t>(operation.codeblock)))
                continue;
            if (operation.restore) {
                // A pending write only holds an original primitive, never a heap reference.
                *operation.value = *operation.restore;
            } else if (ip == operation.next_ip) {
                auto context = operation.context;
                context.value_ = primitive_value(*operation.value);
                notify_property(s, context);
                if (context.replacement_)
                    *operation.value = primitive_bits(*context.replacement_, s.profile.hbc_version);
            }
        }

        std::unique_lock<std::mutex> lock(mutex());
        ExecutionBinding b;
        if (match_by_ip) {
            // The legacy interpreter may store a protected CodeBlock pointer.
            // The factory gives us the bytecode address without reading it.
            auto after = s.execution_by_ip.upper_bound({runtime, ip});
            if (after == s.execution_by_ip.begin()) return 0;
            const auto& entry = *std::prev(after);
            if (entry.first.first != runtime) return 0;
            b = entry.second;
        } else {
            const auto binding = s.execution.find(codeblock(s, nullptr, frame));
            if (binding == s.execution.end()) return 0;
            b = binding->second;
        }
        lock.unlock();
        const auto& f = *b.function;
        if (ip < b.start || ip - b.start >= f.size) return 0;
        const auto offset = uint32_t(ip - b.start);
        auto* locals = reinterpret_cast<uint64_t*>(frame);
        if (b.before && offset == 0 &&
            *reinterpret_cast<const uint64_t*>(frame + s.profile.dispatch.new_target_offset) ==
                primitive_bits(Undefined{}, s.profile.hbc_version)) {
            ReturnContext snapshot;
            snapshot_arguments(snapshot, frame, s.profile.arguments);
            if (snapshot.argument_count_) {
                BeforeContext context;
                context.arguments_ = std::move(snapshot.arguments_);
                context.changes_.resize(context.arguments_.size());
                context.this_ = snapshot.this_;
                in_callback = true;
                try {
                    b.before->callback(context);
                } catch (...) {
                    in_callback = false;
                    return 0;
                }
                in_callback = false;
                if (context.skip_) {
                    const auto result = resolve_replacement(*context.skip_, s, regs, frame);
                    // Use a real Ret in the same CodeBlock so the VM owns the unwind.
                    const auto ret = b.start + f.returns.front();
                    auto reg = *reinterpret_cast<const uint8_t*>(ret + 1);
                    if (result && reg < f.registers) {
                        locals[reg] = *result;
                        regs[s.profile.ip_register] = ret;
                        return s.base + s.profile.ret_handler_rva;
                    }
                }
                auto* arguments = reinterpret_cast<uint64_t*>(frame + s.profile.arguments.this_offset);
                for (size_t i = 0; i < context.changes_.size(); ++i)
                    if (context.changes_[i])
                        *(arguments - i - 1) =
                            primitive_bits(*context.changes_[i], s.profile.hbc_version);
            }
        }
        if (!s.plan->property_hook) return 0;
        const auto ins = std::lower_bound(f.instructions.begin(), f.instructions.end(), offset,
            [](const auto& instruction, uint32_t target) { return instruction.offset < target; });
        if (ins == f.instructions.end() || ins->offset != offset) return 0;
        const auto& name = ins->name;
        const bool named_read = name.compare(0, 7, "GetById") == 0 ||
            name.compare(0, 10, "TryGetById") == 0;
        const bool named_write = name.compare(0, 7, "PutById") == 0 ||
            name.compare(0, 10, "TryPutById") == 0;
        const bool literal_index = name == "GetByIndex";
        const bool read = named_read || literal_index || name == "GetByVal" ||
            name == "GetByValWithReceiver";
        const bool write = named_write || name == "PutByVal" ||
            name == "PutByValLoose" || name == "PutByValStrict" ||
            name == "PutByValWithReceiver";
        if (!read && !write) return 0;
        const auto next = ins + 1;
        if (next == f.instructions.end() || next->name == "Catch") return 0;
        const auto& op = ins->operands;
        const bool named = named_read || named_write;
        const auto value_index = size_t(op[read ? 0 : named ? 1 : 2]);
        if (value_index >= f.registers) return 0;
        PropertyContext context;
        context.operation_ = read ? PropertyContext::Operation::read : PropertyContext::Operation::write;
        context.function_ = f.id;
        context.offset_ = offset;
        if (named) {
            context.string_id_ = uint32_t(op.back());
        } else if (literal_index) {
            context.key_ = double(op[2]);
        } else {
            const auto key_index = size_t(op[read ? 2 : 1]);
            if (key_index >= f.registers) return 0;
            context.key_ = primitive_value(locals[key_index]);
        }
        auto* value = locals + value_index;
        PendingProperty operation{&s, runtime, frame, b.start, b.start + next->offset, f.size, b.module,
                                  b.codeblock, value, std::nullopt, context};
        if (read) {
            pending.push_back(operation);
        } else {
            const auto original = *value;
            context.value_ = primitive_value(original);
            // The input register can also be the receiver or key. Preserve those operands.
            context.replaceable_ = context.value_ && value_index != size_t(op[0]) &&
                (named || value_index != size_t(op[1])) &&
                (name != "PutByValWithReceiver" || value_index != size_t(op[3]));
            notify_property(s, context);
            if (context.replacement_) {
                operation.restore = original;
                pending.push_back(operation);
                *value = primitive_bits(*context.replacement_, s.profile.hbc_version);
            }
        }
        return 0;
    }
    static uintptr_t dispatch(uint64_t* regs, size_t index) noexcept {
        auto& s = slots()[index];
        const uintptr_t ip = regs[s.profile.ip_register], frame = regs[s.profile.frame_register];
        const auto ret = s.base + s.profile.ret_handler_rva;
        const auto handler = s.profile.dispatch.opcode_count ?
            s.handlers[*reinterpret_cast<const uint8_t*>(ip)] : ret;
        if (in_callback) return handler;
        try {
            if (handler == ret && capture_probe(s, regs, ip, frame)) return handler;
            if (s.profile.dispatch.opcode_count)
                if (auto target = dispatch_extended(s, regs, ip, frame)) return target;
            if (handler != ret) return handler;
            std::unique_lock<std::mutex> lock(mutex());
            for (const auto& b : s.bindings)
                if (b.ip == ip) {
                    // A shared instruction buffer does not imply shared function identity.
                    if (s.profile.function_codeblock_offset) {
                        if (codeblock(s, b.module, frame) !=
                            reinterpret_cast<uintptr_t>(b.codeblock)) continue;
                    } else if (module_runtime(s, b.module) !=
                               regs[s.profile.dispatch.runtime_register]) {
                        continue;
                    }
                    auto* value = reinterpret_cast<uint64_t*>(
                        frame + size_t(*reinterpret_cast<const uint8_t*>(ip + 1)) * 8);
                    const auto& hook = s.plan->hooks[b.hook];
                    if (!hook.options.all_values && *value >= 0xfff9000000000000ULL) continue;
                    ReturnContext context;
                    context.result_ = primitive_value(*value);
                    context.kind_ = value_kind(*value, context.result_);
                    lock.unlock();
                    if (hook.options.capture_arguments)
                        snapshot_arguments(context, frame, s.profile.arguments);
                    const auto* callback = &hook.callback;
                    in_callback = true;
                    try {
                        (*callback)(context);
                    } catch (...) {
                        context.replacement_.reset();
                    }
                    in_callback = false;
                    if (context.replacement_)
                        if (auto result =
                                resolve_replacement(*context.replacement_, s, regs, frame))
                            *value = *result;
                    break;
                }
        } catch (...) {
            in_callback = false;
        }
        return handler;
    }
    template <size_t... I>
    static auto factories(bool owner, std::index_sequence<I...>) {
        return std::array<uintptr_t, sizeof...(I)>{
            (owner ? reinterpret_cast<uintptr_t>(&factory_owner<I>)
                   : reinterpret_cast<uintptr_t>(&factory_raw<I>))...};
    }
    template <size_t... I>
    static auto symbols(std::index_sequence<I...>) {
        return std::array<uintptr_t, sizeof...(I)>{reinterpret_cast<uintptr_t>(&symbol<I>)...};
    }
    template <size_t... I>
    static auto destructors(std::index_sequence<I...>) {
        return std::array<uintptr_t, sizeof...(I)>{reinterpret_cast<uintptr_t>(&destroy<I>)...};
    }
    template <size_t... I>
    static auto handles(std::index_sequence<I...>) {
        return std::array<uintptr_t, sizeof...(I)>{reinterpret_cast<uintptr_t>(&handle<I>)...};
    }
    template <size_t... I>
    static auto lazies(bool rt, std::index_sequence<I...>) {
        return std::array<uintptr_t, sizeof...(I)>{
            (rt ? reinterpret_cast<uintptr_t>(&lazy_new<I>)
                : reinterpret_cast<uintptr_t>(&lazy_old<I>))...};
    }
};
extern "C" __attribute__((visibility("hidden"))) uintptr_t ph_dispatch(uint64_t* regs,
                                                                       size_t index) noexcept {
    return RuntimeAccess::dispatch(regs, index);
}
const Bundle& HookPlan::preparation_probe() const {
    if (!impl_->sealed || !impl_->probe)
        throw std::logic_error("install a plan with a prepared value probe first");
    if (in_callback || RuntimeAccess::active_probe())
        throw std::logic_error("prepare values outside Hermes hook callbacks");
    return *impl_->probe;
}
std::shared_ptr<const detail::PreparedRoot> HookPlan::prepare_root(
    const void* managed_value, ValueKind kind, const std::function<void()>& invoke) const {
    preparation_probe();
    auto& current = RuntimeAccess::active_probe();
    if (!managed_value) throw std::invalid_argument("prepared value has no JSI root");
    RuntimeAccess::RootProbe probe{impl_.get(), managed_value, kind};
    struct ProbeScope {
        RuntimeAccess::RootProbe*& current;
        ~ProbeScope() { current = nullptr; }
    } scope{current};
    current = &probe;
    invoke();
    if (!probe.value || !probe.runtime)
        throw std::runtime_error("prepared value probe could not verify the stock VM root");
    return std::make_shared<detail::PreparedRoot>(
        detail::PreparedRoot{probe.value, impl_.get(), probe.runtime, std::this_thread::get_id()});
}
InstallResult HookPlan::install(HermesModule module, const RuntimeProfile& p) noexcept {
    try {
        if (impl_->sealed) return {InstallState::rejected, "plan already installed"};
        if (p.hbc_version != impl_->bundle.version() || p.ip_register > 30 ||
            p.frame_register > 30 || p.build_id.empty() ||
            module_at(module.base).build_id != p.build_id || module.build_id != p.build_id)
            return {InstallState::rejected, "VM build ID, ABI or HBC mismatch"};
        const bool binding_only = !p.function_codeblock_offset;
        const bool extended = !impl_->before_hooks.empty() || bool(impl_->property_hook) || impl_->probe ||
            (binding_only && !impl_->hooks.empty());
        if (!extended && impl_->hooks.empty() && impl_->strings.empty())
            return {InstallState::rejected, "empty hook plan"};
        if (extended &&
            (!p.dispatch.opcode_count || p.dispatch.opcode_count > 256 ||
             p.dispatch.runtime_register > 30 || p.dispatch.runtime_register == 8 ||
             p.dispatch.runtime_register == p.ip_register ||
             p.dispatch.runtime_register == p.frame_register ||
             p.ip_register == 8 || p.frame_register == 8 ||
             p.dispatch.new_target_offset >= 0 ||
             p.dispatch.new_target_offset < -256 || p.dispatch.new_target_offset % 8 ||
             !p.dispatch.fingerprint || !supported_arguments(p.arguments)))
            return {InstallState::unsupported, "profile lacks a verified interpreter dispatch layout"};
        if (binding_only && (!p.module_runtime_offset || !impl_->strings.empty()))
            return {InstallState::unsupported, "binding-only profile lacks literal mapping"};
        for (const auto& hook : impl_->hooks)
            if (hook.options.capture_arguments && !supported_arguments(p.arguments))
                return {InstallState::rejected, "profile lacks a verified argument layout"};
        std::lock_guard<std::mutex> lock(RuntimeAccess::mutex());
        auto& slots = RuntimeAccess::slots();
        size_t i = 0;
        for (; i < slots.size(); ++i) {
            if (slots[i].base == module.base) return {InstallState::rejected, "VM already hooked"};
            if (!slots[i].plan) break;
        }
        if (i == slots.size()) return {InstallState::rejected, "VM hook capacity exhausted"};
        const std::array<std::pair<uintptr_t, uint32_t>, 5> entries = {
            {{p.factory_rva, p.factory_instruction},
             {p.map_string_rva, p.map_instruction},
             {p.destructor_rva, p.destructor_instruction},
             {p.lazy_string_rva, p.lazy_instruction},
             {p.symbol_handle_rva, p.symbol_handle_instruction}}};
        for (size_t entry = 0; entry < entries.size(); ++entry) {
            if (binding_only && (entry == 1 || entry >= 3)) continue;
            const auto e = entries[entry];
            if (!e.first || !mapped(module.base + e.first, 4) ||
                *reinterpret_cast<const uint32_t*>(module.base + e.first) != e.second)
                return {InstallState::rejected, "entry instruction mismatch"};
        }
        auto& s = slots[i];
        auto sequence = std::make_index_sequence<8>{};
        std::array<uintptr_t, 8> stubs = {
            reinterpret_cast<uintptr_t>(&ph_ret_0), reinterpret_cast<uintptr_t>(&ph_ret_1),
            reinterpret_cast<uintptr_t>(&ph_ret_2), reinterpret_cast<uintptr_t>(&ph_ret_3),
            reinterpret_cast<uintptr_t>(&ph_ret_4), reinterpret_cast<uintptr_t>(&ph_ret_5),
            reinterpret_cast<uintptr_t>(&ph_ret_6), reinterpret_cast<uintptr_t>(&ph_ret_7)};
        uint8_t opcode =
            impl_->bundle.bytes()
                [impl_->bundle.function(impl_->hooks.empty() ? 0 : impl_->hooks.front().id).offset];
        // Locate Ret by semantic name in the decoded bundle, never a fixed number.
        bool found = false;
        for (const auto& f : impl_->bundle.functions())
            for (const auto& ins : f.instructions)
                if (ins.name == "Ret") {
                    opcode = ins.opcode;
                    found = true;
                    break;
                }
        if (!found) {
            return {InstallState::rejected, "Ret opcode absent"};
        }
        auto* slot =
            reinterpret_cast<uintptr_t*>(module.base + p.dispatch_table_rva + size_t(opcode) * 8);
        int protection = 0;
        if (!mapped(reinterpret_cast<uintptr_t>(slot), 8, &protection) ||
            *slot != module.base + p.ret_handler_rva) {
            return {InstallState::rejected, "dispatch table mismatch"};
        }
        const long system_page_size = sysconf(_SC_PAGESIZE);
        if (system_page_size <= 0 || (system_page_size & (system_page_size - 1)))
            return {InstallState::rejected, "invalid system page size"};
        const size_t page_size = size_t(system_page_size);
        // Finish every allocation before reserving a slot or changing page permissions.
        // From publication through permission restoration, only noexcept operations run.
        RuntimeAccess::Slot prepared;
        prepared.plan = impl_;
        prepared.profile = p;
        prepared.base = module.base;
        if (extended && (binding_only || p.pointer_key_offset)) {
            const auto& functions = impl_->bundle.functions();
            auto& distinct = prepared.distinct_bodies;
            distinct.assign(functions.size(), true);
            std::vector<const Function*> sorted;
            sorted.reserve(functions.size());
            for (const auto& function : functions) sorted.push_back(&function);
            std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) {
                return a->offset < b->offset;
            });
            const Function* furthest = nullptr;
            size_t end = 0;
            for (const auto* function : sorted) {
                if (function->offset < end) {
                    distinct[function->id] = false;
                    distinct[furthest->id] = false;
                }
                const size_t last = size_t(function->offset) + function->size;
                if (last > end) {
                    end = last;
                    furthest = function;
                }
            }
            for (const auto& hook : impl_->before_hooks)
                if (!distinct[hook.id])
                    return {InstallState::unsupported, "legacy before target shares its bytecode"};
            if (binding_only)
                for (const auto& hook : impl_->hooks)
                    if (!distinct[hook.id])
                        return {InstallState::unsupported, "legacy return target shares its bytecode"};
        }
        struct Page {
            uintptr_t address;
            int protection;
        };
        std::vector<Page> pages;
        auto* table = reinterpret_cast<uintptr_t*>(module.base + p.dispatch_table_rva);
        size_t first = opcode, end = size_t(opcode) + 1;
        if (extended) {
            first = 0;
            end = p.dispatch.opcode_count;
            if (opcode >= end)
                return {InstallState::rejected, "Ret is outside the verified dispatch table"};
        } else {
            prepared.profile.dispatch = {};
        }
        uint64_t fingerprint = 14695981039346656037ULL;
        for (size_t op = first; op < end; ++op) {
            int permissions = 0;
            auto address = reinterpret_cast<uintptr_t>(table + op);
            if (!mapped(address, 8, &permissions))
                return {InstallState::rejected, "unmapped dispatch table"};
            auto page = address & ~(page_size - 1);
            if (pages.empty() || pages.back().address != page)
                pages.push_back({page, permissions});
            if (extended) {
                const auto handler = table[op];
                int text_permissions = 0;
                if (handler < module.base || handler % 4 ||
                    !mapped(handler, 4, &text_permissions) || !(text_permissions & PROT_EXEC))
                    return {InstallState::rejected, "unmapped dispatch target"};
                prepared.handlers[op] = handler;
                fingerprint = (fingerprint ^ (handler - module.base)) * 1099511628211ULL;
                fingerprint = (fingerprint ^ *reinterpret_cast<const uint32_t*>(handler)) *
                    1099511628211ULL;
            }
        }
        if (extended && fingerprint != p.dispatch.fingerprint)
            return {InstallState::rejected, "dispatch fingerprint mismatch"};
        std::vector<purenative::Handle> handles;
        std::vector<purenative::Redirect> redirects = {
            {module.base + p.factory_rva, RuntimeAccess::factories(p.factory_sret, sequence)[i],
             &s.factory},
            {module.base + p.destructor_rva, RuntimeAccess::destructors(sequence)[i],
             &s.destructor}};
        if (!binding_only) {
            redirects.push_back(
                {module.base + p.map_string_rva, RuntimeAccess::symbols(sequence)[i], &s.symbol});
            redirects.push_back({module.base + p.lazy_string_rva,
                RuntimeAccess::lazies(p.lazy_has_runtime, sequence)[i], &s.lazy});
            redirects.push_back(
                {module.base + p.symbol_handle_rva, RuntimeAccess::handles(sequence)[i], &s.handle});
        }
        InstallResult success{InstallState::installed, "installed; attach before bundle execution",
                              true};
        InstallResult active_error{InstallState::protection_error,
                                   "hooks active but page protection restoration failed", true};
        InstallResult failure{InstallState::rejected, "native entry installation failed"};
        InstallResult write_failure{InstallState::rejected, "dispatch page not writable"};
        static_assert(noexcept(s = std::move(prepared)));
        s = std::move(prepared);
        size_t writable = 0;
        for (const auto& page : pages) {
            if (mprotect(reinterpret_cast<void*>(page.address), page_size,
                         page.protection | PROT_WRITE)) break;
            ++writable;
        }
        const bool pages_ready = writable == pages.size();
        bool ok = pages_ready && purenative::redirect_all(redirects, &handles);
        if (ok) {
            impl_->sealed = true;
            for (size_t op = first; op < end; ++op)
                __atomic_store_n(table + op, stubs[i], __ATOMIC_RELEASE);
        }
        bool restored = true;
        while (writable) {
            const auto& page = pages[--writable];
            if (mprotect(reinterpret_cast<void*>(page.address), page_size, page.protection))
                restored = false;
        }
        if (!ok) {
            s = {};
            if (!pages_ready && restored) return write_failure;
            if (!restored) failure.state = InstallState::protection_error;
            return failure;
        }
        return restored ? std::move(success) : std::move(active_error);
    } catch (const std::exception& e) {
        return {InstallState::rejected, e.what()};
    }
}
}  // namespace purehermes
#else
namespace purehermes {
HermesModule module_at(uintptr_t) { throw std::runtime_error("requires Android ARM64"); }
}  // namespace purehermes
#endif
