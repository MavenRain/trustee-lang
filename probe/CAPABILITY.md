# Host capability probe: tcc-evm-contract

Date: 2026-12-07. Host tree: `/Users/oobi/Documents/trustee-lang` at
`24b3833` (tree `73d8bceb9222e0ceb3599413167d0ebbb066faa3`), read only; the
uncommitted S1 files (`docs/PLAN.md`, `Makefile`, `test/gate.sh`,
`probe/sqlite-probe.c`, `vendor/sqlite/*`) were present on disk. Driver:
`build/langc` (built 2026-12-07; `make -C R -q build/langc` gave 0, L15-16).
Other work loaded the machine (load average 16.05 at start, 20.85 at end,
L2 and L536), so each wall time is an upper bound.

S2 status (2026-12-08): this file records the seed kit at `24b3833`. Slice
S2 changed three probe facts (consequences 2, 3 and 4 at the end of this
file). `Path` replaces `Eq` (section 9, `Q-S2-2`). The front end has no
trap: `natAdd`, `natMul`, `u256Add`, `u256Mul` and `u256Div` take a witness,
and `eval` does not print `trap` or `EVAL_OVERFLOW` (sections 1 and 4).
`EVAL_FUEL` and `EVAL_DEPTH` are host tool limits (sections 3 and 6,
`Q-S2-1`). The EVM `Trap()` block stays as a defense until S4 (`Q-S2-3`).

To run the probe again: `zsh -f /Users/oobi/Documents/trustee-lang-work/s1/probe/probe.sh`
(outside the repo; the log is `trustee-lang-work/s1/probe/probe.log`, cited
below as `Ln`). Each step runs under `probe/guard.py --rss-mb 4096
--timeout 120`, which stops a command above 4096 MB resident memory or above
120 s. The probe writes only below `trustee-lang-work/s1/probe`. The largest
process in the probe used 431.6 MB (the `eval-fuel` step, L537); without
that step, the peak was 28.6 MB (geth `evm` in step `evm100`, L538).

Tools recorded at L12-14: `tcc version 0.9.28rc 2026-09-04 mob@0fb54300
(AArch64 Darwin)`, `Apple clang version 21.0.0 (clang-2100.0.123.102)`, and
`evm version 1.14.12-stable` (go-ethereum).

## Questions

Each host must answer these questions. Each answer is one numbered section
below. An answer sets the status of a former in `formers/tcc-evm-contract.md`.

| Question | Section | Formers |
|---|---|---|
| Which commands check a file, print a normal form, build and run? | 1 | all |
| Does the host take several files, or must the driver join them? | 2 | all |
| Which recursion does the host accept, and how does it refuse the rest? | 3 | F6, F7 |
| Which `Nat` primitives exist? Does `Nat` have an eliminator? | 4 | F6, F7 |
| How does a result leave the host? | 5 | target |
| What do check and build cost (time and resident memory) at N = 100 and N = 1000? | 6 | all |
| Can a family take a parameter? Can a constructor of such a family appear in a term? | 7 | F4, F12, F15 |
| Can a program project a Sigma? Does the kernel accept Sigma eta? | 8 | F11 |
| How does a program use equality: transport, cong, an index type? | 9 | F12, F13 |
| How does the host report an axiom? | 10 | R2 |

## 1. Commands

| Job | Command | Result |
| --- | --- | --- |
| Check | `build/langc check FILE` | `ok`, exit 0 on all 19 `examples/*.lang` (L27-102); a refusal gives exit 1 and `langc: CODE: ...` |
| Print normal form | `build/langc eval FILE NAME [ARGS...]` | Value, exit 0 (`square 7` gives `49`, L103-106); trap prints `trap` + `EVAL_OVERFLOW` and exits 0 (L107-111); missing argument gives `EVAL_ARGS`, exit 2 (L112-115) |
| Run script | `build/langc run PROG SCRIPT` | Runs contract calls on `init` (`examples/contract.lang` + `test/run/basic.script`, exit 0, 411 bytes, L116-121) |
| ABI | `build/langc abi PROG [--text]` | Solidity JSON ABI by default (exit 0, 620 bytes, L130-135); selector and signature lines with `--text` (exit 0, 218 bytes, L136-141) |
| Build | `build/langc build PROG [-o OUT] [--runtime]` | One line of lowercase hex EVM creation code (566 bytes = 1133 hex+newline bytes for `examples/contract.lang`, L146-148, L522) or runtime code with `--runtime` (542 bytes = 1085 chars for `contract.lang`, 37 bytes = 75 chars for `storage.lang`, L149-157, L523-525). A program without `state` and `init` refuses with `REFUSE_LOWER`, exit 1 (`examples/entries.lang`, L142-145) |
| Run EVM | `evm run --create --dump --code HEX` and `evm run --code RT --input DATA` | Executes bytecode under geth `evm` 1.14.12-stable (`contract.hex` deploy exit 0, L158-165; `storage.hex` deploy exit 0, L166-173; view call `evm100` returns `0x...0064`, L455-458) |

