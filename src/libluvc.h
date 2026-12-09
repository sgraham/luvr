#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum LuvcDiagnosticKind {
  LUVC_ERROR,
  LUVC_NOTE,  // a second location for the error before it
} LuvcDiagnosticKind;

typedef struct LuvcDiagnostic {
  const char* msg;
  const char* file;
  // The source line, which isn't NUL-terminated. NULL if the diagnostic isn't
  // about a location, such as a file that can't be read.
  const uint8_t* line_text;
  uint32_t line_len;
  // 1-based, or 0 if line_text is NULL.
  uint32_t line;
  uint32_t col;
  LuvcDiagnosticKind kind;
} LuvcDiagnostic;

// Source buffers have to be followed by this many 0 bytes.
#define LUVC_PADDING 16

typedef struct LuvcOptions {
  void* user;
  // Returns the file at path followed by LUVC_PADDING 0 bytes, or NULL if it
  // can't be read. The buffer belongs to the driver, and has to stay valid
  // until luvc_compile() returns. Called for the root module and each import.
  // The prelude is compiled in, so it isn't read.
  uint8_t* (*load_file)(void* user, const char* path, size_t* len);
  // Called with the error, then its note if it has one. Compiling stops at the
  // first error.
  void (*on_diagnostic)(void* user, const LuvcDiagnostic* d);
  // Called with the IL text, in pieces. If it's NULL, the program is only
  // checked and no IL is made.
  void (*on_il_text)(void* user, const char* text, size_t len);
} LuvcOptions;

// Compiles the program whose root module is at path. Returns false if there
// was an error, after it's been passed to on_diagnostic.
bool luvc_compile(const LuvcOptions* opts, const char* path);
