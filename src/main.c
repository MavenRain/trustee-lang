/* The langc command line. SHARED by the tcc kits.
   Exit 0: ok. Exit 1: the program is refused. Exit 2: usage or IO. */
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "air.h"
#include "checker_hash.h"
#include "cir.h"
#include "db/export.h"
#include "db/query.h"
#include "db/store.h"
#include "front/check.h"
#include "front/front.h"
#include "lower.h"
#include "plonkish.h"
#include "riscv.h"
#include "rv_lower.h"
#include "target.h"

#define ARENA_LIMIT_BYTES ((size_t)1 << 30)
/* The codebase database of `add` when there is no --db PATH (S3 U4). */
#define DB_DEFAULT_PATH "trustee.db"

typedef enum {
  CMD_CHECK,
  CMD_EVAL,
  CMD_RUN,
  CMD_IR,
  CMD_ABI,
  CMD_BUILD,
  CMD_ADD,
  CMD_EXPORT,
  CMD_RENAME,
  CMD_QUERY
} Command;

typedef struct {
  Command command;
  const char *prog_path;
  const char *entry;
  char **args;
  int arg_count;
  const char *script_path;
  const char *out_path;
  int runtime;
  BuildTarget target; /* S5 U2: BUILD_EVM unless --wasm or --esm */
  int json;
  CheckMode mode; /* orbit-lang S3: --kit selects the kit mode */
  const char *db_path; /* S3 U4: --db PATH, default DB_DEFAULT_PATH */
} Options;

static const struct {
  const char *word;
  Command command;
} COMMANDS[] = {
  {"check", CMD_CHECK},
  {"eval", CMD_EVAL},
  {"run", CMD_RUN},
  {"ir", CMD_IR},
  {"abi", CMD_ABI},
  {"build", CMD_BUILD},
  {"add", CMD_ADD},
  {"export", CMD_EXPORT},
  {"rename", CMD_RENAME},
  {"query", CMD_QUERY},
};

static int usage(FILE *err) {
  fputs("usage: langc [--kit] check PROG\n"
        "       langc [--kit] eval PROG NAME [ARGS...]\n"
        "       langc [--kit] run PROG SCRIPT\n"
        "       langc [--kit] ir PROG\n"
        "       langc [--kit] abi PROG [--text]\n"
        "       langc [--kit] build PROG [--evm OUT | --wasm OUT | --esm OUT | --plonkish OUT | --air OUT | --riscv OUT | -o OUT] [--runtime]\n"
        "       langc [--kit] [--db PATH] add PROG\n"
        "       langc [--kit] [--db PATH] export DIR\n"
        "       langc [--kit] [--db PATH] rename OLD NEW\n"
        "       langc [--kit] [--db PATH] query FORM ARG\n"
        "--kit: the kit mode, the trusted test scope of the kit gate\n"
        "--db: the codebase database (default trustee.db in the cwd)\n", err);
  return 2;
}

static int find_command(const char *word, Command *out) {
  for (size_t i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
    if (strcmp(COMMANDS[i].word, word) == 0) {
      *out = COMMANDS[i].command;
      return 1;
    }
  }
  return 0;
}

/* The target flags of `langc build` (Q-S5-2). -o is the EVM alias of the S4
   CLI. --native and --c99 are not S5 targets, so they are USAGE. --plonkish
   and --air select circuits. --riscv selects pure scalar functions. */
static const struct {
  const char *flag;
  BuildTarget target;
} BUILD_FLAGS[] = {
  {"--evm", BUILD_EVM},
  {"--wasm", BUILD_WASM},
  {"--esm", BUILD_ESM},
  {"--plonkish", BUILD_PLONKISH},
  {"--air", BUILD_AIR},
  {"--riscv", BUILD_RISCV},
  {"-o", BUILD_EVM},
};

static int find_build_flag(const char *word, BuildTarget *out) {
  for (size_t i = 0; i < sizeof BUILD_FLAGS / sizeof BUILD_FLAGS[0]; i++) {
    if (strcmp(BUILD_FLAGS[i].flag, word) == 0) {
      *out = BUILD_FLAGS[i].target;
      return 1;
    }
  }
  return 0;
}