- No arguments: `USAGE`, exit 2; the usage lists `check`, `eval`, `run`,
  `ir`, `abi` and `build` (L17-26).
- `build/langc ir PROG` exits 1 with `langc: PLANNED: -: the ir command is
  not built yet (target evm)` (L122-129).
- Not in this host (each `USAGE`, exit 2): `check --json` (L174), `--kit`
  (L184), `explain` (L194), `sim` (L204), `add` (L214). There are no
  database, formatter, MCP, Wasm, ESM, circuit or ELF verbs yet.
- Not probed: `evm transition` (t8n), `evm statetest` and `anvil` (the kit
  gate uses `evm run`, `docs/host/CAPABILITY.md`).

## 2. Several files

No. Two files give `USAGE` `too many arguments`, exit 2 (L224). `import
domain` gives `PARSE_EXPECT`, exit 1 (L234). Domain names need no import
(`def c : Color := red` checks, L242). A single-file driver must join inputs
into one file; from slice S3, definitions live in the SQLite codebase
database (`docs/PLAN.md` section 3).

## 3. Recursion and totality

Only `fold` and `unfold` recurse. `langc check` refuses the rest with
`REFUSE_REC` (kit rule R3), exit 1:

- `test/check/rec.lang`: `langc: REFUSE_REC: loop: def rec is refused (rule R3); use fold or unfold` (L246).
- `test/check/self.lang`: `langc: REFUSE_REC: loop: loop is this definition or a later one; ...` (L250).
- `test/check/later.lang`: `langc: REFUSE_REC: early: late is this definition or a later one; ...` (L254).

`fold` over `Nat` checks and evaluates (`three` = 3, L300). The evaluator
stops at 20,000,000 steps (`EVAL_FUEL`, exit 1, 1.401 s, 431.6 MB peak RSS
on `square 4294967296`, L258) and at nesting depth 2000 (`EVAL_DEPTH`, exit
1, on `chain1000.lang` `d1000`, L463).

## 4. Nat

`Nat` is a core 64-bit unsigned integer type (u64). Primitives: `natAdd`,
`natSub`, `natMul` (`Nat -> Nat -> Nat`), `natEq`, `natLe` (`-> Flag`), and
`toU256` (`Nat -> U256`).

- `natSub 4 9` saturates at 0 (L262). The literal `2^64 - 1`
  (`18446744073709551615`) evaluates (L266); `2^64` (`18446744073709551616`)
  gives `LEX_NAT_RANGE`, exit 1 (L316).
- `natAdd` and `natMul` trap on u64 overflow: `eval` prints `trap` on
  stdout, `langc: EVAL_OVERFLOW: NAME: ...` on stderr, and exits 0 (L274,
  L287). `def sum : Option Nat := natAdd 2 3` gives `TYPE_MISMATCH` (L279).
  The edge `4294967295 * 4294967297 = 2^64 - 1` succeeds (L292).
- Traps are lazy in `eval`: `flagIf flagYes 1 (natAdd max 1)` gives `1`
  (L296).
- The eliminator is `fold` (L300). `natDiv`, `natMod` and `natRec` are
  `NAME_UNKNOWN`, exit 1 (L304, L308, L312).
