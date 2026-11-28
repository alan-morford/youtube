#include "elf_loader.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <memory>

namespace {

constexpr size_t kPage = 4096;
uintptr_t PageDown(uintptr_t v) { return v & ~(kPage - 1); }
uintptr_t PageUp(uintptr_t v) { return (v + kPage - 1) & ~(kPage - 1); }

int ProtFromFlags(uint32_t f) {
  return ((f & PF_R) ? PROT_READ : 0) | ((f & PF_W) ? PROT_WRITE : 0) | ((f & PF_X) ? PROT_EXEC : 0);
}

bool PreadFull(int fd, void* buf, size_t n, off_t off) {
  uint8_t* p = static_cast<uint8_t*>(buf);
  while (n) {
    ssize_t r = pread(fd, p, n, off);
    if (r < 0 && errno == EINTR) continue;
    if (r <= 0) return false;
    p += r;
    n -= r;
    off += r;
  }
  return true;
}

uint32_t GnuHash(const char* s) {
  uint32_t h = 5381;
  for (; *s; s++) h = h * 33 + static_cast<uint8_t>(*s);
  return h;
}

}  // namespace

void* ElfLookup(const LoadedElf& elf, const char* name) {
  const uint32_t* gh = elf.gnu_hash;
  if (!gh) return nullptr;
  uint32_t nbuckets = gh[0], symoffset = gh[1], bloom_size = gh[2];
  const uint32_t* bloom = gh + 4;  // 32-bit ELF: bloom words are 32-bit
  const uint32_t* buckets = bloom + bloom_size;
  const uint32_t* chain = buckets + nbuckets;
  uint32_t h = GnuHash(name);
  uint32_t idx = buckets[h % nbuckets];
  if (idx < symoffset) return nullptr;
  auto* syms = static_cast<const Elf32_Sym*>(elf.symtab);
  for (;; idx++) {
    uint32_t h2 = chain[idx - symoffset];
    if ((h | 1) == (h2 | 1)) {
      const Elf32_Sym& s = syms[idx];
      if (s.st_shndx != SHN_UNDEF && strcmp(elf.strtab + s.st_name, name) == 0)
        return elf.base + s.st_value;
    }
    if (h2 & 1) break;
  }
  return nullptr;
}

