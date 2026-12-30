#include "luvr.h"

#define IMAGE_FILE_MACHINE_AMD64 0x8664

// The header at the start of the file. The field names are the ones in the
// PE/COFF specification, in snake case.
typedef struct CoffFileHeader {
  u16 machine;
  u16 number_of_sections;
  // Left 0, so that the same program always gives the same bytes.
  u32 time_date_stamp;
  u32 pointer_to_symbol_table;
  u32 number_of_symbols;
  u16 size_of_optional_header;
  u16 characteristics;
} CoffFileHeader;

static_assert(sizeof(CoffFileHeader) == 20, "unexpected CoffFileHeader size");

#define IMAGE_SCN_CNT_CODE 0x00000020
#define IMAGE_SCN_CNT_INITIALIZED_DATA 0x00000040
#define IMAGE_SCN_CNT_UNINITIALIZED_DATA 0x00000080
#define IMAGE_SCN_MEM_EXECUTE 0x20000000
#define IMAGE_SCN_MEM_READ 0x40000000
#define IMAGE_SCN_MEM_WRITE 0x80000000

// A section's header, which follows the file header. In an object,
// virtual_size and virtual_address are 0.
typedef struct CoffSectionHeader {
  char name[8];
  u32 virtual_size;
  u32 virtual_address;
  u32 size_of_raw_data;
  u32 pointer_to_raw_data;
  u32 pointer_to_relocations;
  u32 pointer_to_linenumbers;
  u16 number_of_relocations;
  u16 number_of_linenumbers;
  u32 characteristics;
} CoffSectionHeader;

static_assert(sizeof(CoffSectionHeader) == 40, "unexpected CoffSectionHeader size");

#define IMAGE_REL_AMD64_ADDR64 1
#define IMAGE_REL_AMD64_REL32 4

#define IMAGE_SYM_UNDEFINED 0
#define IMAGE_SYM_DTYPE_FUNCTION 0x20
#define IMAGE_SYM_CLASS_EXTERNAL 2
#define IMAGE_SYM_CLASS_STATIC 3

#pragma pack(push, 1)

// A relocation in a section. virtual_address is the offset in the section.
typedef struct CoffReloc {
  u32 virtual_address;
  u32 symbol_table_index;
  u16 type;
} CoffReloc;

// An entry in the symbol table. A name of up to 8 bytes is in short_name,
// padded with zeros. A longer one is in the string table, at
// long_name.offset, and long_name.zeros is 0.
typedef struct CoffSymbol {
  union {
    char short_name[8];
    struct {
      u32 zeros;
      u32 offset;
    } long_name;
  };
  u32 value;
  // 1-based, or 0 for an undefined symbol.
  i16 section_number;
  u16 type;
  u8 storage_class;
  u8 number_of_aux_symbols;
} CoffSymbol;

// The auxiliary record after a section's symbol.
typedef struct CoffAuxSection {
  u32 length;
  u16 number_of_relocations;
  u16 number_of_linenumbers;
  // Only used for COMDAT sections.
  u32 check_sum;
  u16 number;
  u8 selection;
  u8 unused[3];
} CoffAuxSection;

#pragma pack(pop)

static_assert(sizeof(CoffReloc) == 10, "unexpected CoffReloc size");
static_assert(sizeof(CoffSymbol) == 18, "unexpected CoffSymbol size");
static_assert(sizeof(CoffAuxSection) == 18, "unexpected CoffAuxSection size");

typedef struct CoffSectionInfo {
  // Padded with zeros, and has no NUL if it's 8 bytes.
  char name[8];
  u32 characteristics;
} CoffSectionInfo;

static const CoffSectionInfo coff_section_infos[COFF_NUM_SECTIONS] = {
    [COFF_TEXT] = {".text", IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ},
    [COFF_RDATA] = {".rdata", IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ},
    [COFF_DATA] = {".data",
                   IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE},
    [COFF_BSS] = {".bss",
                  IMAGE_SCN_CNT_UNINITIALIZED_DATA | IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE},
};

// Sections are numbered from 1 in the symbol table.
static i16 coff_section_number(CoffSectionId section) {
  return (i16)(section + 1);
}

static CoffSectionId coff_data_section(const IlData* data) {
  if (!data->writable) {
    return COFF_RDATA;
  }
  return data->zero ? COFF_BSS : COFF_DATA;
}

// user is the Ctx.
static void coff_name_append(void* user, const char* text, size_t len) {
  Ctx* ctx = (Ctx*)user;
  Coff* coff = &ctx->coff;
  vec_reserve(ctx, &coff->name, len);
  memcpy(coff->name.items + coff->name.num, text, len);
  coff->name.num += (u32)len;
}