- The kit also provides `U256` (256-bit unsigned, `0u` to `2^256 - 1` `u`)
  and `Addr` (160-bit `0x` + 40 hex digits). `wMax` evaluates to `2^256 - 1`
  (L320), and `wOwner` evaluates to `0x...00ff` (L334). `u256Add`, `u256Mul`
  overflow and `u256Div` by 0 trap in `eval` (L324, L329) and emit `Trap()`
  (`0xae96083a`) on EVM. The largest value that can leave the host is
  `2^256 - 1` as a `U256` word (`2^64 - 1` for `Nat`).

## 5. How a result leaves the host

- Printed text: `eval` (normal form), `run` (call transcript, effects, final
  state), `abi --text` (selectors and topics).
- JSON: `abi` (Solidity JSON ABI array).
- EVM bytecode: `build [-o OUT] [--runtime]` writes one line of lowercase
  hex to stdout or `OUT`, run by geth `evm run`.
- Not present in the seed kit: `check --json`, Wasm, JS ES module,
  PLONKish/AIR, RISC-V ELF, zkml Circuit IR, EVM verifier bytecode and the
  SQLite codebase database (probed separately below).

## 6. Cost

Two input families were measured under `probe/guard.py`:

1. **Dependent chain** (`chainN.lang`: `def d0 : Nat := 0`, `def dI : Nat :=
   natAdd dJ 1`; `contractN.lang`: same chain inside a contract with view
   `readTop` returning `natAdd (v s) dN`).
2. **Flat contract** (`flatN.lang`: a contract with `N` independent
   definitions `def fI : Nat := natAdd I 1` and view `readTop` returning
   `natAdd (v s) fN`).

Each cell gives wall time and peak resident memory (`max(peak_polled_mb,
peak_child_mb)`).

| Step (input) | N = 100 | N = 1000 |
| --- | --- | --- |
| Check (`chainN`) | 0.031 s, 2.4 MB (L432) | 0.221 s, 6.9 MB (L459) |
| Check (`contractN`) | 0.028 s, 2.4 MB (L440) | 0.045 s, 6.8 MB (L467) |
| Check (`flatN`) | 0.068 s, 2.4 MB (L479) | 0.025 s, 6.7 MB (L495) |
| Build (`contractN`) | 0.031 s, 3.0 MB, 207 B hex (L444, L526) | `EVAL_DEPTH` exit 1, 0.048 s, 8.2 MB (L471) |
| Build (`flatN --runtime`) | 0.030 s, 2.5 MB, 169 B hex (L483, L527) | 0.028 s, 7.3 MB, 171 B hex (L499, L528) |
| Run (`chainN` `eval`) | 0.027 s, 2.6 MB, `100` (L436) | `EVAL_DEPTH` exit 1, 0.055 s, 8.2 MB (L463) |
| Run (`contractN` `langc run` / `evm`) | `run` 0.026 s, 2.7 MB, `100` (L450); `evm` 0.429 s, 28.6 MB, `0x..64` (L455) | `run` `EVAL_DEPTH` exit 1, 0.133 s, 7.9 MB (L475) |
| Run (`flatN` `langc run` / `evm`) | `run` 0.028 s, 3.4 MB, `101` (L486); `evm` 0.060 s, 26.5 MB, `0x..65` (L491) | `run` 0.027 s, 6.3 MB, `1001` (L502); `evm` 0.053 s, 28.4 MB, `0x..03e9` (L507) |

Because `langc build` normalizes `readTop` with the evaluator, a 1000-deep
definition chain hits the 2000-level nesting cap (`EVAL_DEPTH`) in `eval`,
`build` and `run`, while `check` succeeds in 0.045 s and 6.8 MB. A flat
1000-definition contract checks, builds, runs in `langc run` and executes in
geth `evm` cleanly (peak 7.3 MB in `langc`, 28.4 MB in `evm`).

## 7. Parametric families

A program cannot declare a family: `test/check/data.lang` and
`in/box.lang` (`family Box (A : Type 0)`) both fail with `REFUSE_DATA`,
exit 1 (L338, L342). Only `domain/domain.lang` can declare a family.