/* `langc build PROG` takes at most one target flag, with OUT after it. With
   no target flag, the EVM code goes to stdout. --runtime is only for EVM. */
static int parse_build_options(int argc, char **argv, Options *opt, Diag *diag) {
  int targets = 0;
  for (int i = 3; i < argc; i++) {
    BuildTarget target = BUILD_EVM;
    int is_target = find_build_flag(argv[i], &target);
    int is_runtime = strcmp(argv[i], "--runtime") == 0;
    if (!is_target && !is_runtime) return diag_fail(diag, "USAGE", NULL, "unknown build argument '%s'", argv[i]);
    if (is_target && (i + 1 >= argc || argv[i + 1][0] == '-'))
      return diag_fail(diag, "USAGE", NULL, "%s needs an output path", argv[i]);
    if (is_target && targets > 0)
      return diag_fail(diag, "USAGE", NULL, "build takes one target flag; '%s' is a second one", argv[i]);
    opt->target = is_target ? target : opt->target;
    opt->out_path = is_target ? argv[i + 1] : opt->out_path;
    opt->runtime |= is_runtime;
    targets += is_target;
    i += is_target;
  }
  return opt->runtime && opt->target != BUILD_EVM
    ? diag_fail(diag, "USAGE", NULL, "--runtime is only for EVM code (--evm, -o, or no target flag)")
    : 1;
}

static int parse_options(int argc, char **argv, Options *opt, Diag *diag) {
  memset(opt, 0, sizeof *opt);
  if (argc < 3 || !find_command(argv[1], &opt->command)) {
    return diag_fail(diag, "USAGE", NULL, "expected a command and a program path");
  }
  opt->prog_path = argv[2];
  switch (opt->command) {
    case CMD_CHECK:
    case CMD_IR:
    case CMD_ADD:
    case CMD_EXPORT:
      return argc == 3 ? 1 : diag_fail(diag, "USAGE", NULL, "too many arguments");
    case CMD_ABI:
      /* The JSON ABI is the default; --text gives the C-K4-16 lines (C-c7-1). */
      opt->json = argc == 3;
      return argc == 3 || (argc == 4 && strcmp(argv[3], "--text") == 0) ? 1
        : diag_fail(diag, "USAGE", NULL, "abi takes only --text after the program");
    case CMD_EVAL:
      if (argc < 4) return diag_fail(diag, "USAGE", NULL, "eval needs a definition name");
      opt->entry = argv[3];
      opt->args = argv + 4;
      opt->arg_count = argc - 4;
      return 1;
    case CMD_RUN:
      if (argc != 4) return diag_fail(diag, "USAGE", NULL, "run needs a program and a script");
      opt->script_path = argv[3];
      return 1;
    case CMD_BUILD:
      return parse_build_options(argc, argv, opt, diag);
    case CMD_RENAME:
      /* prog_path is the old name and entry is the new name. */
      if (argc != 4) return diag_fail(diag, "USAGE", NULL, "rename needs an old name and a new name");
      opt->entry = argv[3];
      return 1;
    case CMD_QUERY:
      /* prog_path is the form and entry is its argument. */
      if (argc != 4) return diag_fail(diag, "USAGE", NULL, "query needs a form and one argument");
      opt->entry = argv[3];
      return query_form_known(opt->prog_path) ? 1 : diag_fail(diag, "USAGE", NULL, "unknown query form '%s'", opt->prog_path);
  }
  return 0;
}

static int read_source(Arena *arena, const char *path, char **out, size_t *len, Diag *diag) {
  FILE *file = fopen(path, "rb");
  if (file == NULL) return diag_fail(diag, "IO", NULL, "cannot open %s", path);
  char *buf = arena_alloc(arena, SOURCE_MAX_BYTES + 1);
  size_t count = buf == NULL ? 0 : fread(buf, 1, SOURCE_MAX_BYTES + 1, file);
  int read_error = ferror(file);
  fclose(file);
  if (buf == NULL) return diag_fail(diag, "OOM", NULL, "no memory for %s", path);
  if (read_error) return diag_fail(diag, "IO", NULL, "cannot read %s", path);
  if (count > SOURCE_MAX_BYTES) return diag_fail(diag, "IO_SIZE", NULL, "%s is larger than %zu bytes", path, SOURCE_MAX_BYTES);
  *out = buf;
  *len = count;
  return 1;
}