// Returns the new symbol's index.
static u32 coff_symbol_add(Ctx* ctx, const CoffSymbol* symbol) {
  Coff* coff = &ctx->coff;
  u32 index = coff->symbols.num / sizeof(*symbol);
  vec_reserve(ctx, &coff->symbols, sizeof(*symbol));
  memcpy(coff->symbols.items + coff->symbols.num, symbol, sizeof(*symbol));
  coff->symbols.num += sizeof(*symbol);
  return index;
}

// The name is added to the string table if it's too long to be in the symbol.
static void coff_symbol_name_set(Ctx* ctx, CoffSymbol* symbol, const char* name, u32 len) {
  Coff* coff = &ctx->coff;
  if (len <= sizeof(symbol->short_name)) {
    memcpy(symbol->short_name, name, len);
    return;
  }
  symbol->long_name.offset = coff->strings.num;
  vec_reserve(ctx, &coff->strings, len + 1);
  memcpy(coff->strings.items + coff->strings.num, name, len);
  coff->strings.items[coff->strings.num + len] = 0;
  coff->strings.num += len + 1;
}

// Adds symbol with func's name, and sets func's index in sym_indexes.
static void coff_func_symbol_add(Ctx* ctx, CoffSymbol* symbol, SymId func) {
  Coff* coff = &ctx->coff;
  vec_clear(&coff->name);
  il_sym_name(ctx, func, coff_name_append, ctx);
  coff_symbol_name_set(ctx, symbol, coff->name.items, coff->name.num);
  coff->sym_indexes.items[func.u] = coff_symbol_add(ctx, symbol);
}

// Returns whether sym is the root module's main.
static bool sym_is_main(const Ctx* ctx, SymId sym) {
  const Sym* s = &ctx->syms.items[sym.u];
  if (s->module != NULL || s->receiver.u != SYM_NO_RECEIVER || s->parent.u != SYM_NO_PARENT) {
    return false;
  }
  const Name* name = lex_name(ctx, s->name);
  return name->len == 4 && memcmp(name->str, "main", 4) == 0;
}

// Adds an undefined symbol for func, if it doesn't have a symbol yet.
static void coff_undefined_symbol_add(Ctx* ctx, SymId func) {
  if (ctx->coff.sym_indexes.items[func.u] != 0) {
    return;
  }
  CoffSymbol symbol = {
      .section_number = IMAGE_SYM_UNDEFINED,
      .type = IMAGE_SYM_DTYPE_FUNCTION,
      .storage_class = IMAGE_SYM_CLASS_EXTERNAL,
  };
  coff_func_symbol_add(ctx, &symbol, func);
}

// Assigns each IlData an offset in its section, and fills in the sections' sizes,
// alignments, and relocation counts.
static void coff_sections_layout(Ctx* ctx) {
  const Obj* obj = &ctx->obj;
  Coff* coff = &ctx->coff;
  for (u32 i = 0; i < COFF_NUM_SECTIONS; ++i) {
    coff->sections[i].align = 1;
  }
  CoffSection* text = &coff->sections[COFF_TEXT];
  text->size = obj->text.num;
  text->align = 16;
  text->num_relocs = obj->text_relocs.num;

  vec_ensure_capacity(ctx, &coff->data_offs, ctx->data.num);
  coff->data_offs.num = ctx->data.num;
  for (u32 i = 0; i < ctx->data.num; ++i) {
    const IlData* data = &ctx->data.items[i];
    CoffSection* section = &coff->sections[coff_data_section(data)];
    u64 off = ((u64)section->size + data->align - 1) & ~((u64)data->align - 1);
    CHECK(off + data->len <= UINT32_MAX);
    coff->data_offs.items[i] = (u32)off;
    section->size = (u32)off + data->len;
    section->align = data->align > section->align ? data->align : section->align;
    section->num_relocs += data->relocs_num;
  }

  for (u32 i = 0; i < COFF_NUM_SECTIONS; ++i) {
    // The count is 16 bits. COFF has a way to write more, which isn't
    // implemented yet.
    CHECK(coff->sections[i].num_relocs <= UINT16_MAX);
  }
}

