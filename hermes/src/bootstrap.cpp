#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "purehermes/purehermes.h"

#if defined(__ANDROID__) && defined(__aarch64__)
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

namespace purehermes {
namespace {
using DlopenLoader = void* (*)(const char*, int, const void*);
using DlopenExtLoader = void* (*)(const char*, int, const void*, const void*);

struct State {
    std::atomic<ModuleLoadCallback> callback{nullptr};
    std::atomic<bool> installed{false};
    std::atomic<bool> notified{false};
    DlopenLoader dlopen_loader{};
    DlopenExtLoader dlopen_ext_loader{};
    std::mutex mutex;
};
State& state() {
    static auto* s = new State;
    return *s;
}

bool hermes_name(const char* path) {
    if (!path) return false;
    const char* base = std::strrchr(path, '/');
    base = base ? base + 1 : path;
    return std::strcmp(base, "libhermesvm.so") == 0 ||
           std::strcmp(base, "libhermes.so") == 0;
}

struct BaseSearch {
    uintptr_t base{};
    bool found{};
};
int find_hermes_cb(struct dl_phdr_info* info, size_t, void* data) {
    auto* out = static_cast<BaseSearch*>(data);
    if (hermes_name(info->dlpi_name)) {
        out->base = info->dlpi_addr;
        out->found = true;
        return 1;
    }
    return 0;
}
uintptr_t find_hermes_base() {
    BaseSearch out;
    dl_iterate_phdr(find_hermes_cb, &out);
    return out.found ? out.base : 0;
}

void notify_if_loaded() {
    auto& s = state();
    if (s.notified.load(std::memory_order_acquire)) return;
    thread_local bool inside = false;
    if (inside) return;
    const uintptr_t base = find_hermes_base();
    if (!base) return;
    bool expected = false;
    if (!s.notified.compare_exchange_strong(expected, true)) return;
    const auto callback = s.callback.load(std::memory_order_acquire);
    if (!callback) return;
    inside = true;
    try {
        callback(base);
    } catch (...) {
    }
    inside = false;
}

void* hook_dlopen(const char* name, int flags, const void* caller) {
    auto& s = state();
    const auto original = s.dlopen_loader;
    void* handle = original ? original(name, flags, caller) : nullptr;
    if (handle) notify_if_loaded();
    return handle;
}

void* hook_dlopen_ext(const char* name, int flags, const void* extinfo, const void* caller) {
    auto& s = state();
    const auto original = s.dlopen_ext_loader;
    void* handle = original ? original(name, flags, extinfo, caller) : nullptr;
    if (handle) notify_if_loaded();
    return handle;
}

uintptr_t memory_base(uintptr_t address) {
    address &= 0x00ffffffffffffffULL;
    FILE* f = std::fopen("/proc/self/maps", "re");
    if (!f) return 0;
    char line[512], perms[8];
    unsigned long long lo, hi;
    uintptr_t base = 0;
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) == 3 && address >= lo &&
            address < hi) {
            base = uintptr_t(lo);
            break;
        }
    }
    std::fclose(f);
    return base;
}

int memory_protection(uintptr_t address) {
    address &= 0x00ffffffffffffffULL;
    FILE* f = std::fopen("/proc/self/maps", "re");
    if (!f) return -1;
    char line[512], perms[8];
    unsigned long long lo, hi;
    int protection = -1;
    while (std::fgets(line, sizeof(line), f)) {
        if (std::sscanf(line, "%llx-%llx %7s", &lo, &hi, perms) == 3 && address >= lo &&
            address < hi) {
            protection = (perms[0] == 'r' ? PROT_READ : 0) |
                         (perms[1] == 'w' ? PROT_WRITE : 0) |
                         (perms[2] == 'x' ? PROT_EXEC : 0);
            break;
        }
    }
    std::fclose(f);
    return protection;
}

bool patch_pointer(uintptr_t slot_address, uintptr_t replacement,
                   uintptr_t* original) {
    uintptr_t* slot = reinterpret_cast<uintptr_t*>(slot_address);
    const uintptr_t previous = *slot;
    if (!previous) return false;
    const uintptr_t page = memory_base(slot_address);
    const long page_size = sysconf(_SC_PAGESIZE);
    if (!page || page_size <= 0) return false;
    const int protection = memory_protection(slot_address);
    if (protection < 0 || (protection & PROT_READ) == 0) return false;
    if (mprotect(reinterpret_cast<void*>(page), size_t(page_size),
                 protection | PROT_WRITE) != 0)
        return false;
    *slot = replacement;
    const bool restored =
        mprotect(reinterpret_cast<void*>(page), size_t(page_size), protection) == 0;
    if (original) *original = previous;
    return restored;
}