bool ElfLoad(const char* path, const SymbolResolver& resolve, LoadedElf* out, std::string* error) {
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) { *error = std::string("open: ") + strerror(errno); return false; }
  std::unique_ptr<int, void (*)(int*)> closer(&fd, [](int* f) { close(*f); });

  Elf32_Ehdr eh;
  if (!PreadFull(fd, &eh, sizeof eh, 0)) { *error = "short read (ELF header)"; return false; }
  if (memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0 || eh.e_ident[EI_CLASS] != ELFCLASS32 ||
      eh.e_machine != EM_ARM || eh.e_type != ET_DYN) {
    *error = "not an ELF32 ARM shared object";
    return false;
  }
  std::vector<Elf32_Phdr> ph(eh.e_phnum);
  if (!PreadFull(fd, ph.data(), sizeof(Elf32_Phdr) * eh.e_phnum, eh.e_phoff)) { *error = "short read (phdrs)"; return false; }

  uintptr_t lo = UINTPTR_MAX, hi = 0;
  const Elf32_Phdr* dyn_ph = nullptr;
  for (auto& p : ph) {
    if (p.p_type == PT_LOAD) {
      lo = std::min<uintptr_t>(lo, PageDown(p.p_vaddr));
      hi = std::max<uintptr_t>(hi, PageUp(p.p_vaddr + p.p_memsz));
    } else if (p.p_type == PT_DYNAMIC) {
      dyn_ph = &p;
    } else if (p.p_type == PT_TLS) {
      *error = "PT_TLS not supported";
      return false;
    }
  }
  if (!dyn_ph || lo != 0) { *error = "unexpected layout (no PT_DYNAMIC or first LOAD not at 0)"; return false; }

  // Reserve the whole span, then make each segment RW to fill it.
  void* base = mmap(nullptr, hi, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (base == MAP_FAILED) { *error = std::string("reserve: ") + strerror(errno); return false; }
  out->base = static_cast<uint8_t*>(base);
  out->span = hi;
  for (auto& p : ph) {
    if (p.p_type != PT_LOAD) continue;
    uintptr_t s = PageDown(p.p_vaddr), e = PageUp(p.p_vaddr + p.p_memsz);
    if (mmap(out->base + s, e - s, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) ==
        MAP_FAILED) {
      *error = std::string("map segment: ") + strerror(errno);
      return false;
    }
    if (!PreadFull(fd, out->base + p.p_vaddr, p.p_filesz, p.p_offset)) { *error = "short read (segment)"; return false; }
    if (p.p_flags & PF_X) {
      out->text_begin = out->base + p.p_vaddr;
      out->text_end = out->base + p.p_vaddr + p.p_memsz;
    }
  }

  // Dynamic section.
  const Elf32_Rel *rel = nullptr, *jmprel = nullptr;
  size_t relsz = 0, jmprelsz = 0, init_array_sz = 0;
  uintptr_t init_array = 0, init_fn = 0;
  for (auto* d = reinterpret_cast<const Elf32_Dyn*>(out->base + dyn_ph->p_vaddr); d->d_tag != DT_NULL; d++) {
    uint8_t* ptr = out->base + d->d_un.d_ptr;
    switch (d->d_tag) {
      case DT_NEEDED: *error = "DT_NEEDED present: library is not self-contained"; return false;
      case DT_SYMTAB: out->symtab = ptr; break;
      case DT_STRTAB: out->strtab = reinterpret_cast<const char*>(ptr); break;
      case DT_GNU_HASH: out->gnu_hash = reinterpret_cast<const uint32_t*>(ptr); break;
      case DT_REL: rel = reinterpret_cast<const Elf32_Rel*>(ptr); break;
      case DT_RELSZ: relsz = d->d_un.d_val; break;
      case DT_JMPREL: jmprel = reinterpret_cast<const Elf32_Rel*>(ptr); break;
      case DT_PLTRELSZ: jmprelsz = d->d_un.d_val; break;
      case DT_PLTREL:
        if (d->d_un.d_val != DT_REL) { *error = "RELA PLT relocations not supported"; return false; }
        break;
      case DT_RELA: *error = "RELA relocations not supported"; return false;
      case DT_INIT_ARRAY: init_array = d->d_un.d_ptr; break;
      case DT_INIT_ARRAYSZ: init_array_sz = d->d_un.d_val; break;
      case DT_INIT: init_fn = d->d_un.d_ptr; break;
      default: break;
    }
  }
  if (!out->symtab || !out->strtab) { *error = "missing DT_SYMTAB/DT_STRTAB"; return false; }
  auto* syms = static_cast<const Elf32_Sym*>(out->symtab);

  // Resolve each undefined symbol once.
  std::vector<std::pair<uint32_t, uintptr_t>> cache;  // sym index -> address
  auto symaddr = [&](uint32_t idx, bool* ok) -> uintptr_t {
    const Elf32_Sym& s = syms[idx];
    if (s.st_shndx != SHN_UNDEF) return reinterpret_cast<uintptr_t>(out->base) + s.st_value;
    for (auto& c : cache) if (c.first == idx) return c.second;
    const char* name = out->strtab + s.st_name;
    void* a = resolve(name);
    out->imports_total++;
    out->import_names.push_back(name);
    if (a) out->imports_resolved++;
    else *ok = false;
    cache.emplace_back(idx, reinterpret_cast<uintptr_t>(a));
    return reinterpret_cast<uintptr_t>(a);
  };

  bool all_ok = true;
  auto apply = [&](const Elf32_Rel* r, size_t bytes) -> bool {
    for (size_t i = 0; i < bytes / sizeof(Elf32_Rel); i++) {
      auto* where = reinterpret_cast<uint32_t*>(out->base + r[i].r_offset);
      uint32_t type = ELF32_R_TYPE(r[i].r_info), sym = ELF32_R_SYM(r[i].r_info);
      switch (type) {
        case R_ARM_RELATIVE: *where += reinterpret_cast<uintptr_t>(out->base); break;
        case R_ARM_ABS32: *where += symaddr(sym, &all_ok); break;
        case R_ARM_GLOB_DAT:
        case R_ARM_JUMP_SLOT: *where = symaddr(sym, &all_ok); break;
        case R_ARM_NONE: break;
        default:
          *error = "unsupported relocation type " + std::to_string(type);
          return false;
      }
    }
    return true;
  };
  if (!apply(rel, relsz) || !apply(jmprel, jmprelsz)) return false;

  // Final protections (W^X: text becomes R+X, RELRO-ish data stays RW for simplicity).
  for (auto& p : ph) {
    if (p.p_type != PT_LOAD) continue;
    uintptr_t s = PageDown(p.p_vaddr), e = PageUp(p.p_vaddr + p.p_memsz);
    if (mprotect(out->base + s, e - s, ProtFromFlags(p.p_flags)) != 0) {
      *error = std::string("mprotect: ") + strerror(errno);
      return false;
    }
  }
  if (out->text_begin) __builtin___clear_cache(reinterpret_cast<char*>(out->text_begin), reinterpret_cast<char*>(out->text_end));

  if (init_fn) out->init_array.push_back(reinterpret_cast<void (*)()>(out->base + init_fn));
  auto* ia = reinterpret_cast<uintptr_t*>(out->base + init_array);
  for (size_t i = 0; init_array && i < init_array_sz / sizeof(uintptr_t); i++)
    if (ia[i] != 0 && ia[i] != UINTPTR_MAX) out->init_array.push_back(reinterpret_cast<void (*)()>(ia[i]));
  if (!all_ok) *error = "some imports unresolved";
  return all_ok;
}

void ElfRunInitializers(const LoadedElf& elf) {
  for (auto fn : elf.init_array) fn();
}