static const char *command_word(Command command) {
  switch (command) {
    case CMD_CHECK: return "check";
    case CMD_EVAL: return "eval";
    case CMD_RUN: return "run";
    case CMD_IR: return "ir";
    case CMD_ABI: return "abi";
    case CMD_BUILD: return "build";
    case CMD_ADD: return "add";
    case CMD_EXPORT: return "export";
    case CMD_RENAME: return "rename";
    case CMD_QUERY: return "query";
  }
  return "?";
}

/* A refused program gives 1. The add command also prints the one JSON fault
   line of design D-5 on stdout: the name of the refused definition, the
   diagnostic code as the constraint, kind "definition". */
static int refused(const Options *opt, const Diag *diag) {
  if (opt->command == CMD_ADD)
    store_fault_line(stdout, "add", NULL, diag->def, diag->code != NULL ? diag->code : "CHECK", STORE_KIND_DEFINITION);
  return 1;
}

/* The add command (S3 U4): stores the checked program in the database at
   OPT->db_path with the built-in checker hash (D-8). db_open_fault closes
   the handle itself on a failure. */
typedef struct {
  Arena *arena;
  const char *path;
  const char *text;
  size_t len;
  CheckMode mode;
  Diag diag;
  Machine m2;
} AddCtx;

/* The StoreRecheck hook of the add command (S3 U8): checks the file text, a
   newline and the export text of KEEP as one program, in the mode of the
   first check. Gives the checked Machine, or NULL. An export fault prints
   its own line on OUT. */
static Machine *add_recheck(void *ctx, sqlite3 *db, const Machine *m, const unsigned char *keep, uint32_t keep_count, FILE *out, int *printed) {
  AddCtx *c = ctx;
  char *exported = NULL;
  size_t exported_len = 0;
  DeclList decls;
  char *joined;
  if (export_text(db, m, c->arena, keep, keep_count, &exported, &exported_len, out) != 0) {
    *printed = 1;
    return NULL;
  }
  joined = arena_alloc(c->arena, c->len + exported_len + 2u);
  if (joined == NULL) {
    free(exported);
    return NULL;
  }
  memcpy(joined, c->text, c->len);
  joined[c->len] = '\n';
  memcpy(joined + c->len + 1u, exported_len != 0 ? exported : "", exported_len);
  joined[c->len + 1u + exported_len] = '\0';
  free(exported);
  return front_load(c->arena, c->path, joined, c->len + 1u + exported_len, &decls, &c->diag) && check_program(c->arena, &decls, &c->m2, &c->diag, c->mode) ? &c->m2 : NULL;
}

static int add_command(Machine *m, const Options *opt, Arena *arena, const char *text, size_t len) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  AddCtx c;
  c.arena = arena;
  c.path = opt->prog_path;
  c.text = text;
  c.len = len;
  c.mode = opt->mode;
  diag_init(&c.diag);
  if (db_open_fault(&db, opt->db_path, DB_OPEN_WRITE, &fault) != DB_OK) {
    store_fault_line(stdout, "add", NULL, "", db_fault_text(fault), STORE_KIND_DB);
    return 1;
  }
  int rc = store_add(db, m, CHECKER_HASH, add_recheck, &c, stdout);
  db_close(db);
  return rc;
}

/* The export command (S3 U6): reads no program file, so the Machine holds
   the domain only. OPT->prog_path is the output directory. Each failure
   prints one JSON fault line of design D-5 on stdout. */
