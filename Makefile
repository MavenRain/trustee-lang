# Builds the tcc-evm-contract kit with TinyCC. See README.md.
TCC ?= tcc
CC ?= cc
ERRAND_LANGC ?= ../errand-lang/build/langc
CFLAGS = -std=c99 -Wall -Werror -Isrc
CLANG_FLAGS = -std=c99 -Wall -Wextra -Wswitch-enum -Werror -fsyntax-only -Isrc
FRONT = src/front/base.c src/front/u256.c src/front/lexer.c src/front/parser.c src/front/front.c src/front/contract.c src/front/eval.c src/front/check.c
TARGET = src/evm.c src/asm.c src/keccak.c
FIELD_SRC = src/base/field.c
FIELD_TOOL = src/base/field.c src/db/fr.c
FIELD_CHECK_TOOL = test/fieldtool.c src/base/field.c src/db/fr.c
SRC = src/main.c $(FRONT) $(TARGET) src/wasm.c src/esm.c src/lower.c src/circuit.c src/plonkish.c src/air.c src/rv_lower.c src/riscv.c $(FIELD_SRC)
TOOL = test/asmtool.c $(TARGET)
FRONT_TOOL = test/fronttool.c $(filter-out src/front/front.c,$(FRONT)) $(FIELD_TOOL)
PATH_TOOL = test/pathtool.c $(filter-out src/front/front.c,$(FRONT)) $(FIELD_TOOL)
RUN_TOOL = test/runtool.c $(FRONT) $(FIELD_TOOL)
CIR_TOOL = test/cirtool.c src/circuit.c src/plonkish.c src/air.c $(FRONT) $(FIELD_TOOL)
RV_CHECK_TOOL = test/rvchecktool.c src/rv_lower.c src/base/sha256.c $(FRONT) $(FIELD_TOOL)
RV_TOOL = test/rvtool.c src/base/sha256.c
SAT_TOOL = test/sattool.c src/db/fr.c src/base/field.c src/front/base.c
TIME_TOOL = test/timetool.c $(FRONT) $(FIELD_TOOL)
LAW_TOOL = test/lawtool.c $(filter-out src/front/front.c,$(FRONT)) $(FIELD_TOOL)
SLOT_TOOL = test/slottool.c src/keccak.c
BUILD_TOOL = test/buildtool.c $(TARGET)
LOWER_TOOL = test/lowertool.c $(FRONT) $(TARGET) src/wasm.c src/esm.c $(FIELD_TOOL)
EVM_TOOL = test/evmtool.c src/asm.c src/keccak.c
EMIT_TOOL = test/emittool.c $(filter-out src/evm.c,$(TARGET))
DB_SRC = src/db/fr.c src/db/poseidon2.c src/db/db.c src/db/tree.c src/db/store.c src/db/export.c src/db/query.c
DB_OBJ = build/db/fr.o build/db/poseidon2.o build/db/db.o build/db/tree.o build/db/store.o build/db/export.o build/db/query.o
DB_TOOL = test/dbtool.c $(DB_SRC) $(FRONT) $(FIELD_SRC)
# The checker hash of S3 U4 (design D-8): build/checkerhashtool writes
# build/checker_hash.h from the files of CHECKER_FILES.
CHECKER_TOOL = src/db/checkerhashtool.c src/db/fr.c src/db/poseidon2.c
CHECKER_HASH_TEST = test/checkerhashcheck.c src/db/fr.c src/db/poseidon2.c
CHECKER_FILES = $(wildcard src/front/*.c src/front/*.h) $(FIELD_SRC) src/base/field.h src/db/fr.c src/db/fr.h src/db/tree.c domain/domain.lang src/ir.h
HEADERS = $(wildcard src/*.h src/front/*.h src/db/*.h src/base/*.h)
# The SQLite amalgamation probe of slice S1. PIN gives the SQLite version.
SQLITE_FLAGS = -DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_DISABLE_INTRINSIC

.PHONY: build check check-clang clean probe-sqlite

build: build/langc build/asmtool build/fronttool build/runtool build/timetool build/lawtool build/slottool build/buildtool build/evmscantool build/lowertool build/evmtool build/emittool build/pathtool build/dbtool build/notraptool build/esmtool build/fieldtool build/cirtool build/sattool build/rvchecktool build/rvtool

build/domain.c: domain/domain.lang gen/embed.c
	mkdir -p build
	$(TCC) -run gen/embed.c domain/domain.lang build/domain.c

build/checkerhashtool: $(CHECKER_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/checkerhashtool $(CHECKER_TOOL)

build/checkerhashcheck: $(CHECKER_HASH_TEST) src/db/checkerhashtool.c $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/checkerhashcheck $(CHECKER_HASH_TEST)

build/checker_hash.h: build/checkerhashtool $(CHECKER_FILES)
	build/checkerhashtool header . build/checker_hash.h

build/langc: $(SRC) $(HEADERS) build/domain.c build/checker_hash.h $(DB_OBJ) build/probe/sqlite3.o
	$(TCC) $(CFLAGS) -Ivendor/sqlite -Ibuild -o build/langc $(SRC) build/domain.c $(DB_OBJ) build/probe/sqlite3.o

build/asmtool: $(TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/asmtool $(TOOL)

build/fronttool: $(FRONT_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/fronttool $(FRONT_TOOL)

build/pathtool: $(PATH_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/pathtool $(PATH_TOOL)

build/runtool: $(RUN_TOOL) $(HEADERS) build/domain.c
	$(TCC) $(CFLAGS) -o build/runtool $(RUN_TOOL) build/domain.c

build/cirtool: $(CIR_TOOL) $(HEADERS) build/domain.c
	$(TCC) $(CFLAGS) -o build/cirtool $(CIR_TOOL) build/domain.c

# rvchecktool includes the assembler to check private instruction fields.
build/rvchecktool: $(RV_CHECK_TOOL) src/riscv.c $(HEADERS) build/domain.c
	$(TCC) $(CFLAGS) -o build/rvchecktool $(RV_CHECK_TOOL) build/domain.c

build/rvtool: $(RV_TOOL) src/base/sha256.h
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/rvtool $(RV_TOOL)

build/sattool: $(SAT_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/sattool $(SAT_TOOL)

build/timetool: $(TIME_TOOL) $(HEADERS) build/domain.c
	$(TCC) $(CFLAGS) -o build/timetool $(TIME_TOOL) build/domain.c

build/lawtool: $(LAW_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/lawtool $(LAW_TOOL)

build/fieldtool: $(FIELD_CHECK_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/fieldtool $(FIELD_CHECK_TOOL)

build/slottool: $(SLOT_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/slottool $(SLOT_TOOL)

build/buildtool: $(BUILD_TOOL) $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/buildtool $(BUILD_TOOL)

build/evmscantool: test/evmscantool.c
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/evmscantool test/evmscantool.c

build/lowertool: $(LOWER_TOOL) src/lower.c $(HEADERS) build/domain.c
	$(TCC) $(CFLAGS) -o build/lowertool $(LOWER_TOOL) build/domain.c

build/evmtool: $(EVM_TOOL) src/evm.c $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/evmtool $(EVM_TOOL)

build/emittool: $(EMIT_TOOL) src/evm.c $(HEADERS)
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/emittool $(EMIT_TOOL)

build/probe/sqlite3.o: vendor/sqlite/sqlite3.c vendor/sqlite/sqlite3.h
	mkdir -p build/probe
	$(TCC) $(SQLITE_FLAGS) -c -o build/probe/sqlite3.o vendor/sqlite/sqlite3.c

build/probe/sqlite-probe: probe/sqlite-probe.c src/db/schema.h build/probe/sqlite3.o
	$(TCC) $(CFLAGS) -Ivendor/sqlite -o build/probe/sqlite-probe probe/sqlite-probe.c build/probe/sqlite3.o

build/db/%.o: src/db/%.c $(HEADERS) vendor/sqlite/sqlite3.h
	mkdir -p build/db
	$(TCC) $(CFLAGS) -Ivendor/sqlite -c -o $@ $<

build/dbtool: test/dbtool.c $(DB_OBJ) $(FRONT) $(FIELD_SRC) $(HEADERS) build/domain.c build/probe/sqlite3.o build/checker_hash.h
	mkdir -p build
	$(TCC) $(CFLAGS) -Ivendor/sqlite -Ibuild -o build/dbtool test/dbtool.c $(DB_OBJ) $(FRONT) $(FIELD_SRC) build/domain.c build/probe/sqlite3.o

build/notraptool: test/notraptool.c src/wasmop.h
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/notraptool test/notraptool.c

build/esmtool: test/esmtool.c
	mkdir -p build
	$(TCC) $(CFLAGS) -o build/esmtool test/esmtool.c

probe-sqlite: build/probe/sqlite-probe
	@tmp=$$(mktemp -d "$${TMPDIR:-/tmp}/trustee-sqlite.XXXXXXXX") || exit; \
	trap 'rm -rf "$$tmp"' EXIT; \
	out=$$(build/probe/sqlite-probe "$$tmp/trustee.db") || exit; \
	printf '%s\n' "$$out"; \
	case "$$out" in "PROBE OK "*" foreign_keys 1") ;; *) exit 1 ;; esac

check-clang: build/domain.c build/checker_hash.h
	$(CC) $(CLANG_FLAGS) -Ivendor/sqlite -Ibuild $(SRC) build/domain.c
	$(CC) $(CLANG_FLAGS) $(TOOL)
	$(CC) $(CLANG_FLAGS) $(FRONT_TOOL)
	$(CC) $(CLANG_FLAGS) $(PATH_TOOL)
	$(CC) $(CLANG_FLAGS) $(RUN_TOOL) build/domain.c
	$(CC) $(CLANG_FLAGS) $(CIR_TOOL) build/domain.c
	$(CC) $(CLANG_FLAGS) $(RV_CHECK_TOOL) build/domain.c
	$(CC) $(CLANG_FLAGS) $(RV_TOOL)
	$(CC) $(CLANG_FLAGS) $(SAT_TOOL)
	$(CC) $(CLANG_FLAGS) $(TIME_TOOL) build/domain.c
	$(CC) $(CLANG_FLAGS) $(LAW_TOOL)
	$(CC) $(CLANG_FLAGS) $(FIELD_CHECK_TOOL)
	$(CC) $(CLANG_FLAGS) $(CHECKER_HASH_TEST)
	$(CC) $(CLANG_FLAGS) $(SLOT_TOOL)
	$(CC) $(CLANG_FLAGS) $(BUILD_TOOL)
	$(CC) $(CLANG_FLAGS) $(LOWER_TOOL) build/domain.c
	$(CC) $(CLANG_FLAGS) $(EMIT_TOOL)
	$(CC) $(CLANG_FLAGS) $(EVM_TOOL)
	$(CC) $(CLANG_FLAGS) -Ivendor/sqlite probe/sqlite-probe.c
	$(CC) $(CLANG_FLAGS) -Ivendor/sqlite -Ibuild $(DB_TOOL) build/domain.c
	$(CC) $(CLANG_FLAGS) $(CHECKER_TOOL)
	$(CC) $(CLANG_FLAGS) test/evmscantool.c
	$(CC) $(CLANG_FLAGS) test/notraptool.c
	$(CC) $(CLANG_FLAGS) test/esmtool.c

check: build/langc build/asmtool build/fronttool build/runtool build/timetool build/lawtool build/slottool build/buildtool build/lowertool build/evmtool build/emittool build/pathtool build/probe/sqlite-probe check-clang build/dbtool build/evmscantool build/notraptool build/esmtool build/fieldtool build/cirtool build/sattool build/checkerhashcheck build/rvchecktool build/rvtool
	sh test/gate.sh
	build/rvchecktool
	sh test/run.sh
	sh test/asm.sh
	sh test/build.sh
	sh test/dispatch.sh
	sh test/evm.sh
	sh test/mock.sh
	sh test/diff.sh
	sh test/review.sh
	build/fronttool
	build/runtool
	build/buildtool
	build/lowertool
	build/emittool
	build/evmtool
	build/pathtool
	build/timetool
	build/lawtool
	build/fieldtool
	build/checkerhashcheck
	sh test/notrap.sh
	sh test/wasm.sh
	sh test/esmtool.sh
	sh test/esm.sh
	sh test/grid4.sh
	@case "$(ERRAND_LANGC)" in */*) [ -f "$(ERRAND_LANGC)" ] && [ -x "$(ERRAND_LANGC)" ] ;; *) command -v "$(ERRAND_LANGC)" >/dev/null 2>&1 ;; esac || { printf 'FAIL circuit gate: ERRAND_LANGC not found: %s\n' "$(ERRAND_LANGC)" >&2; exit 1; }
	$(ERRAND_LANGC) run test/errand/circuit.lang main
	$(ERRAND_LANGC) run test/errand/riscv.lang main

clean:
	rm -rf build
