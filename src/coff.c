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
#define IMAGE_SCN_ALIGN_16BYTES 0x00500000
#define IMAGE_SCN_MEM_EXECUTE 0x20000000
#define IMAGE_SCN_MEM_READ 0x40000000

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

void coff_write(const Ctx* ctx, ObjWriteFn write, void* user) {
  const Obj* obj = &ctx->obj;
  CoffFileHeader file_header = {
      .machine = IMAGE_FILE_MACHINE_AMD64,
      .number_of_sections = 1,
  };
  CoffSectionHeader text_header = {
      .name = ".text",
      .size_of_raw_data = obj->text.num,
      .pointer_to_raw_data = sizeof(file_header) + sizeof(text_header),
      .characteristics =
          IMAGE_SCN_CNT_CODE | IMAGE_SCN_ALIGN_16BYTES | IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ,
  };
  write(user, (const u8*)&file_header, sizeof(file_header));
  write(user, (const u8*)&text_header, sizeof(text_header));
  write(user, obj->text.items, obj->text.num);
}