static int export_command(const Options *opt, Arena *arena, Diag *diag) {
  DeclList decls;
  Machine machine;
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  if (!front_load(arena, "<domain>", "", 0u, &decls, diag) || !check_program(arena, &decls, &machine, diag, opt->mode)) {
    store_fault_line(stdout, "export", NULL, "", diag->code != NULL ? diag->code : "CHECK", STORE_KIND_DEFINITION);
    return 1;
  }
  if (db_open_fault(&db, opt->db_path, DB_OPEN_READ, &fault) != DB_OK) {
    store_fault_line(stdout, "export", NULL, "", db_fault_text(fault), STORE_KIND_DB);
    return 1;
  }
  int rc = export_program(db, &machine, arena, opt->prog_path, stdout);
  db_close(db);
  return rc;
}

/* The rename command (S3 U7): reads no program file. OPT->prog_path is the
   old name and OPT->entry is the new name. Each failure prints one JSON
   fault line of design D-5 on stdout. */
static int rename_command(const Options *opt) {
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  if (db_open_fault(&db, opt->db_path, DB_OPEN_WRITE, &fault) != DB_OK) {
    store_fault_line(stdout, "rename", NULL, "", db_fault_text(fault), STORE_KIND_DB);
    return 1;
  }
  int rc = store_rename(db, opt->prog_path, opt->entry, stdout);
  db_close(db);
  return rc;
}

/* The query command (S3 U7): reads no program file, so the Machine holds the
   domain only. OPT->prog_path is the form and OPT->entry is its argument.
   The database opens read-only. Each failure prints one JSON fault line of
   design D-5 on stdout and no text on stderr: the forms get no Diag, so a
   refused signature sets no diagnostic. */
static int query_command(const Options *opt, Arena *arena, Diag *diag) {
  DeclList decls;
  Machine machine;
  sqlite3 *db = NULL;
  DbFault fault = DB_FAULT_CORRUPT;
  if (!front_load(arena, "<domain>", "", 0u, &decls, diag) || !check_program(arena, &decls, &machine, diag, opt->mode)) {
    store_fault_line(stdout, "query", NULL, "", diag->code != NULL ? diag->code : "CHECK", STORE_KIND_DEFINITION);
    return 1;
  }
  if (db_open_fault(&db, opt->db_path, DB_OPEN_READ, &fault) != DB_OK) {
    store_fault_line(stdout, "query", NULL, "", db_fault_text(fault), STORE_KIND_DB);
    return 1;
  }
  QueryEnv env = {arena, &machine, opt->mode, NULL, 0u};
  int rc = query_run_env(db, &env, opt->prog_path, opt->entry, stdout);
  db_close(db);
  return rc;
}

/* The proof targets select circuits or pure scalar functions. The run
   targets lower the contract. Return 0 on success, 1 on refusal or 2
   on a write failure. */
static int build_command(Machine *m, const Options *opt, FILE *code) {
  switch (opt->target) {
    case BUILD_RISCV: {
      IrProgram prog;
      if (rv_lower_program(m, &prog) != 0) return 1;
      return rv_write_elf(&prog, code, m->diag);
    }
    case BUILD_PLONKISH:
    case BUILD_AIR: {
      int plonkish = opt->target == BUILD_PLONKISH;
      CirProgram prog;
      memset(&prog, 0, sizeof prog);
      if (!circuit_lower_program(m, plonkish ? CIR_MODE_PLONKISH : CIR_MODE_AIR, &prog)) return 1;
      int written = plonkish ? plonkish_write(&prog, code, m->diag) : air_write(&prog, code, m->diag);
      return written ? 0 : 1 + (ferror(code) != 0);
    }
    case BUILD_EVM:
    case BUILD_WASM:
    case BUILD_ESM:
      break;
  }
  return lower_build_target(m, opt->target, opt->runtime ? TARGET_PART_RUNTIME : TARGET_PART_MAIN, code);
}

/* Build code and ABI lines go to a tmpfile first, so a refused command
   writes nothing on stdout or on OUT. A failed copy removes a regular
   OUT file, so no partial file stays (F1, I10). Returns 0, 1 after a
   refusal, or 2 after an IO_WRITE diagnostic. */
