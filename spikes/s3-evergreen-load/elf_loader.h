// Minimal ELF32/ARM shared-object loader for Cobalt Evergreen's libcobalt.so.
//
// libcobalt.so is self-contained: no DT_NEEDED, no PT_TLS, and only four
// relocation types (RELATIVE, ABS32, GLOB_DAT, JUMP_SLOT). All 209 undefined
// symbols are Starboard APIs/constants supplied by the platform, which is us.
// So instead of the system dynamic linker we map it ourselves, the way
// Cobalt's own starboard/elf_loader (and the PS Vita port) do.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

struct LoadedElf {
  uint8_t* base = nullptr;       // load bias (vaddr 0 maps here)
  size_t span = 0;               // reserved bytes
  uint8_t* text_begin = nullptr; // executable segment, for PC -> offset mapping
  uint8_t* text_end = nullptr;
  int imports_total = 0;
  int imports_resolved = 0;      // resolved by the resolver to a non-null address
  std::vector<std::string> import_names;
  // dynamic info
  const void* symtab = nullptr;
  const char* strtab = nullptr;
  const uint32_t* gnu_hash = nullptr;
  std::vector<void (*)()> init_array;
};

// Returns the address for an undefined symbol, or nullptr if unknown.
using SymbolResolver = std::function<void*(const char* name)>;

// Maps, relocates and protects the library. Does NOT run initializers.
// On failure returns false and writes a reason to *error.
bool ElfLoad(const char* path, const SymbolResolver& resolve, LoadedElf* out, std::string* error);

// Runs DT_INIT_ARRAY (C++ static constructors).
void ElfRunInitializers(const LoadedElf& elf);

// Looks up an exported (defined) dynamic symbol via the GNU hash table.
void* ElfLookup(const LoadedElf& elf, const char* name);