- Indexed family in shipped domain (`family Lot (size : Nat)`): `eval
  examples/inventory.lang lot` prints `makeLot 3 250` (L346); `in/lot-noidx.lang`
  (`makeLot 250`) gives `TYPE_ARITY` (L350); `in/lot-wrong.lang` (`Lot 4 :=
  makeLot 3 250`) gives `TYPE_MISMATCH` (L354); `in/lot-fun.lang`
  (`(n : Nat) -> (l : Lot n) -> Nat`) checks (L358).
- Type-parameter family: `Wrap` is `NAME_UNKNOWN` in the base kit (L362).
  In a temporary kit copy (`trustee-lang-work/s1/probe/kit`) with `family
  Wrap (A : Type 0) := wrap (unwrap : A)` appended to `domain/domain.lang`,
  `make -j 2 build/langc` succeeds (0.384 s, 11.7 MB, L366), `in/wrap-arg.lang`
  (`wrap Nat 3`) checks and evaluates to `wrap Nat 3` (L376, L384), and
  `in/wrap-noarg.lang` (`wrap 3`) gives `TYPE_ARITY` (L380). The constructor
  takes the type parameter first.

## 8. Sigma projection and eta

- `examples/sigma.lang`: `eval offered` gives `1200` (L388); `eval offer`
  gives `pack 1200 refl` (L392).
- `in/proj.lang`: `witness s0` and `payload s0` check (L396); `eval w` gives
  `1200` (L400).
- `in/dot.lang` (`s0.1`) and `in/pat.lang` (`(n, p)`) fail in the lexer with
  `LEX_CHAR`, exit 1 (L404, L408).
- `in/eta.lang`: `pack (witness s) (payload s)` is definitionally equal to
  `s` by `refl` (L412).

## 9. Equality

`Eq`, `refl`, `symm`, `trans`, `transport` and `cong` are core names.
`examples/equality.lang` checks (L39) and `eval moved` prints `fun P => fun
u => u` (L416). `in/eq-types.lang` checks `refl` at `Eq Flag`, `Eq Color`,
`Eq Item` and `Eq U256` (L420): one `Eq` serves every index type. `in/path.lang`
gives `NAME_UNKNOWN: p: unknown name Path` (L424).

## 10. Axiom detection

No command lists axioms because a program cannot declare an axiom:
`test/check/axiom.lang` exits 1 with `langc: REFUSE_AXIOM: magic: an axiom
has no proof (rule R2)` (L428). A file without axioms (`in/one.lang`) prints
`ok`, exit 0 (L238).

## SQLite amalgamation probe (S1)

`probe/sqlite-probe.c` tests compiling the vendored SQLite amalgamation
(`vendor/sqlite/`, copied verbatim from `notary-lang` `2f8bab8`, pinned in
`vendor/sqlite/PIN`) with TinyCC and opening a fresh `trustee.db` under the
5-table schema of `docs/PLAN.md` section 3 (`defs`, `refs`, `names`,
`checks` with 32-byte `checker_hash` in the primary key, `txlog`) with
`PRAGMA foreign_keys = ON`.

- **SQLite version**: `3.54.1` (`sqlite-amalgamation-3540100.zip`).
- **TinyCC flags**: `-DSQLITE_THREADSAFE=0 -DSQLITE_OMIT_LOAD_EXTENSION
  -DSQLITE_DQS=0 -DSQLITE_DEFAULT_MEMSTATUS=0 -DSQLITE_DISABLE_INTRINSIC`.
- **Commands and guard measurements** (`probe.log` L511-520, L533-534):
  - Compile `sqlite3.o`: `tcc <flags> -c -o OUT/sqlite3.o vendor/sqlite/sqlite3.c`
    -> exit 0, 0.234 s, 14.4 MB peak RSS, `2,135,849` bytes.
  - Link `sqlite-probe`: `tcc -std=c99 -Wall -Werror -Isrc -Ivendor/sqlite -o OUT/sqlite-probe probe/sqlite-probe.c OUT/sqlite3.o`
    -> exit 0, 0.130 s, 15.4 MB peak RSS, `1,690,256` bytes.
  - Run `sqlite-probe`: `OUT/sqlite-probe OUT/trustee.db`
    -> exit 0, 0.420 s, 4.4 MB peak RSS.
  - Output line: `PROBE OK sqlite 3.54.1 tables 5 defs 1 foreign_keys 1`.
