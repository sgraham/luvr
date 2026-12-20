// madvise() is only declared with -std=c11 if this is defined.
#if defined(__linux__)
#define _DEFAULT_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "libluvc.h"

#if defined(__linux__)
#include <sys/mman.h>
#endif

#ifdef _MSC_VER
#pragma warning(disable : 4200)  // zero-sized array
#endif

// A file's contents, in a list of every file that was loaded.
typedef struct LoadedFile {
  struct LoadedFile* next;
  uint8_t bytes[];
} LoadedFile;

// The files that one program loaded. nbytes is their total size, which
// doesn't include the prelude, as it's compiled in.
typedef struct Program {
  LoadedFile* files;
  size_t nbytes;
  // The object file being written by luv build.
  FILE* obj_out;
} Program;

static uint8_t* load_file(void* user, const char* path, size_t* len) {
  FILE* f = fopen(path, "rb");
  if (!f) {
    return NULL;
  }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (n < 0) {
    fclose(f);
    return NULL;
  }
  size_t size = sizeof(LoadedFile) + (size_t)n + LUVC_PADDING;
  LoadedFile* file = (LoadedFile*)malloc(size);
#if defined(__linux__)
  // Linux provides fresh memory 4 KB at a time when it's first touched, which
  // is slow for a large file. Asking for huge pages for the whole 2 MB pages
  // inside the buffer makes reading it much faster.
  uintptr_t huge = (uintptr_t)2 << 20;
  uintptr_t start = ((uintptr_t)file + huge - 1) & ~(huge - 1);
  uintptr_t end = ((uintptr_t)file + size) & ~(huge - 1);
  if (file && start < end) {
    madvise((void*)start, end - start, MADV_HUGEPAGE);
  }
#endif
  if (!file || fread(file->bytes, 1, (size_t)n, f) != (size_t)n) {
    fclose(f);
    free(file);
    return NULL;
  }
  fclose(f);
  memset(file->bytes + n, 0, LUVC_PADDING);
  Program* prog = (Program*)user;
  file->next = prog->files;
  prog->files = file;
  prog->nbytes += (size_t)n;
  *len = (size_t)n;
  return file->bytes;
}

static void program_free(Program* prog) {
  while (prog->files) {
    LoadedFile* next = prog->files->next;
    free(prog->files);
    prog->files = next;
  }
}