// Fills in ctx->coff with the symbol table and the string table. The sections
// have to be laid out first.
static void coff_symbols_build(Ctx* ctx) {
  const Obj* obj = &ctx->obj;
  Coff* coff = &ctx->coff;
  vec_ensure_capacity(ctx, &coff->sym_indexes, ctx->syms.num);
  coff->sym_indexes.num = ctx->syms.num;
  memset(coff->sym_indexes.items, 0, sizeof(u32) * ctx->syms.num);
  // The string table starts with its size, which is filled in at the end.
  vec_reserve(ctx, &coff->strings, sizeof(u32));
  coff->strings.num = sizeof(u32);

  for (u32 i = 0; i < COFF_NUM_SECTIONS; ++i) {
    CoffSectionId section = (CoffSectionId)i;
    CoffSymbol symbol = {
        .section_number = coff_section_number(section),
        .storage_class = IMAGE_SYM_CLASS_STATIC,
        .number_of_aux_symbols = 1,
    };
    memcpy(symbol.short_name, coff_section_infos[section].name, sizeof(symbol.short_name));
    coff_symbol_add(ctx, &symbol);
    // A section's symbol is followed by an auxiliary record, which is an entry
    // in the symbol table that holds more about the section instead of a
    // symbol. A linker only needs it for COMDAT sections, and the rest of what
    // it holds is also in the section header. It's written anyway because clang
    // and MSVC always write one, so tools may expect it.
    CoffAuxSection aux = {
        .length = coff->sections[section].size,
        .number_of_relocations = (u16)coff->sections[section].num_relocs,
    };
    static_assert(sizeof(aux) == sizeof(CoffSymbol), "aux record isn't a symbol's size");
    coff_symbol_add(ctx, (const CoffSymbol*)&aux);
  }

  const ObjFunc* main_func = NULL;
  for (u32 i = 0; i < obj->funcs.num; ++i) {
    const ObjFunc* func = &obj->funcs.items[i];
    CoffSymbol symbol = {
        .value = func->off,
        .section_number = coff_section_number(COFF_TEXT),
        .type = IMAGE_SYM_DTYPE_FUNCTION,
        .storage_class = IMAGE_SYM_CLASS_STATIC,
    };
    coff_func_symbol_add(ctx, &symbol, func->sym);
    if (sym_is_main(ctx, func->sym)) {
      main_func = func;
    }
  }

  // The runtime's C main calls the program through luv_main, so it's global.
  // An object without a main has no luv_main. It can't be linked with the
  // runtime's C main, but it can be linked with C code that has its own.
  if (main_func != NULL) {
    CoffSymbol luv_main = {
        .value = main_func->off,
        .section_number = coff_section_number(COFF_TEXT),
        .type = IMAGE_SYM_DTYPE_FUNCTION,
        .storage_class = IMAGE_SYM_CLASS_EXTERNAL,
    };
    // The name is exactly 8 bytes, so it has no NUL.
    memcpy(luv_main.short_name, "luv_main", 8);
    coff_symbol_add(ctx, &luv_main);
  }

  coff->first_data_symbol = coff->symbols.num / sizeof(CoffSymbol);
  for (u32 i = 0; i < ctx->data.num; ++i) {
    CoffSymbol symbol = {
        .value = coff->data_offs.items[i],
        .section_number = coff_section_number(coff_data_section(&ctx->data.items[i])),
        .storage_class = IMAGE_SYM_CLASS_STATIC,
    };
    // This is the data's name in IL dumps. A luv name can't start with '.'.
    char name[16];
    int len = snprintf(name, sizeof(name), ".dat%u", i);
    coff_symbol_name_set(ctx, &symbol, name, (u32)len);
    coff_symbol_add(ctx, &symbol);
  }

  // Functions that are referred to but weren't emitted.
  for (u32 i = 0; i < obj->text_relocs.num; ++i) {
    const ObjReloc* reloc = &obj->text_relocs.items[i];
    if (reloc->is_sym) {
      coff_undefined_symbol_add(ctx, reloc->sym);
    }
  }
  for (u32 i = 0; i < ctx->relocs.num; ++i) {
    const IlReloc* reloc = &ctx->relocs.items[i];
    if (reloc->is_sym) {
      coff_undefined_symbol_add(ctx, reloc->sym);
    }
  }

  u32 strings_size = coff->strings.num;
  memcpy(&coff->strings.items[0], &strings_size, sizeof(strings_size));
}

static void coff_reloc_add(Ctx* ctx, CoffSectionId section, CoffReloc reloc) {
  CoffSection* sec = &ctx->coff.sections[section];
  vec_reserve(ctx, &sec->relocs, sizeof(reloc));
  memcpy(sec->relocs.items + sec->relocs.num, &reloc, sizeof(reloc));
  sec->relocs.num += sizeof(reloc);
}