- **Makefile target and gate**: `make -C R probe-sqlite` (logged without
  `time` in `trustee-lang-work/s1/s1-probe-sqlite-bare.log`) exits 0 and
  prints `PROBE OK sqlite 3.54.1 tables 5 defs 1 foreign_keys 1`. Both
  `Makefile` (`probe-sqlite`) and `test/gate.sh` (`sqlite:` row) require
  exit 0 and `foreign_keys 1`. `make -C R check-clang` verifies
  `probe/sqlite-probe.c` under `clang -std=c99 -Wall -Wextra -Wswitch-enum
  -Werror`.
- **Controls verified inside `sqlite-probe`**: `PRAGMA foreign_keys = ON`
  read-back equals 1; `defs` rejects a 31-byte blob hash, a 32-char text
  hash and a 32-char text `type_hash`; `checks` rejects a dangling `hash`
  foreign key (`SQLITE_CONSTRAINT_FOREIGNKEY`) and a 31-byte `checker_hash`
  (`SQLITE_CONSTRAINT_CHECK`), and accepts a valid 32-byte `checker_hash`
  row.

## Consequences for M0

1. A program is one file and `langc` takes one path (section 2). Slice S3
   makes the SQLite codebase database (`trustee.db`) the primary unit while
   `langc add FILE` keeps one-file input.
2. `natAdd`, `natMul`, `u256Add`, `u256Mul`, `u256Div` and lazy trap flags
   are trap sites, and EVM lowering emits `Trap()` `0xae96083a` and empty
   `REVERT` (sections 1 and 4). Slices S2 and S4 remove all trap paths per
   S1-1 and S1-9 (`docs/PLAN.md` section 2).
3. The evaluator enforces a 20,000,000-step limit (`EVAL_FUEL`) and a
   2000-level nesting cap (`EVAL_DEPTH`, hit by `chain1000` in `eval`,
   `build` and `run`, sections 3 and 6). Slice S2 rules how PLAN R1 classifies
   these host limits (`SPEC.md` O13).
4. The seed kit has `Eq` and no `Path` (section 9). Slice S2 ports the
   `notary-lang` S2 Cubical TT kernel (`S1-7`, `SPEC.md` O14).
5. A program cannot declare a family; only `domain/domain.lang` or core C
   can (section 7). Every retainer and governance type of `SPEC.md` section
   5 must live in core C or `domain/domain.lang` (`SPEC.md` O15).
6. `Nat` is u64 and `U256` is 256-bit unsigned (section 4). `Time` fits in
   `Nat`, `Amount` fits in `U256`, and BN254 scalar field Fr elements fit in
   one 256-bit EVM word (`MULMOD`/`ADDMOD`) and 4 u64 limbs in C.
7. `langc ir` is `PLANNED`, and the seed kit lacks the database, agent,
   multi-target, proof and governance verbs (sections 1 and 5). Slices S3 to
   S12 add them.
8. SQLite `3.54.1` compiles cleanly in one TinyCC job (0.234 s, 14.4 MB)
   with `-DSQLITE_DISABLE_INTRINSIC` and enforces `PRAGMA foreign_keys = ON`
   and `checks.checker_hash` (SQLite section). Slice S3 builds `src/db/` on
   this vendored amalgamation.

## SQLite codebase database (S3)

S3 is done. From S3 U2, `probe/sqlite-probe.c` and `src/db/db.c` use one
DDL text (`src/db/schema.h`) with 6 tables: `defs`, `refs`, `unfolds`,
`names`, `checks` and `txlog`. The probe line is `PROBE OK sqlite 3.54.1
tables 6 defs 1 foreign_keys 1`. The `checks` key is `(hash, kind)`, and
`checker_hash` is a 32-byte column with a CHECK, so a re-check under a new
checker replaces the row. `txlog` has a nullable `gov_proof` column for S8.
The S1 text above records the 5-table probe of S1.

- `build/langc` links the same TinyCC-built `build/probe/sqlite3.o` and
  adds the verbs `add`, `export`, `rename` and `query` (`--db PATH`).
- `build/checkerhashtool` writes `build/checker_hash.h` at build time.
- `build/dbtool` runs the database step files; `test/gate.sh` gives `db: 61
  checks`.