static double now_sec(void) {
  struct timespec ts;
  timespec_get(&ts, TIME_UTC);
  return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int usage(void) {
  fprintf(stderr,
          "usage: luv parse [-q] file...\n"       //
          "       luv il [-q] [--no-ssa] file\n"  //
          "       luv build file -o out.obj|out.o\n");
  return 2;
}

// Prints d's line, then a caret under its location followed by the kind and
// message. Without a line, prints only the file, kind, and message.
static void print_diagnostic(void* user, const LuvcDiagnostic* d) {
  (void)user;
  const char* kind = d->kind == LUVC_NOTE ? "note" : "error";
  if (!d->line_text) {
    fprintf(stderr, "%s: %s: %s\n", d->file, kind, d->msg);
    return;
  }
  int prefix = fprintf(stderr, "%s:%u:%u:", d->file, d->line, d->col);
  fprintf(stderr, "%.*s\n", (int)d->line_len, (const char*)d->line_text);
  fprintf(stderr, "%*s^ %s: %s\n", prefix + (int)d->col - 1, "", kind, d->msg);
}

static void write_stdout(void* user, const char* text, size_t len) {
  (void)user;
  fwrite(text, 1, len, stdout);
}

// Each file is a separate program. Prints the error and returns false if the
// file fails. Otherwise adds the size of the files it loaded to nbytes.
static bool run_file(LuvcOutput output,
                     bool no_ssa,
                     const char* path,
                     size_t* nbytes,
                     double* secs) {
  Program prog = {0};
  LuvcOptions opts = {
      .user = &prog,
      .load_file = load_file,
      .on_diagnostic = print_diagnostic,
      .on_il_text = output == LUVC_OUTPUT_COMPILE_TO_IL ? write_stdout : NULL,
      .output = output,
      .no_ssa_pass = no_ssa,
  };
  double t0 = now_sec();
  bool ok = luvc_compile(&opts, path);
  if (ok) {
    *secs += now_sec() - t0;
    *nbytes += prog.nbytes;
  }
  program_free(&prog);
  return ok;
}

static int cmd_parse(int argc, char** argv) {
  bool quiet = false;
  int first = 0;
  if (argc > 0 && strcmp(argv[0], "-q") == 0) {
    quiet = true;
    first = 1;
  }
  if (first >= argc) {
    return usage();
  }
  int failures = 0;
  size_t nbytes = 0;
  double secs = 0;
  for (int i = first; i < argc; ++i) {
    failures += !run_file(LUVC_OUTPUT_PARSE_ONLY, /*no_ssa=*/false, argv[i], &nbytes, &secs);
  }
  if (!quiet) {
    int nfiles = argc - first;
    fprintf(stderr, "%d/%d files ok, %.1f MB parsed in %.3f s (%.0f MB/s)\n", nfiles - failures,
            nfiles, (double)nbytes / 1e6, secs, secs > 0 ? (double)nbytes / 1e6 / secs : 0.0);
  }
  return failures ? 1 : 0;
}

static int cmd_il(int argc, char** argv) {
  bool no_ssa = false;
  bool quiet = false;
  int first = argc;
  for (int i = 0; i < argc; ++i) {
    if (strcmp(argv[i], "-q") == 0) {
      quiet = true;
    } else if (strcmp(argv[i], "--no-ssa") == 0) {
      no_ssa = true;
    } else {
      first = i;
      break;
    }
  }
  if (first != argc - 1) {
    return usage();
  }
  size_t nbytes = 0;
  double secs = 0;
  LuvcOutput output = quiet ? LUVC_OUTPUT_COMPILE_NO_OUTPUT : LUVC_OUTPUT_COMPILE_TO_IL;
  return run_file(output, no_ssa, argv[first], &nbytes, &secs) ? 0 : 1;
}

static bool ends_with(const char* s, const char* suffix) {
  size_t len = strlen(s);
  size_t suffix_len = strlen(suffix);
  return len >= suffix_len && strcmp(s + len - suffix_len, suffix) == 0;
}

static void write_obj_bytes(void* user, const uint8_t* bytes, size_t len) {
  fwrite(bytes, 1, len, ((Program*)user)->obj_out);
}

// The output's extension decides what's built: .obj or .o is an object, and
// .exe or no extension is an executable, which can't be built yet.
static int cmd_build(int argc, char** argv) {
  const char* path = NULL;
  const char* out_path = NULL;
  for (int i = 0; i < argc; ++i) {
    if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
      out_path = argv[++i];
    } else if (!path) {
      path = argv[i];
    } else {
      return usage();
    }
  }
  if (!path || !out_path) {
    return usage();
  }
  if (!ends_with(out_path, ".obj") && !ends_with(out_path, ".o")) {
    fprintf(stderr, "%s: error: Linking isn't supported yet.\n", out_path);
    return 1;
  }
  FILE* out = fopen(out_path, "wb");
  if (!out) {
    fprintf(stderr, "%s: error: Couldn't open for writing.\n", out_path);
    return 1;
  }
  Program prog = {.obj_out = out};
  LuvcOptions opts = {
      .user = &prog,
      .load_file = load_file,
      .on_diagnostic = print_diagnostic,
      .on_obj_bytes = write_obj_bytes,
      .output = LUVC_OUTPUT_OBJECT,
  };
  bool ok = luvc_compile(&opts, path);
  program_free(&prog);
  bool write_failed = ferror(out) != 0;
  fclose(out);
  if (write_failed) {
    fprintf(stderr, "%s: error: Couldn't write.\n", out_path);
  }
  if (!ok || write_failed) {
    remove(out_path);
    return 1;
  }
  return 0;
}

int main(int argc, char** argv) {
  if (argc > 1 && strcmp(argv[1], "parse") == 0) {
    return cmd_parse(argc - 2, argv + 2);
  }
  if (argc > 1 && strcmp(argv[1], "il") == 0) {
    return cmd_il(argc - 2, argv + 2);
  }
  if (argc > 1 && strcmp(argv[1], "build") == 0) {
    return cmd_build(argc - 2, argv + 2);
  }
  return usage();
}