struct DylibSearch {
    uintptr_t base{};
    bool found{};
};
int find_libdl_cb(struct dl_phdr_info* info, size_t, void* data) {
    const char* path = info->dlpi_name;
    const char* base = path ? std::strrchr(path, '/') : nullptr;
    base = base ? base + 1 : path;
    if (base && std::strcmp(base, "libdl.so") == 0) {
        auto* out = static_cast<DylibSearch*>(data);
        out->base = info->dlpi_addr;
        out->found = true;
        return 1;
    }
    return 0;
}

bool install_dlopen_hooks() {
    DylibSearch search;
    dl_iterate_phdr(find_libdl_cb, &search);
    if (!search.found || !search.base) return false;
    const auto* eh = reinterpret_cast<const Elf64_Ehdr*>(search.base);
    if (std::memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
        eh->e_ident[EI_CLASS] != ELFCLASS64)
        return false;
    const auto* ph = reinterpret_cast<const Elf64_Phdr*>(search.base + eh->e_phoff);
    uintptr_t dynamic = 0;
    for (int i = 0; i < eh->e_phnum; ++i)
        if (ph[i].p_type == PT_DYNAMIC) {
            dynamic = search.base + ph[i].p_vaddr;
            break;
        }
    if (!dynamic) return false;
    uintptr_t strtab = 0, symtab = 0, rela = 0;
    size_t rela_size = 0, syment = sizeof(Elf64_Sym), relaent = sizeof(Elf64_Rela);
    for (const auto* d = reinterpret_cast<const Elf64_Dyn*>(dynamic); d->d_tag != DT_NULL;
         ++d) {
        const auto adjust = [&](uintptr_t value) {
            return value >= search.base ? value : search.base + value;
        };
        switch (d->d_tag) {
            case DT_STRTAB: strtab = adjust(d->d_un.d_ptr); break;
            case DT_SYMTAB: symtab = adjust(d->d_un.d_ptr); break;
            case DT_JMPREL: rela = adjust(d->d_un.d_ptr); break;
            case DT_PLTRELSZ: rela_size = d->d_un.d_val; break;
            case DT_SYMENT: syment = d->d_un.d_val; break;
            case DT_RELAENT: relaent = d->d_un.d_val; break;
            default: break;
        }
    }
    if (!strtab || !symtab || !rela || !rela_size || !syment || !relaent) return false;
    auto& s = state();
    uintptr_t dlopen_slot = 0, lookup_dlopen_slot = 0;
    uintptr_t dlopen_ext_slot = 0, lookup_dlopen_ext_slot = 0;
    const size_t count = rela_size / relaent;
    for (size_t i = 0; i < count; ++i) {
        const auto* entry = reinterpret_cast<const Elf64_Rela*>(rela + i * relaent);
        if (ELF64_R_TYPE(entry->r_info) != R_AARCH64_JUMP_SLOT) continue;
        const size_t symbol_index = ELF64_R_SYM(entry->r_info);
        const auto* symbol =
            reinterpret_cast<const Elf64_Sym*>(symtab + symbol_index * syment);
        const char* name = reinterpret_cast<const char*>(strtab + symbol->st_name);
        if (std::strcmp(name, "__loader_dlopen") == 0)
            lookup_dlopen_slot = search.base + entry->r_offset;
        else if (std::strcmp(name, "__loader_android_dlopen_ext") == 0)
            lookup_dlopen_ext_slot = search.base + entry->r_offset;
    }
    if (lookup_dlopen_slot &&
        patch_pointer(lookup_dlopen_slot, reinterpret_cast<uintptr_t>(&hook_dlopen),
                      &dlopen_slot))
        s.dlopen_loader = reinterpret_cast<DlopenLoader>(dlopen_slot);
    if (lookup_dlopen_ext_slot &&
        patch_pointer(lookup_dlopen_ext_slot, reinterpret_cast<uintptr_t>(&hook_dlopen_ext),
                      &dlopen_ext_slot))
        s.dlopen_ext_loader = reinterpret_cast<DlopenExtLoader>(dlopen_ext_slot);
    return s.dlopen_loader || s.dlopen_ext_loader;
}
}  // namespace

bool bootstrap(ModuleLoadCallback callback) noexcept {
    if (!callback) return false;
    try {
        auto& s = state();
        std::lock_guard<std::mutex> lock(s.mutex);
        if (s.installed.load(std::memory_order_acquire)) return false;
        const uintptr_t loaded = find_hermes_base();
        s.callback.store(callback, std::memory_order_release);
        if (loaded) {
            bool expected = false;
            if (s.notified.compare_exchange_strong(expected, true)) callback(loaded);
            s.installed.store(true, std::memory_order_release);
            return true;
        }
        if (!install_dlopen_hooks()) {
            s.callback.store(nullptr, std::memory_order_release);
            return false;
        }
        s.installed.store(true, std::memory_order_release);
        return true;
    } catch (...) {
        return false;
    }
}
}  // namespace purehermes
#else
namespace purehermes {
bool bootstrap(ModuleLoadCallback) noexcept { return false; }
}  // namespace purehermes
#endif