// Fills in each section's relocs. The symbols have to be built first.
static void coff_relocs_build(Ctx* ctx) {
  const Obj* obj = &ctx->obj;
  const Coff* coff = &ctx->coff;
  for (u32 i = 0; i < obj->text_relocs.num; ++i) {
    const ObjReloc* reloc = &obj->text_relocs.items[i];
    coff_reloc_add(
        ctx, COFF_TEXT,
        (CoffReloc){
            .virtual_address = reloc->off,
            .symbol_table_index = reloc->is_sym ? coff->sym_indexes.items[reloc->sym.u]
                                                : coff->first_data_symbol + reloc->data.u,
            .type = IMAGE_REL_AMD64_REL32,
        });
  }
  for (u32 i = 0; i < ctx->data.num; ++i) {
    const IlData* data = &ctx->data.items[i];
    for (u32 j = 0; j < data->relocs_num; ++j) {
      const IlReloc* reloc = &ctx->relocs.items[data->relocs_first + j];
      coff_reloc_add(
          ctx, coff_data_section(data),
          (CoffReloc){
              .virtual_address = coff->data_offs.items[i] + reloc->off,
              .symbol_table_index = reloc->is_sym ? coff->sym_indexes.items[reloc->sym.u]
                                                  : coff->first_data_symbol + reloc->data.u,
              .type = IMAGE_REL_AMD64_ADDR64,
          });
    }
  }
}

static void coff_write_zeros(u32 len, ObjWriteFn write, void* user) {
  static const u8 zeros[64] = {0};
  while (len > 0) {
    u32 n = len < sizeof(zeros) ? len : (u32)sizeof(zeros);
    write(user, zeros, n);
    len -= n;
  }
}

// Writes the bytes of all the data in section, with zeros between them for
// alignment.
static void coff_write_data(const Ctx* ctx, CoffSectionId section, ObjWriteFn write, void* user) {
  u32 pos = 0;
  for (u32 i = 0; i < ctx->data.num; ++i) {
    const IlData* data = &ctx->data.items[i];
    if (coff_data_section(data) != section) {
      continue;
    }
    u32 off = ctx->coff.data_offs.items[i];
    coff_write_zeros(off - pos, write, user);
    if (data->zero) {
      coff_write_zeros(data->len, write, user);
    } else if (data->len > 0) {
      write(user, &ctx->databytes.items[data->off], data->len);
    }
    pos = off + data->len;
  }
}

// Returns the characteristics flag for an alignment, which has to be a power of
// 2. The flag is its log2, plus 1, starting at bit 20.
static u32 coff_align_flag(u32 align) {
  u32 log2 = 0;
  while (1u << log2 < align) {
    ++log2;
  }
  // IMAGE_SCN_ALIGN_8192BYTES is the largest.
  CHECK(log2 <= 13);
  return (log2 + 1) << 20;
}

void coff_write(Ctx* ctx, ObjWriteFn write, void* user) {
  coff_sections_layout(ctx);
  coff_symbols_build(ctx);
  coff_relocs_build(ctx);
  const Coff* coff = &ctx->coff;

  // Each section's bytes are followed by its relocations. A pointer to nothing
  // is 0, and .bss has a size but no bytes.
  CoffSectionHeader headers[COFF_NUM_SECTIONS] = {0};
  u64 file_off = sizeof(CoffFileHeader) + sizeof(headers);
  for (u32 i = 0; i < COFF_NUM_SECTIONS; ++i) {
    const CoffSection* section = &coff->sections[i];
    CoffSectionHeader* header = &headers[i];
    memcpy(header->name, coff_section_infos[i].name, sizeof(header->name));
    header->characteristics =
        coff_section_infos[i].characteristics | coff_align_flag(section->align);
    header->size_of_raw_data = section->size;
    if (section->size > 0 && i != COFF_BSS) {
      header->pointer_to_raw_data = (u32)file_off;
      file_off += section->size;
    }
    header->number_of_relocations = (u16)section->num_relocs;
    if (section->num_relocs > 0) {
      header->pointer_to_relocations = (u32)file_off;
      file_off += section->relocs.num;
    }
  }
  // File offsets are 32 bits.
  CHECK(file_off <= UINT32_MAX);

  CoffFileHeader file_header = {
      .machine = IMAGE_FILE_MACHINE_AMD64,
      .number_of_sections = COFF_NUM_SECTIONS,
      .pointer_to_symbol_table = (u32)file_off,
      .number_of_symbols = coff->symbols.num / sizeof(CoffSymbol),
  };
  write(user, (const u8*)&file_header, sizeof(file_header));
  write(user, (const u8*)headers, sizeof(headers));
  for (u32 i = 0; i < COFF_NUM_SECTIONS; ++i) {
    CoffSectionId section = (CoffSectionId)i;
    if (section == COFF_TEXT) {
      write(user, ctx->obj.text.items, ctx->obj.text.num);
    } else if (section != COFF_BSS) {
      coff_write_data(ctx, section, write, user);
    }
    write(user, coff->sections[i].relocs.items, coff->sections[i].relocs.num);
  }
  write(user, coff->symbols.items, coff->symbols.num);
  write(user, coff->strings.items, coff->strings.num);
}
