// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/got.h"

#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstring>

#include "core/log.h"

namespace tvr {
namespace {

struct Search {
    uintptr_t base;
    const ElfW(Phdr) * phdr;
    int phnum;
    bool found;
};

int each_lib(dl_phdr_info* info, size_t, void* data) {
    auto* s = static_cast<Search*>(data);
    if (info->dlpi_addr == s->base) {
        s->phdr = info->dlpi_phdr;
        s->phnum = info->dlpi_phnum;
        s->found = true;
        return 1;
    }
    return 0;
}

// The protection the loader left a slot's page with: read-only inside PT_GNU_RELRO, else its PT_LOAD's own.
int page_protection(const Search& s, uintptr_t base, uintptr_t slot) {
    int prot = PROT_READ | PROT_WRITE;
    for (int i = 0; i < s.phnum; i++) {
        const ElfW(Phdr)& p = s.phdr[i];
        const uintptr_t lo = base + p.p_vaddr;
        if (slot < lo || slot >= lo + p.p_memsz) {
            continue;
        }
        if (p.p_type == PT_GNU_RELRO) {
            return PROT_READ;
        }
        if (p.p_type == PT_LOAD) {
            prot = ((p.p_flags & PF_R) ? PROT_READ : 0) | ((p.p_flags & PF_W) ? PROT_WRITE : 0) |
                   ((p.p_flags & PF_X) ? PROT_EXEC : 0);
        }
    }
    return prot;
}

bool write_slot(uintptr_t slot, void* value, int restore) {
    const long page = sysconf(_SC_PAGESIZE);
    const uintptr_t start = slot & ~static_cast<uintptr_t>(page - 1);
    const size_t span = (slot + sizeof(void*) - start + static_cast<size_t>(page) - 1) & ~static_cast<size_t>(page - 1);
    if ((restore & PROT_WRITE) == 0 &&
        mprotect(reinterpret_cast<void*>(start), span, restore | PROT_WRITE) != 0) {
        return false;
    }
    *reinterpret_cast<void**>(slot) = value;
    if ((restore & PROT_WRITE) == 0) {
        mprotect(reinterpret_cast<void*>(start), span, restore);
    }
    return true;
}

}  // namespace

bool find_loaded(const void* address, LoadedLib& out) {
    Dl_info info{};
    if (dladdr(address, &info) == 0 || info.dli_fbase == nullptr) {
        return false;
    }
    out.base = reinterpret_cast<uintptr_t>(info.dli_fbase);
    out.path = info.dli_fname;
    return true;
}

int patch_import(const LoadedLib& lib, const char* symbol, void* replacement, void** original) {
    if (original != nullptr) {
        *original = nullptr;
    }
    Search s{lib.base, nullptr, 0, false};
    dl_iterate_phdr(each_lib, &s);
    if (!s.found) {
        LOGE("got: the library at %p is not loaded", reinterpret_cast<void*>(lib.base));
        return 0;
    }
    const ElfW(Dyn)* dyn = nullptr;
    for (int i = 0; i < s.phnum; i++) {
        if (s.phdr[i].p_type == PT_DYNAMIC) {
            dyn = reinterpret_cast<const ElfW(Dyn)*>(lib.base + s.phdr[i].p_vaddr);
        }
    }
    if (dyn == nullptr) {
        return 0;
    }
    const auto addr = [&](ElfW(Addr) v) -> uintptr_t { return v < lib.base ? lib.base + v : v; };
    const ElfW(Sym)* symtab = nullptr;
    const char* strtab = nullptr;
    const ElfW(Rela)* jmprel = nullptr;
    size_t jmprel_size = 0;
    const ElfW(Rela)* rela = nullptr;
    size_t rela_size = 0;
    for (const ElfW(Dyn)* d = dyn; d->d_tag != DT_NULL; d++) {
        switch (d->d_tag) {
            case DT_SYMTAB: symtab = reinterpret_cast<const ElfW(Sym)*>(addr(d->d_un.d_ptr)); break;
            case DT_STRTAB: strtab = reinterpret_cast<const char*>(addr(d->d_un.d_ptr)); break;
            case DT_JMPREL: jmprel = reinterpret_cast<const ElfW(Rela)*>(addr(d->d_un.d_ptr)); break;
            case DT_PLTRELSZ: jmprel_size = d->d_un.d_val; break;
            case DT_RELA: rela = reinterpret_cast<const ElfW(Rela)*>(addr(d->d_un.d_ptr)); break;
            case DT_RELASZ: rela_size = d->d_un.d_val; break;
            default: break;
        }
    }
    if (symtab == nullptr || strtab == nullptr) {
        return 0;
    }
    int changed = 0;
    const auto scan = [&](const ElfW(Rela)* table, size_t bytes) {
        if (table == nullptr) {
            return;
        }
        for (size_t i = 0; i < bytes / sizeof(ElfW(Rela)); i++) {
            const uint32_t type = ELF64_R_TYPE(table[i].r_info);
            const uint32_t index = ELF64_R_SYM(table[i].r_info);
            if (index == 0 || (type != R_AARCH64_JUMP_SLOT && type != R_AARCH64_GLOB_DAT && type != R_AARCH64_ABS64)) {
                continue;
            }
            if (std::strcmp(strtab + symtab[index].st_name, symbol) != 0) {
                continue;
            }
            const uintptr_t slot = lib.base + table[i].r_offset;
            void* held = *reinterpret_cast<void**>(slot);
            if (held == replacement) {
                continue;
            }
            if (original != nullptr && *original == nullptr) {
                *original = held;
            }
            if (write_slot(slot, replacement, page_protection(s, lib.base, slot))) {
                changed++;
            } else {
                LOGE("got: could not write the slot of %s", symbol);
            }
        }
    };
    scan(jmprel, jmprel_size);
    scan(rela, rela_size);
    return changed;
}

}  // namespace tvr