static int output_command(Machine *m, const Options *opt, Diag *diag) {
  FILE *code = tmpfile();
  if (code == NULL) return diag_fail(diag, "IO_WRITE", NULL, "tmpfile: %s", strerror(errno)) + 2;
  int status = opt->command == CMD_ABI ? lower_abi(m, code, opt->json) : build_command(m, opt, code);
  if (status != 0) {
    fclose(code);
    return status;
  }
  rewind(code);
  const char *name = opt->out_path != NULL ? opt->out_path : "stdout";
  FILE *out = opt->out_path != NULL ? fopen(opt->out_path, "w") : stdout;
  if (out == NULL) {
    int error = errno;
    fclose(code);
    return diag_fail(diag, "IO_WRITE", NULL, "%s: %s", name, strerror(error)) + 2;
  }
  /* Report broken pipes through IO_WRITE along with other write failures. */
  signal(SIGPIPE, SIG_IGN);
  unsigned char buffer[1024];
  size_t size = 0;
  int failed = 0;
  while (!failed && (size = fread(buffer, 1, sizeof buffer, code)) > 0) failed = fwrite(buffer, 1, size, out) != size;
  failed = failed || ferror(code) || fflush(out) != 0 || ferror(out);
  int error = errno;
  fclose(code);
  if (out != stdout && fclose(out) != 0) {
    if (!failed) error = errno;
    failed = 1;
  }
  if (failed && opt->out_path != NULL) {
    struct stat st;
    if (lstat(opt->out_path, &st) == 0 && S_ISREG(st.st_mode)) (void)remove(opt->out_path);
  }
  return failed ? diag_fail(diag, "IO_WRITE", NULL, "%s: %s", name, strerror(error)) + 2 : 0;
}

static int run(const Options *opt, Arena *arena, Diag *diag) {
  char *text = NULL;
  size_t len = 0;
  if (opt->command == CMD_EXPORT) return export_command(opt, arena, diag);
  if (opt->command == CMD_RENAME) return rename_command(opt);
  if (opt->command == CMD_QUERY) return query_command(opt, arena, diag);
  if (!read_source(arena, opt->prog_path, &text, &len, diag)) return 2;
  DeclList decls;
  if (!front_load(arena, opt->prog_path, text, len, &decls, diag)) return refused(opt, diag);
  Machine machine;
  if (!check_program(arena, &decls, &machine, diag, opt->mode)) return refused(opt, diag);
  switch (opt->command) {
    case CMD_CHECK:
      puts("ok");
      return 0;
    case CMD_EVAL:
      return eval_command(&machine, opt->entry, opt->args, opt->arg_count, stdout, stderr);
    case CMD_RUN: {
      char *script = NULL;
      size_t script_len = 0;
      if (!read_source(arena, opt->script_path, &script, &script_len, diag)) return 2;
      return run_command(&machine, opt->script_path, script, script_len, stdout);
    }
    case CMD_BUILD:
    case CMD_ABI:
      return output_command(&machine, opt, diag);
    case CMD_ADD:
      return add_command(&machine, opt, arena, text, len);
    case CMD_IR:
    case CMD_EXPORT: /* export, rename and query return before the program read */
    case CMD_RENAME:
    case CMD_QUERY:
      break;
  }
  diag_fail(diag, "PLANNED", NULL, "the %s command is not built yet (target %s)", command_word(opt->command), target_name);
  return 1;
}

int main(int argc, char **argv) {
  Diag diag;
  diag_init(&diag);
  Options opt;
  int kit = argc > 1 && strcmp(argv[1], "--kit") == 0;
  /* --db PATH comes after --kit and before the command (S3 U4). */
  int has_db = argc > kit + 2 && strcmp(argv[kit + 1], "--db") == 0;
  int skip = kit + 2 * has_db;
  if (!parse_options(argc - skip, argv + skip, &opt, &diag)) {
    diag_print(&diag, stderr);
    return usage(stderr);
  }
  opt.mode = kit ? CHECK_KIT : CHECK_GUEST;
  opt.db_path = has_db ? argv[kit + 2] : DB_DEFAULT_PATH;
  Arena arena;
  arena_init(&arena, ARENA_LIMIT_BYTES);
  int status = run(&opt, &arena, &diag);
  arena_release(&arena);
  if (status != 0 && diag.set) diag_print(&diag, stderr);
  return status;
}
