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

void coff_write(const Ctx* ctx, ObjWriteFn write, void* user) {
  (void)ctx;
  CoffFileHeader header = {.machine = IMAGE_FILE_MACHINE_AMD64};
  write(user, (const u8*)&header, sizeof(header));
}
