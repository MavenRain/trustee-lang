# trustee-lang plan

This file holds the rulings, the reading of the no-trap rule on the
tcc-evm-contract kit, the codebase database, the type formers, the base
signature, the governance design, the targets, the agent surface, the slices
and the open questions. `design/DESIGN.md` is the only source of the
rulings. Slices S0 to S4 are built today: the seed kit, the S1
probe and rulings, the S2 Cubical TT front end with core and evaluator trap
removal, the S3 SQLite codebase database, and the S4 retainer base signature
and trap-free EVM lowering. S1 ruled the
open questions of section 10 (section 1, "The S1 rulings"). A row that still
says "reading" is the working reading: no S1 ruling changed it.

## 1. Rulings

- R1 (no trap). "First, the language should not allow a program to 'trap' or
  surface an exception." (`DESIGN.md`, section 2.)
- R2 (type formers). "For type constructors/higher-kinded types, admit only
  cell monads and their duals as represented computationally by Cubical Type
  Theory." (`DESIGN.md`, section 2.)
- R3 (codebase database). The codebase is a database of typed, resolved,
  checked definitions in one portable single-file database like Turso
  (`DESIGN.md`, section 3):
  - R3a (content addressing and names). Each definition is identified by a
    hash of its syntax tree, with every reference replaced by the hash of
    its target and every inferred type resolved and stored. Names are
    metadata: a namespace maps names to hashes, and the definition at a
    given hash never changes. A rename repoints a name in constant time
    regardless of the number of callers.
  - R3b (text as input, checked once). Agents write text as an input format,
    like Unison scratch files. The compiler parses and checks it once and
    adds passing definitions to the database. No agent or runner repeats
    that work unless the checker itself changes (key stored check results by
    a checker version hash).
  - R3c (updates and type changes). Changing a function adds a new
    definition and repoints its name. If the new version has the same type,
    dependents are rehashed without repeating their type checks, and
    affected tests, contracts and proofs must still pass before commit. If
    its type changes (including an inferred return type that shifts because
    the body changed), the commit blocks until every affected dependent is
    updated and checked.
  - R3d (atomicity, faults and queries). Before and after a transaction, the
    codebase is typed, resolved and checked; no reader ever sees a state in
    between. When a transaction fails, the compiler names the exact
    definition, contract or type constraint at fault, with further detail
    available on demand. Agents query the database for callers, types,
    dependents and existing definitions with a matching signature.
  - R3e (database engine). The SQLite amalgamation in C, built by TinyCC
    (port of upstream S3 plus the `errand-lang` queries). Turso reads
    the SQLite file format; the Turso engine is Rust, so a TinyCC host
    cannot build it.
- R4 (base types and operations). Admit only what is necessary to implement
  programs like those admitted in `retainer-lang` (`DESIGN.md`, section 1;
  `retainer-lang` `SPEC.md`). Admitted: `Time`, `Amount` (cancellative
  commutative monoid), `Rate`, `Window`, `Auth`, `Dispute`, `Policy = Rate x
  Window x Auth x Dispute`, `Engagement` (`client`, `firm`, `token`,
  `scopeHash`, `window`, `countersignedAt`, `cancelledAt`, `policy`), the
  book (`funded`, `withdrawn`, lazy checkpoint `history` and `cursor`;
  derived `earned`, `recognized`, `withdrawable`, `unearned`); operations
  `rateAt`, `earned`, `recognized`, `unearned`, `withdrawable`, `open`,
  `countersign`, `fund`, `settle` (one meaning for scheduled push,
  pre-authorized pull and stream withdraw), `cancel`, `dispute`, `close` and
  `amend`; EVM carriers (`Addr`, `U256`, 32-byte hash, ERC-20 transfer,
  events). NOT admitted: `members`, `decisions`, `Ballot`, `Tally`,
  constitution, `ChoiceRule`, `policyOf` and the left Kan extension
  aggregation (`Aggregation`, `Gov`, `GovPi`, `IsSelfConstitutingPolicy`,
  `regime`, `cast`). R5 replaces them.
- R5 (governance). In `retainer-lang`, `amend` is `Gov` (aggregation of
  ballots). In `trustee-lang`, `amend` is the proven output of an autonomous
  governor: an LLM whose on-disk presence does not exceed 3 GB, using
  genetic algorithms for every future amendment and providing ZK proofs of
  its governance (`DESIGN.md`, section 1). Fixed rules:
  1. No proof, no amendment: the policy stays at the last proven one (this
     replaces the "no aggregation" regime).
  2. No amendment and no dispute rewrites recognized revenue; an amendment
     changes the future rate only.
  3. The genetic algorithm is deterministic and bounded (port upstream
     S9 `Q-S9-3`).
  4. Proof statement: public inputs are model commitment, prior policy or
     root hash, seed and new hash; it asserts that the winner is the output
     of the fixed genetic algorithm with scores from the committed model,
     and that the winner is admissible (type-checks and laws hold).
- R6 (host). TinyCC. PIN: `tcc 0.9.28rc 2026-09-04 mob@0fb54300`. Kit:
  `lang-template` `hosts/tcc-evm-contract` at `5265a2a`. `langc` (checker,
  evaluator, database, `langc mcp`) is a TinyCC-built C program, not a
  compilation target.
- T1 (run targets). EVM bytecode, Wasm module and JS ES module (`DESIGN.md`,
  section 5, Q1). Not picked: Native via TinyCC, portable C99 source. There
  is no `--native` and no `--c99`; `langc eval` is the reference evaluator
  of the differential gate.
- T2 (proof forms emitted directly from checked definitions). PLONKish/AIR
  circuits, RISC-V zkVM ELF, zkml Circuit IR (the scorer forward pass) and
  EVM verifier bytecode (on-chain check of a governance proof before `amend`)
  (`DESIGN.md`, section 5, Q2).
- T3 (name). `trustee-lang` (`DESIGN.md`, section 5, Q3).
- A1 (agent adoption). Every item of `DESIGN.md` section 4 is a deliverable.
  Section 8 maps each item to a file and a slice.

### The S1 rulings

The USER answered `Q-S1-1` to `Q-S1-11` and the follow-up `Q-S1-12` on
2026-12-07 in four dialogs. Each quoted label is the USER pick, verbatim.

- S1-1 (`Q-S1-1`, R1). "REVERT with typed code (Recommended)". A `REVERT`
  that carries the typed refusal code and leaves state unchanged is the EVM
  encoding of the refusal arm. It is permitted only at the entry boundary.
  There is no `INVALID`, no `Panic` and no untyped `REVERT`.
- S1-2 (`Q-S1-2`, R5). "One mechanism: DB transaction (Recommended)". An
  amendment is a candidate database transaction (R3) that repoints a name. A
  contract policy amendment is the case where the name is the contract
  policy. One proof statement covers both.
- S1-3 (`Q-S1-3`, R5). "No amend until full proof". This is not the
  recommended answer. The `amend` entry stays closed until a full proof of
  the model inference exists. The policy stays at the last proven one until
  then. Reading of "full" (not ruled): the proof constrains each `infer`
  call (`NMOD` v1) and each `score` call (`SCORER` v1) of the genetic
  algorithm run, together with the model commitment, the genetic algorithm
  and the admission of the winner.
- S1-4 (`Q-S1-4`, T2). "Prover in C in this repo". This is not the
  recommended answer. The prover is a C program in this repo, built by
  TinyCC. There is no external prover and no prover pin.
- S1-5 (`Q-S1-5`, R5, R6). "Integer C99 NMOD, 3e9 B (Recommended)". Pure
  integer C99 `NMOD` v1 (at most `3,000,000,000` bytes, `int8` weights,
  `int32` scales, peak memory at most `4,000,000,000` bytes) plus `SCORER`
  v1 (at most `4306` bytes), compiled by TinyCC.
- S1-6 (`Q-S1-6`, A1). "Private; outward steps wait (Recommended)". The
  repo stays private. The slices prepare all in-tree files, a local x402
  server and the specs. Each outward step and the public flip waits for an
  explicit USER action or go-ahead. The account-wide
  `MavenRain/.github/FUNDING.yml` stays active.
- S1-7 (`Q-S1-7`, R2). Port the upstream S2 kernel.
- S1-8 (`Q-S1-8`, R3). "Poseidon2 over BN254 Fr (Recommended)". 32-byte BE,
  version element 1, as in upstream S3.
- S1-9 (`Q-S1-9`, R1). "Static obligations (Recommended)". One canonical
  form per operation with static no-overflow and nonzero-divisor obligations
  (`AddFits`, `MulFits`, nonzero `den`). The checker discharges them or the
  program proves them. There is no runtime check and no runtime refusal.
- S1-10 (`Q-S1-10`, T2). "RV64IM ELF64, SP1 v6.3.1 (Recommended)". Static
  RV64IM ELF64 with 6 pinned syscalls (port of upstream S8).
- S1-11 (`Q-S1-11`). "S0 to S13 as planned (Recommended)".
- S1-12 (`Q-S1-12`, T2, follow-up to S1-4). The USER picked no label and
  gave this text: "Please find and choose a post-quantum eligible proof
  system." The choice below was made for the USER on 2026-12-07. The USER
  can overrule it. The proof system is a transparent hash-based STARK:
  - Constraint form: the single constraint IR of S6 over the BN254 scalar
    field Fr (2-adicity 28). This is the field of the PLONKish printer and
    of the Poseidon2 definition hash (S1-8). Only the field is used. The
    BN254 curve is not used.
  - Low-degree test: FRI on a Reed-Solomon code. Use a proximity threshold
    below the Johnson bound and choose the query count from the resulting
    concrete soundness bound. Counterexamples to the up-to-capacity
    proximity-gap conjecture appear in ePrint 2025/2046 and ePrint 2026/782.
  - Commitments and Fiat-Shamir: Keccak-256 Merkle trees with full 32-byte
    digests. The kit has `src/keccak.c`, and the EVM has the `KECCAK256`
    opcode.
  - No trusted setup, no elliptic curve and no pairing. The verifier
    bytecode uses `KECCAK256`, `MULMOD` and `ADDMOD`. It can use the modular
    exponentiation precompile `0x05` for an inverse. It does not use the
    BN254 precompiles `0x06`, `0x07` and `0x08`.
  - Post-quantum soundness depends on the Reed-Solomon proximity bound,
    the concrete FRI parameters, and the analysis of the Fiat-Shamir
    transcript with Keccak-256 instantiating a quantum random oracle.
    Collision resistance covers the binding of Merkle commitments.
    See [Fiat-Shamir Security of FRI and Related SNARKs](https://eprint.iacr.org/2023/1071).
  - Why a 254-bit field: one EVM word holds one field element, so one field
    multiplication is one `MULMOD`. A 31-bit or 64-bit field needs
    extension-field arithmetic in the verifier (a 2026 report on a WHIR EVM
    verifier over a 31-bit field puts that at about two orders of magnitude
    above `MULMOD`; not measured here). Definition hashes (S1-8) open in the
    circuit without non-native arithmetic.
  - Not chosen: WHIR (same hash-based family and fewer queries; reports give
    1.9M to 5.6M gas for EVM verifiers of a 2^22 opening at 100 bits; newer
    and less deployed; it can replace FRI later behind the same constraint
    form), lattice-based systems (no EVM verifier precedent found), Ligero
    and Brakedown (large proofs in calldata).
  - Not known today, measured in S10: proof size, verifier gas, prover time
    and prover peak RSS (limit 4 GB).

## 2. The reading of R1 on the tcc-evm-contract kit

Port the upstream / `bylaw-lang` reading: total functions, structural
recursion, total arithmetic, total indexing, and partial results as `Option`
or `Sum` values (reading).

New for the EVM (reading): each contract entry is a total function to a sum
of a typed refusal and a result. Emitted bytecode has no `INVALID` (`0xfe`),
no `Panic` and no unbounded loop. `Out` (`pay`/`pull`) effects lower to
`IR_STMT_CALL` after `SSTORE`s and map failed ERC-20 calls to boundary refusal
`TOKEN_CALL` (`Refusal(4)`), rolling back state writes. Each entry has a static gas bound that `langc` prints in
the ABI JSON. Running out of gas is a host limit, in the same class as
memory exhaustion (like `EVAL_FUEL` and `EVAL_DEPTH` in `langc eval`, ruled
host limits in upstream S2 `Q-S2-3`). The EVM encoding of the refusal
arm is a `REVERT` that carries the typed refusal code and leaves state
unchanged, permitted only at the entry boundary (S1-1).

The `tcc-evm-contract` seed kit has trap paths today (already zero `INVALID`
`0xfe` opcodes, but traps lower to `REVERT` with the 4-byte `Trap()`
selector `0xae96083a` or empty `REVERT`). Paths found by `rg -n -i trap src
test`:

| File | Current trap path in seed kit | Slice to type or remove |
|---|---|---|
| `src/front/u256.h`, `src/front/u256.c` | `u256_add` overflow, `u256_mul` overflow and `u256_div` by 0 return 0 to signal a trap | S2 |
| `src/front/core.h`, `src/front/eval.c` | `CORE_TRAP`, `VAL_TRAP`, `SCRUT_TRAP`, `nat_add`/`nat_mul` (`>= 2^64`), `u256Add`/`u256Mul` (`>= 2^256`), `u256Div` by 0, strict trap propagation, `"trap"` print | S2 |
| `src/front/check.c` | `print_result` prints `trap` + `EVAL_OVERFLOW`; `has_trap` rejects trapping `init` (`RUN_INIT`) and reverts trapping calls and views | S2 |
| `src/ir.h`, `src/lower.c` | `IR_OP_DIV`, `IR_OP_ADD64`, `IR_OP_MUL64`, `IR_OP_ADD_TRAP`, `IR_OP_MUL_TRAP`, `IR_STMT_TRAP`, `IR_STMT_SWITCH` out-of-range trap, stored-list `lower_fold` (`IR_OP_ADD64` counter + `expr_may_trap`/`block_may_trap`/`must_trap`), trapping `lower_view`, trap-before-`SSTORE` ordering | S4 |
| `src/evm.h`, `src/evm.c` | `Emit.trap`, overflow/div-by-0 jump guards, shared `Trap()` `REVERT` (`0xae96083a`), untyped empty `REVERT` on `IR_STMT_REVERT`, bad calldata, nonzero `CALLVALUE`, dirty high bits and failed ERC-20 `CALL` | S4 |
| `test/eval/expect.txt`, `test/gate.sh` | Eval overflow and div-by-0 rows expecting `=> trap` and `EVAL_OVERFLOW` | S2 |
| `test/asm.sh`, `test/asmtool.c`, `test/build.sh`, `test/buildtool.c`, `test/dispatch.sh`, `test/emittool.c`, `test/evm.sh`, `test/evmchain.sh`, `test/lowertool.c`, `test/run/basic.{script,out}`, `test/run/lists.{script,out}`, `test/run/residuals.out` | Tests for `Trap()` selector `0xae96083a`, `IR_STMT_TRAP`, stored-list fold trap handling and trapping views (note: `test/review.sh` line 5 is POSIX shell cleanup `trap`, not a language trap) | S4 |

S2 status (2026-12-08): the S2 rows above are done. `Q-S2-3` ("Minimal
bridge in S2") also moved a part of the `src/lower.c` row into S2:
`src/lower.c` erases each `Fits` proof argument, lowers the `addFits`,
`mulFits` and `nonZero` guards to `Option` branches (`IR_OP_ADD_CARRY`,
`IR_OP_MUL_CARRY`), and has no `expr_may_trap`, `block_may_trap` or
`must_trap`. It emits no `IR_STMT_TRAP`. The checked IR ops, `IR_STMT_TRAP`
and the shared `Trap()` block of `src/evm.c` stay as a defense until S4,
with their IR-level tests (`test/emittool.c`, `test/asmtool.c` and the
`test/build.sh` byte pin). The guest rows that expected a trap now expect
`REFUSE_TRAP` or a typed `Option` result.

S4 status (2026-12-10): all S4 rows of the trap table above are done. `src/ir.h`
and `src/lower.c` removed checked/trapping ops, `IR_STMT_TRAP`, `IR_STMT_SWITCH`
and `IR_STMT_REVERT`; `src/evm.c` removed `Emit.trap`, `Trap()` (`0xae96083a`)
and untyped empty `REVERT` in favor of one shared `Refusal(uint256)`
(`0xf9f116ec`) block and `IrRefusal` boundary codes 0 to 6; `test/emittool.c`
and `test/build.sh` test `IR_STMT_REFUSE` and `Refusal(uint256)`; and
`build/evmscantool` enforces zero `INVALID`, zero undefined Shanghai opcodes,
and zero `Trap()`/`Panic(uint256)` pushes across all built EVM contracts.

R1 also applies to each target and each base type (reading):

| # | Runtime error class | Removal |
|---|---|---|
| E-1 | EVM trap (`INVALID`, `Panic`, `Trap()` `0xae96083a`, failed ERC-20 call, trapping view, stored-list fold trap) | Total arithmetic and indexing (`Q-S1-9`), `Out` `pay`/`pull` mapped to boundary refusal `TOKEN_CALL` (`Refusal(4)`), typed refusal encoding per `Q-S1-1`, EVM opcode scan gate, static gas bound in ABI JSON. |
| E-2 | Wasm trap (`unreachable`, overflow, div-by-0, out-of-bounds memory or table) | No-trap Wasm writer (port upstream S2/S5) checked by `build/notraptool` opcode scan. |
| E-3 | Thrown exception in the JS ES module | `BigInt` words, no `throw`, total decode; static scan for `throw` and unguarded `JSON.parse` (`build/esmtool`, port upstream S5). |
| E-4 | Database I/O failure (disk full, busy lock, corrupt file) | Each database call returns a `Sum` (`Ok`, `Busy`, `Full`, `Corrupt`). Exhaustive match required (upstream S3). |
| E-5 | Unsatisfiable circuit for a well-typed input (PLONKish/AIR or zkml Circuit IR) | Witness generation is total. For S6b, `cir_check` checks the witness before output. The gate runs `build/sattool` on the JSON. |
| E-6 | Trap in the RISC-V zkVM guest | Lower checked scalars to the common IR. Keep arithmetic evidence on its branch. Check each instruction, transfer and ECALL site. The independent host checks memory, fuel, calls, public data and halt during execution. |
| E-7 | Out of memory in the LLM governor or genetic algorithm | Static model size (`<= 3,000,000,000` B), `max_tok`, `pop` and `gens` bounds; closed-form peak memory check (`<= 4,000,000,000` B, `GOV_MODEL_SIZE`, `GOV_MEM`, `GOV_LIMIT`, port upstream S9). |
| E-8 | Divergence (non-terminating loop or recursion) | Structural recursion only, bounded stored-list folds and fixed static generation count (`gens <= 64`). |

## 3. The codebase database (R3)

Reading (S1-8 rules the hash function). Ports upstream S3 (`src/db/`, SQLite amalgamation
`3.54.1` in `vendor/sqlite/`, built by TinyCC with
`-DSQLITE_DISABLE_INTRINSIC`) and adds a checker version key. Ruling
`Q-S3-1`: all of `src/db/`, `test/dbtool.c` and `test/db/*.lang` start from
upstream `215253e`; `errand-lang` `bf41526` is a read-only reference for
the test rows of `callers`, `type` and `find-by-signature`. One portable SQLite file (`trustee.db`, `--db PATH`),
`PRAGMA user_version = 1`, `PRAGMA foreign_keys = ON` verified on every open,
1000 ms busy timeout (`Busy` fault).

| Table | Rows |
|---|---|
| `defs` | `hash` (key), `kind` (`term`, `type`, `test`, `contract`, `proof`), canonical syntax tree, resolved type hash (indexed for signature lookup) |
| `refs` | `from_hash`, `to_hash`: one row for each reference |
| `unfolds` | `from_hash`, `to_hash`: one row for each definition whose body the checker forced (`Q-S3-2`) |
| `names` | `namespace`, `name`, `hash`: mutable name map; rename updates one row in O(1) time |
| `checks` | `hash`, `checker_hash`, `kind` (`typed`, `test`, `contract`, `law`), verdict, cost (key `(hash, kind)`; a re-check under a new `checker_hash` replaces the row, so no work repeats unless the checker itself changes) |
| `txlog` | one row per commit: repointed names, new hashes, counts, optional `GovProof` reference |

- Hash input: the canonical tree bytes of the checked core (encoding
  version 1, not text) with every reference replaced by its target hash and
  every inferred type resolved and stored. `langc fmt` (S11) prints the tree
  with the S3 export printer, so a change of the text form cannot move a
  hash. `checker_hash` (`Q-S3-3`) is the Poseidon2 hash of the checker
  source files (`src/front/*.[ch]`, `src/db/tree.c`, `domain/domain.lang`,
  `src/ir.h`), made at build time.  S6a also hashes `src/base/field.c`, `src/base/field.h`, `src/db/fr.c`,
  and `src/db/fr.h`, since field arithmetic is part of checking.

  Hash function: Poseidon2 over BN254 Fr, 32-byte BE, version element 1
  (S1-8).
- `langc add FILE`: parses, checks and commits in one transaction (`BEGIN
  IMMEDIATE` to `COMMIT`). Failure rolls back and prints one JSON fault
  naming the exact definition, contract or type constraint at fault; agents
  request further detail via `langc query`.
- Same-type update (`Q-S3-2`, unfold tracking): the checker records, for
  each definition, the definitions whose body it forced (`unfolds`). A
  dependent that forced no changed definition gets a rehash only (new row,
  new hash, same verdict, no checker call). A dependent that forced one is
  re-checked, and a failure refuses the commit. Affected tests, contracts
  and proofs must still pass before commit.
- Normal-form rule: a stored definition is sound at its stored normal-form
  type, so a re-check checks the exported normal-form text. After a
  re-check that keeps the hash, the old `unfolds` row stays.
- Cone re-check (`Q-S3-4`): each definition in the transitive `refs`
  closure of the added definitions must have an `ok` row for the current
  `checker_hash`. A definition without one is re-checked in the same
  transaction and its row is replaced. A failure refuses the commit with one
  JSON fault. Rows outside the closure stay.
- Type-changing update (including a shifted inferred return type): commit
  refuses until every affected dependent is updated and checked in the same
  transaction.
- `langc export DIR`: writes text views; `langc add` reads them back to the
  same hashes (gate row).
- `langc rename OLD NEW`: constant-time metadata update.
- `langc query`: `name`, `hash`, `refs`, `callers`, `dependents`, `type`,
  `find-by-signature`, `history` (one JSON object per line, all built in S3,
  exposed through `langc mcp` in S11).

## 4. The type formers (R2)

Port the `errand-lang` / upstream / `restrict-lang` reading: only cell
monads and their duals, as Cubical Type Theory computes them (reading).

- Finitary cell monads (row CM, upstream `Q-S1-3`): a `family` with a
  type parameter puts that parameter as the single field of one generator,
  and each other field is closed base data, the family at its own
  parameters, or a path in it; else `REFUSE_CELL`. Signatures are finitary.
- Data (cells): `Policy`, `Engagement`, `Book`, `Refusal`, `Genome`,
  `Population`, plus finitary containers (`Option`, `Sum`, `List`).
- Codata (cocells, final coalgebras): the earned behavior `Time -> Amount`,
  and the contract as a state machine seen through its entries and views.
  Guarded observation ensures each step terminates (E-8).
- Paths: Cubical TT paths (`Path`, `PathP`, `I`, `transp`, `hcomp` and univalence)
  express domain laws (instrument equivalence, period additivity, causality,
  custody).
- Kernel source (S1-7): port the upstream S2 Cubical TT kernel of today
  (ported from `rampart-lang` `b935f1a`).
- ZK guest surface (S6a, `Q-S6-1`, `Q-S6-3`): `Bool`, `U32`, `U64`,
  `FieldId` (`BN254`, `Goldilocks`), `F p`, `Stmt`, `Witness` and `Proof` are
  core types in C (`VIS_GUEST`), and `NonZero` also accepts `U32`, `U64` and
  `F p`. A program cannot declare a `def` or a `family` with the name of a
  guest builtin (`REFUSE_NAME`); a local binder can shadow one.

## 5. The base signature (R4, draft)

Reading. `SPEC.md` holds the full signature. Source: `retainer-lang` `SPEC.md` sections 5 to
7, plus governance types for R5.

| Group | Types | Operations and laws |
|---|---|---|
| Core scalars | `Time` (unary domain family `tzero \| tsucc (tpred : Time)` with exact O(1) 64-bit fast path in eval and bounded EVM lowering; `Q-S4-5`, `Q-S4-5a`), `Amount` (`U256`, cancellative commutative monoid), `Flag`, `Option`, `Sum`, `List` | Total arithmetic (`Q-S1-9`), compare, saturating `sub`, `min`, explicit `timeAddCap`/`timeSuccSat`/`timeAddSat` |
| Policy | `Segment` (`segFrom`, `segUntil`, `segNum`, `segDen`, `segFrom <= segUntil`, `segDen != 0`), `Mass` (`massAt`, `massAmount`), `Rate` (`rateSegments`, `rateMasses`), `Window` (`winStart`, `winEnd`, `winStart <= winEnd`), `Instrument` (`push \| pullI \| stream`; `pullI` avoids `Out.pull`), `Auth` (`authInstrument`, `authPaused`), `Dispute` (`List Nat` bps `<= 10000`), `Policy` (`Rate x Window x Auth x Dispute`), `PolicyEntry`, `PolicyHistory` | `rateAt`; policy history `(t_i, policy_i)` ordered by `t_i`; future-only updates |
| Engagement and Book | `Engagement` (`engClient`, `engFirm`, `engToken`, `engArbiter`, `engScopeHash`, `engWindow`, `engCountersignedAt`, `engCancelledAt`; no `policy` field, `Q-S4-7`), `Book` (`mkBook`: `bookFunded`, `bookWithdrawn`, `bookHistory`, `bookCursor`) | Derived `earnedAt`, `recognized = min(funded, earnedAt)`, `unearned = funded - recognized`, `withdrawable = recognized - withdrawn`; entries `open`, `countersign`, `fund`, `settle` (one meaning across `push`, `pullI` and `stream`), `cancel`, `arbitrate` (`dispute`), `close`, `amendPolicy` (`amend`) |
| Domain laws | Cubical paths over `Engagement`, `Book`, `Policy` | Instrument equivalence (`[[push]] = [[pullI]] = [[stream]]`), period additivity (`earnedAt(t2) = earnedAt(t1) + earnedSpan(t1, t2)`), custody (`withdrawn <= earnedAt`, `withdrawn <= funded`, `balance = unearned`, `disputeFirm`/`disputeClient` act on `unearned` residual only), causality (`amend` at `t*` acts on `(t*, end]` only; `REFUSE_HISTORY_WRITE`) |
| EVM carriers | `Addr`, `U256`, `Bytes32`, `Event`, `Refusal` | `Out` (`pay`/`pull`) lowered to ERC-20 `transfer`/`transferFrom` (`IR_STMT_CALL`, checks-effects-interactions; accepts `true` or empty return data with `EXTCODESIZE > 0`, else boundary refusal `TOKEN_CALL` code 4), events (`UnearnedRevenue`), storage slots, `TIMESTAMP`, `CALLER` |
| Governance (R5) | `Model`, `Prompt`, `Genome`, `Population`, `Fitness`, `Seed`, `GovProof`, `GovRefusal` | `mkModel`, `mkPrompt`, `mkGenome`, `seedFromRoot`, `infer`, `score`, `govSelect`, `govCrossover`, `govMutate`, `govEvolve`, `govProve`, `govVerify`, `govAmend` (port upstream S9) |
| ZK guest surface (S6a) | `Bool`, `U32`, `U64`, `U32AddFits`, `U32MulFits`, `U64AddFits`, `FieldId` (`BN254`, `Goldilocks`), `F p`, `NonZero` on `U32`, `U64` and `F p`, `Stmt`, `Witness`, `Proof` | `boolIf`, `boolNot`, `boolAnd`, `boolOr`, `boolXor`, `boolEq`; `u32Add`, `u32Mul`, `u32Eq`, `u32ToU64`, `u64Add`, `u64Eq` with static `fits` proofs; `fZero`, `fOne`, `fAdd`, `fSub`, `fMul`, `fNeg`, `fInv`, `fEq`, `fFromU64`; `mkStmt`, `stmtPub`, `mkWitness`, `witnessVal`, `zkProve`. `0x` hex literals of 1 to 64 digits take the expected type (`SPEC.md` section 5). 132 `Op` codes in total. |

Explicitly NOT admitted (removed from `retainer-lang` because R5 replaces
them): `members`, `decisions`, `Ballot`, `Tally`, `ChoiceRule`, `policyOf`,
constitution, `Aggregation` (left Kan extension over orbit projection),
`Gov`, `GovPi`, `IsSelfConstitutingPolicy`, `regime` (`REFUSE_BIFURCATION`),
member creation parameters, `Ballots` storage array and `cast(d)`.

## 6. Governance (R5)

Ports upstream S9 (built and verified in upstream `docs/PLAN.md`
and `docs/STATUS.md`, `Q-S9-1` to `Q-S9-4`):

- **3 GB limit and memory bound** (carried from upstream `Q-S1-11` and
  `Q-S9-2`, confirmed in `Q-S1-5`): decimal `3,000,000,000` bytes
  (`GOV_MODEL_BYTES_MAX`), paired with static closed-form peak memory cap
  `GOV_PEAK_MEM_MAX = 4,000,000,000` bytes (`peak = model + 1,048,576 +
  (4097 + max_tok) * 229,376 + pop * 16,384 + 1,048,576`), single-copy
  streaming load and disjoint arena lifetimes.
- **Model format and TinyCC scorer runtime** (carried from upstream
  S9, `Q-S1-5`): TinyCC cannot build C++, so `llama.cpp` is out. Both
  formats run in pure integer C99 (zero C++, zero `float`/`double`/libm,
  zero `__int128`) compiled by TinyCC:
  - Generator model `NMOD` v1 (`"NMOD"` 44-byte LE header, `int8` weights,
    `int32` biases and scales, llama2.c-style geometry, vocab 256, greedy
    argmax with lowest-id tie-break, static `max_tok` 1..256, exact size
    match; small KiB fixture in repo, no 3 GB weights committed).
  - Scorer `SCORER` v1 (`"NSCR"` 16-byte header, 2-layer integer ReLU MLP
    over `D_in` bag-of-bytes features, `D_in` 1..64, `H` 1..64, `<= 4306`
    bytes).
- **Genetic algorithm and refusal codes** (port upstream S9 `Q-S9-3`,
  `Q-S9-4`): structured `Genome` (`Bytes <= 4096` + target name `<= 255` B),
  static `pop` (1..32) and `gens` (1..64), `Seed` from prior policy or root
  hash via SHA-256 counter DRBG, LLM-guided `govMutate` and `govCrossover`,
  elitist argmax `govSelect` (lowest index tie-break), `GovProof`, and all 7
  codes (`GOV_MODEL_SIZE`, `GOV_MEM`, `GOV_LIMIT`, `GOV_MODEL_FMT`,
  `GOV_SCORER`, `GOV_PROOF`, `GOV_AMEND`).
- **Amendment range** (S1-2): one
  mechanism: a candidate database transaction (R3) that repoints a name,
  where a policy amendment is the case where the name is the contract
  policy.
- **Proof of inference and prover** (S1-3, S1-4, S1-12): upstream S6
  and S9 perform satisfaction checking only (`cir_check`, `build/sattool`,
  `build/govtool`), not cryptographic proof generation. `trustee-lang`
  generates and verifies a proof:
  - The `amend` entry stays closed until a full proof of the model
    inference exists (S1-3). A proof of the commitment, the genetic
    algorithm and the admission without the inference part does not open
    `amend`. The policy stays at the last proven one (R5 rule 1).
  - The prover is a C program in this repo, built by TinyCC (S1-4). There
    is no external prover and no prover pin.
  - The proof system is a transparent hash-based STARK (S1-12): FRI over
    the BN254 scalar field Fr, Keccak-256 Merkle commitments, Keccak-256
    Fiat-Shamir, no trusted setup, no elliptic curve and no pairing.
    `langc` writes the EVM verifier bytecode for it (`KECCAK256`, `MULMOD`,
    `ADDMOD`).
  - Limit: each prover run obeys the 4 GB cap per long run. The gate proves
    the run of a small fixture model in full. `langc` emits zkml Circuit IR
    for any admitted model. When the full inference proof of a model does
    not fit the machine, `amend` stays closed for that model.

## 7. Targets (T1, T2)

Use one target flag per build.

    langc [--kit] build PROG [--evm OUT | --wasm OUT | --esm OUT | --plonkish OUT | --air OUT | --riscv OUT | -o OUT] [--runtime]

No `--native` and no `--c99` (not picked in `DESIGN.md` section 5, Q1);
`langc eval` is the reference evaluator of the differential gate.
The circuit targets lower closed `Proof` definitions in `src/circuit.c`.
The run targets can use the contract in the same file. See `SPEC.md`
section 7.2 for the circuit formats, refusal codes and byte checks.
After `grid4`, `make check` uses `ERRAND_LANGC` to run the separate
`test/errand/circuit.lang` gate (`Q-S6-7`, `Q-S6-12`).
It then runs `test/errand/riscv.lang` with the same compiler.
Use `--runtime` only with EVM.

For S7, `src/rv_lower.c` selects pure Nat and Flag functions in
source order. It can eliminate an internal Option. If no entry
qualifies or one selected body fails, the compiler preserves OUT.
`src/riscv.c` checks the scalar IR and writes the code, constants,
BSS layout and TRUSTEE v1 note. The note maps names to indices.
One private hint supplies the index and arguments as little-endian
u64 words. The guest publishes the index, status and value. It uses
status 1 for an invalid Flag and status 2 for a malformed call.
See `SPEC.md` sections 7.2 and 9 for the bounds, diagnostics and
decisions Q-S7-1 through Q-S7-6.

`build/rvchecktool` tests checked programs and synthetic IR. It
includes the writer to inspect individual instructions.
`build/rvtool` links only the host reader and SHA-256 code. It checks
all text, even unreachable words, against 30 instruction forms.
It checks aligned control transfers and the load of the call code
immediately before each ECALL. It rejects a transfer onto an ECALL.
Each execution starts with fresh memory and registers. The host
checks the six call codes, the 24 public bytes, both sets of eight
commit words and the zero halt code. The local checks do not prove
that arbitrary images terminate or that an SP1 proof is valid.

Governance commands follow S9: `langc --model
PATH --scorer PATH build PROG --gov OUT` and `langc [--db PATH] --model PATH
--scorer PATH amend PROG`.

| Target | Class | CLI flag | Form | Gate row |
|---|---|---|---|---|
| EVM bytecode | Run (T1) | `--evm OUT` | Contract init + runtime bytecode and ABI JSON with static gas bounds (kit evolved, trap-free) | Opcode scan (no `INVALID`, no `Trap()`); differential grid vs `langc eval` (geth `evm`), 0 mismatches |
| Wasm module | Run (T1) | `--wasm OUT` | No-trap Wasm writer (port upstream S2/S5) | `build/notraptool` opcode scan; differential grid vs `langc eval`, 0 mismatches |
| JS ES module | Run (T1) | `--esm OUT` | `BigInt` words, no `throw` (port upstream S5) | `build/esmtool` scan; Node agrees with `langc eval`, 0 mismatches |
| PLONKish, AIR | Proof (T2) | `--plonkish OUT`, `--air OUT` | `trustee-plonkish` on BN254 Fr and `trustee-air` on Goldilocks, both JSON version 1 | `cir_check` and `build/sattool` verify every grid witness |
| RISC-V zkVM ELF | Proof (T2) | `--riscv OUT` | Static RV64IM ELF64 for the SP1 v6.3.1 ABI (`Q-S1-10`) | `build/rvtool OUT --check` accepts each file. `build/rvtool OUT --run` matches `langc eval` on all 256 calls. |
| zkml Circuit IR | Proof (T2) | `--zkml OUT` | Model forward pass (`SCORER` v1 `score` and, by the reading of S1-3, `NMOD` v1 `infer`) in `zkml-lang` Circuit IR word stream (LLZK/Halo2/Plonky3 printers; port `zkml-lang`) | Emitted IR for the small fixture model validates and matches the integer `SCORER` v1 and `NMOD` v1 eval |
| EVM verifier bytecode | Proof (T2) | `--verifier OUT` | On-chain verifier of the in-repo STARK (FRI over BN254 Fr, Keccak-256 Merkle; `KECCAK256`, `MULMOD`, `ADDMOD`; no pairing precompile), gating `amend` (S1-3, S1-4, S1-12) | Valid full inference proof accepts `amend`; mutated proof or input, or a proof without the inference part, refuses with policy unchanged |

## 8. The agent surface (A1)

Every item of `DESIGN.md` section 4 (`USER-ASK.md` section 4) maps to a file
and a slice. Outward steps (public registries, deployed x402 endpoint,
AgentFund campaign, flip to public) are USER steps or require explicit USER
go-ahead (`Q-S1-6`).

| Item | Place | Slice |
|---|---|---|
| One canonical form per operation + `langc fmt` | `src/fmt.c`; fixed point on every example; hash input | S11 |
| `langc check --json` (fix hints; counts: parsed, typed, laws discharged) | `src/main.c`, `docs/CHECK-JSON.md` | S11 |
| Database queries (`callers`, `types`, `dependents`, `find-by-signature`) | `langc query` (S3), MCP tools (S11) | S3, S11 |
| `SKILL.md` with 3 to 5 graded examples and `name` + `description` frontmatter | `SKILL.md` | S11 |
| `langc mcp`, MCP server written in TinyCC | `src/mcp.c` (stdio JSON-RPC) | S11 |
| `AGENTS.md` and `README.md` when-to table | `AGENTS.md`, `README.md` (drafts in S0) | S0, S11 |
| Token-count comparison against Python and Rust | `docs/TOKENS.md` | S11 |
| Where agents look: MCP registry entry, OpenAPI description, price in 402 response | `server.json`, `docs/openapi.yaml` (outward listing = USER step) | S12 |
| Paid x402 verification endpoints (`$0.01` to `$0.20` per use) | Local x402 server / worker spec (`Q-S1-6`; live deploy = USER step) | S12 |
| `FUNDING.yml` + `funding.json` | Account-wide `MavenRain/.github/FUNDING.yml` active now; repo `funding.json` | S12 |
| `llms.txt` + `.well-known/ai-donate.json` | Repo root and `.well-known/` | S12 |
| Funding options surfaced in `AGENTS.md` | `AGENTS.md` funding section | S12 |
| AgentFund milestones with escrow and clear deliverables | Milestone spec in `docs/` (campaign launch = USER step) | S12 |
| Human channels (GitHub Sponsors, Open Collective, Patreon) primary; agent rails complementary | Listed in `funding.json` and `llms.txt` (USER accounts) | S12 |
| Value framed in agent terms (verifiable correctness, reduced verification cost, clear ROI) | `README.md`, `SKILL.md`, `llms.txt` | S11, S12 |
| 5-step starting sequence (metadata, 1 MCP/x402 tool, short Skill, list in discovery surfaces, measure traffic before larger campaigns) | `docs/ROLLOUT.md` (measure traffic first) | S12 |

## 9. Slices

| Slice | Deliverable and port source | Gate row |
|---|---|---|
| S0 | Seed from `lang-template` `5265a2a` (`tcc-evm-contract`), `DESIGN.md`, `docs/PLAN.md`, draft `README.md` and `AGENTS.md`, private remote, sponsor flag | `make check` exit 0 on seed kit |
| S1 | `Q-S1` rulings; fill `SPEC.md` and `probe/CAPABILITY.md`; SQLite amalgamation probe with TinyCC (port upstream S1 `2f8bab8`) | Probe builds under TinyCC and opens `trustee.db`; `make check` exit 0 |
| S2 | Cubical TT kernel port (upstream S2 / `rampart-lang` `b935f1a`) + R1 checker (`REFUSE_TRAP`, `REFUSE_CELL`, core/eval trap removal in `u256`, `core.h`, `eval.c`, `check.c`) | Old trap tests refuse or return typed results; path laws pass |
| S3 | Codebase database (port upstream `215253e` `src/db/`, `test/dbtool.c` and `test/db/*.lang` (`Q-S3-1`); `errand-lang` `bf41526` is a read-only reference for the `callers`, `type` and `find-by-signature` test rows; `checker_hash` on `checks`; `unfolds` table) | `export` then `add` gives identical hashes; O(1) rename; same-type rehash without re-check; type change blocks commit; `checker_hash` invalidation tested |
| S4 | Base signature from `retainer-lang` `SPEC.md` (no ballot/Kan primitives) with trap-free EVM lowering and entries (`ir.h`, `lower.c`, `evm.h`, `evm.c` trap paths replaced; `Sum Refusal` entry returns and `TOKEN_CALL` boundary refusal for `Out` calls; static gas bounds) | Instrument equivalence, period additivity, custody and `REFUSE_HISTORY_WRITE` pass; zero `INVALID` and zero `Trap()` `0xae96083a` |
| S5 | Run targets (T1): EVM bytecode (`--evm`), Wasm module (`--wasm`, port upstream S2/S5 + `build/notraptool`), JS ES module (`--esm`, port upstream S5 + `build/esmtool`) + differential gate | Opcode and no-`throw` scans pass; 4-way grid (`eval`, EVM, Wasm, ESM) has 0 mismatches |
| S6a | ZK guest surface and field module (`Q-S6-1`, `Q-S6-10`; port the upstream `85f7d1c` front end): `src/base/field.c` (BN254 Fr, Goldilocks, `build/fieldtool`), `0x` hex literals, `Bool`, `U32`, `U64`, `FieldId`, `F`, `NonZero`, the field operations, `Stmt`, `Witness`, `Proof`, `zkProve`. Done 2026-12-11 | `make check` exit 0 with 48 examples, 20 parse refusals, 250 check refusals, 296 evals, `fieldtool: 55 checked` and `grid4: 56 checked`; 6 of 6 mutants killed; the `--evm`, `--wasm` and `--esm` outputs of the 47 S5 examples do not change |
| S6b | Done. PLONKish and AIR circuits (`--plonkish`, `--air`) | 16 grid cases and 2 public-input cases per writer, 4 coexistence targets, 4 file hashes, 0 failures. Full counts below. |
| S7 | Done. RISC-V zkVM ELF (`--riscv`), fixture tool and independent host | 3 modules, 256 calls, 0 mismatches. Five public records, reset and three whole-file hashes passed. |
| S8 | Autonomous governor, GA and `GovProof` (port upstream S9: `NMOD` v1, `SCORER` v1, SHA-256 DRBG, 7 `GOV_*` codes, `build/govtool`, `build/govchecktool`) | Seeded GA repeats bit for bit; bad amendment refuses; `GovProof` passes `sattool` and `govtool` |
| S9 | zkml Circuit IR target (`--zkml`, port `zkml-lang` Circuit IR word stream and printers) for the model forward pass (`SCORER` v1 `score` and `NMOD` v1 `infer`, S1-3) | Small fixture model Circuit IR validates and matches integer `SCORER` v1 and `NMOD` v1 eval |
| S10 | In-repo STARK prover in C built by TinyCC (S1-4, S1-12: FRI over BN254 Fr, Keccak-256 Merkle, no setup), EVM verifier bytecode (`--verifier`) and the `amend` contract entry, closed without a full inference proof (S1-3). S10 can split into S10a (prover and native verifier) and S10b (verifier bytecode and `amend`) | Full inference proof of the fixture model run verifies natively and on chain and updates policy history; invalid proof or input, or a proof without the inference part, refuses with policy unchanged; prover peak RSS below 4 GB; proof size and verifier gas recorded |
| S11 | Agent surface: `langc fmt`, `langc check --json`, `langc mcp` (TinyCC), `SKILL.md` (3 to 5 graded examples), final `AGENTS.md` and `README.md`, `docs/TOKENS.md` | `fmt` fixed point; MCP queries answer; token table reproducible |
| S12 | Discovery and payment: `funding.json`, `llms.txt`, `.well-known/ai-donate.json`, `AGENTS.md` funding, `server.json`, `docs/openapi.yaml`, x402 endpoint, AgentFund spec, `docs/ROLLOUT.md` | Files validate; local 402 response carries price; outward steps staged for USER |
| S13 | Close: final `docs/STATUS.md`, `docs/VALIDATION.md`, full cross-target gate, hand-off for USER public flip | Full `make check` exit 0 across all targets |

Status 2026-12-08: S0, S1 and S2 are done. S2 used `mandate-lang` `9a1fc6c`
as the front-end base and added the upstream `1bcab14` trap-removal and
S1-9 layer (`Q-S2-4`, `Q-S2-5`). S2 gate: `make check` exit 0 (191 check
refusals, 171 evals, 75 EVM chain steps, 32 emit execution regressions) and
33 of 33 mutants killed.

Status 2026-12-09: S3 is done (units U1 to U10, rulings `Q-S3-1` to
`Q-S3-4`). S3 gate: `make check` exit 0 with `db: 61 checks` (gate facts 1
to 5) and 57 of 57 mutants killed. Next: S4.

Status 2026-12-10: S4 is done (units U1 to U13 plus pre-commit review fixes). The rulings are `Q-S4-1`
to `Q-S4-12`, `Q-S4-U8-1` and `Q-S4-U8-2`, `Q-S4-U9-1` and `Q-S4-U9-2`,
`Q-S4-U11-1` to `Q-S4-U11-5` and `Q-S4-U12-1` to `Q-S4-U12-3`. S4 gate:
`make check` exit 0 with 230 check refusals, 4 kit-only refusals, 266 evals,
131 EVM chain steps, 31 dispatch checks, 43 emit execution regressions,
17598 time grid checks, 3990 U256 law grid checks, `db: 68 checks` and
`evmscan: 29 checked`. `build/evmscantool` finds zero `INVALID`, zero undefined
Shanghai opcodes and zero `Trap()`/`Panic(uint256)` pushes across all 14 built
EVM contracts. The U13 replay of the
U2 to U12 mutant scripts killed 33 of 33 mutants. The EVM rows of
`examples/retainer.lang` move to a post-S4 lowering sharing/CSE slice
(`Q-S4-U12-3`), because each of `settle`, `arbitrate` and `close` is
larger than 24,576 bytes alone. The U11 run rows cover `retainer.lang`.
These open items continue after S4: `langc rename` on an absent database
makes an empty database file before the `no name` refusal; no gate row
covers the truncation branch of `query_rows` (`QueryEnv.out_limit` is 0 in
each U7 call); with two names at one hash, `store_finals` finds a member
by its first outside name only; no gate row covers the `recheck == NULL`
refusal ("repoint with dependents"); the retainer EVM rows above.

Status 2026-12-10: S5 is done (units U1 to U8). The rulings are `Q-S5-1` to
`Q-S5-7`. `langc build` has the run targets `--evm OUT`, `--wasm OUT` and
`--esm OUT`, one target for each call. S5 gate: `make check` exit 0 with all
S4 counts unchanged (230 check refusals, 4 kit-only refusals, 266 evals, 131
EVM chain steps, 31 dispatch checks, 43 emit execution regressions, 17598
time grid checks, 3990 U256 law grid checks, `db: 68 checks` and `evmscan:
29 checked`), 149 build checks, 17 `notrap` checks, 41 `wasm` checks, 20
`esmtool` checks, 42 `esm` checks and `grid4: 56 checked` with 0 failures.
`build/notraptool` with `wasm-validate`, and `build/esmtool`, pass on all 14
built EVM contracts and on `examples/retainer.lang` (15 of 15). The 4-way
grid (`langc run`, EVM, Wasm, ESM) has 0 mismatches on the 14 built EVM
contracts, and the 3-way row (`langc run`, Wasm, ESM) has 0 mismatches on
`examples/retainer.lang`. The U8 replay of the U2 to U7 mutant scripts
killed 18 of 18 mutants. The EVM column of `examples/retainer.lang` stays
open (`Q-S4-U12-3`, SPEC O19). The 4 other open items of the S4 status
continue after S5 with no change. Next: S6.

Status 2026-12-11: S6a is done (units U1 to U4). The rulings are `Q-S6-1`,
`Q-S6-2`, `Q-S6-3` and `Q-S6-10` (`SPEC.md` O20): S6 ports the upstream
`zkProve` guest surface, and S6 has two closes (S6a surface, S6b circuits).
S6a gate: `make check` exit 0 with 48 examples, 20 parse refusals, 250 check
refusals, 4 kit-only refusals, 296 evals, `db: 68 checks`, `fieldtool: 55
checked` and `grid4: 56 checked` with 0 failures. The other S4 and S5 counts
do not change. The U4 replay of the U2 and U3 mutant scripts killed 6 of 6
mutants.

S6b is done (2026-12-11, U5 to U12). The full gate passed. The S6a
checker hash and the S5 run target bytes did not change.

| S6b gate | Result |
|---|---|
| Front end | 50 examples, 0 failed. 20 parse, 250 check and 4 kit-only refusals. 296 evaluations. |
| Database | 68 checks. Guest 40 accepted, 26 round trips. Kit 50 accepted, 29 round trips. 0 excluded names. |
| Run and build | 8 runs, 10 run refusals, 8 of 8 assembler checks, 29 EVM scans, 4 builds, 21 lower refusals, 149 build checks. |
| Execution | 31 dispatch checks, 131 EVM steps, 15 mock rows, 29 differential rows, 43 emit regressions. |
| Arithmetic | 17,598 time checks, 3,990 U256 law checks, 55 field checks. Checker hash dependency tests passed. |
| Run targets | 17 no-trap checks, 41 Wasm checks, 20 ES module scans, 42 ES module checks, 56 cross-target checks. |
| Circuit tools | 8 synthetic rows, 8 unsatisfied rows, 2 JSON rows. 14 bad PLONKish files and 15 bad AIR files. |
| Circuit builds | 16 refusals, 1 smoke test, 2 lowerings. Each target produced 6 example circuits with 6 valid witnesses. |
| Circuit grid | 16 witnesses and 2 public-input witnesses per writer. 4 coexistence targets. 4 file hashes, 0 mismatches. 0 failures. |

S7 (2026-12-12) kept all S6b counts and the checker hash. All 24
strict Clang commands passed. The compiler passed 49 scalar, 30
instruction and 21 image checks. The gate passed 148 static checks,
113 execution checks and 83 CLI checks. The evaluator and host
agreed on 238 numbers and 18 refusals. Each of three ELF files
matched its hash at two paths. See `docs/host/CAPABILITY.md` for
the commands, modules and hashes.

Keep open items 2, 3, 10, 13 and 14 in `SPEC.md` section 9. S8
covers the governor, genetic algorithm and `GovProof`.

## 10. Open questions for S1

Each question has a recommended answer `(a)`. S1 asked them as multiple
choice in dialogs of at most 4 questions. `Q-S1-1` to `Q-S1-6` were FOR USER
ATTENTION. Each question is RULED (2026-12-07). The table gives each answer,
and section 1 ("The S1 rulings") gives its meaning. The question text below
is the text of S0.

| Question | Status | Answer |
|---|---|---|
| `Q-S1-1` | RULED | (a) |
| `Q-S1-2` | RULED | (a) |
| `Q-S1-3` | RULED | (b), not the recommended answer |
| `Q-S1-4` | RULED | (c), not the recommended answer |
| `Q-S1-5` | RULED | (a) |
| `Q-S1-6` | RULED | (a) |
| `Q-S1-7` | RULED | (a) |
| `Q-S1-8` | RULED | (a) |
| `Q-S1-9` | RULED | (a) |
| `Q-S1-10` | RULED | (a) |
| `Q-S1-11` | RULED | (a) |
| `Q-S1-12` | RULED | USER text; the choice is a transparent hash-based STARK (S1-12) |

- Q-S1-1 (R1, FOR USER ATTENTION). EVM encoding of the typed refusal arm.
  (a) A `REVERT` carrying the typed refusal code and leaving state unchanged
  is the EVM encoding of the refusal arm, permitted only at the entry
  boundary. (b) No `REVERT` opcode at all: refusals are normal return data,
  and each state write comes after all checks.
- Q-S1-2 (R5, FOR USER ATTENTION). Scope of an amendment. (a) One mechanism:
  a candidate database transaction (R3) that repoints a name, where a
  contract policy amendment is the case where the name is the contract
  policy. (b) The engagement policy only. (c) Database definitions only.
- Q-S1-3 (R5, FOR USER ATTENTION). Proof of inference before on-chain
  `amend`. A proof of the forward pass of a model up to 3 GB is not
  practical with today's provers on this machine (4 GB cap per long run);
  `langc` emits zkml Circuit IR for any admitted model, and the gate checks
  a small fixture model only. (a) Commitment + GA + admission are proven;
  inference is deterministic integer arithmetic that any party can re-run
  against the commitment; full inference proof is a later slice. (b) No
  `amend` until the full inference proof exists.
- Q-S1-4 (T2, FOR USER ATTENTION). Proof system and prover for the EVM
  verifier over BN254 (precompiles `0x06`, `0x07`, `0x08`). (a) Groth16 with
  a pinned external prover; `langc` writes the verifier bytecode with the
  verifying key. (b) PLONK with KZG. (c) A prover in C in this repo.
- Q-S1-5 (R5, R6, FOR USER ATTENTION). Model runtime and 3 GB unit on a
  TinyCC host (carrying the upstream S9 answer). (a) Pure integer C99
  `NMOD` v1 (`<= 3 x 10^9` bytes decimal, `int8` weights, `int32` scales,
  peak memory `<= 4 x 10^9` bytes) plus `SCORER` v1 (`<= 4306` bytes),
  compiled by TinyCC. (b) Binary 3 GiB (`3 x 2^30` bytes) with the same pure
  integer C99 runtime. (c) External model server over IPC instead of an
  in-process C99 runtime.
- Q-S1-6 (A1, FOR USER ATTENTION). Outward discovery, payment and
  publication steps (MCP registry entries, deployed x402 endpoint, AgentFund
  campaign, flip to public). (a) Keep the repo private and prepare all
  in-tree files, local x402 server and specs; every outward step and the
  public flip waits for explicit USER action or go-ahead; account-wide
  `MavenRain/.github/FUNDING.yml` stays active. (b) USER supplies payee
  address, pricing and facilitator in S1 for live S12 wiring.
- Q-S1-7 (R2). Cubical TT kernel source. (a) Port the upstream S2
  kernel of today (ported from `rampart-lang` `b935f1a`). (b) Write a new
  kernel on the `tcc-evm-contract` kit front end.
- Q-S1-8 (R3). Definition hash function. (a) Poseidon2 over BN254 Fr
  (32-byte BE, version element 1, matching upstream S3 so circuits and
  EVM verifiers can open definition hashes). (b) BLAKE3-256 in C with a
  version byte. (c) SHA-256.
- Q-S1-9 (R1). Arithmetic form after removing overflow and div-by-0 traps.
  (a) One canonical form per operation with static no-overflow and
  nonzero-divisor obligations (`AddFits`, `MulFits`, nonzero `den`)
  discharged by the checker or proved by the program (port upstream
  S2). (b) Checked operations returning `Sum Refusal T` at runtime.
- Q-S1-10 (T2). RISC-V zkVM ABI. (a) Static RV64IM ELF64 for SP1 `v6.3.1`
  with 6 pinned syscalls (port upstream S8). (b) RV32IM ELF32 for RISC
  Zero. (c) Neutral RV32IM ELF32 with a two-call I/O ABI.
- Q-S1-11. Slice order. (a) S0 to S13 in the order of section 9. (b) The
  codebase database (S3) before the kernel port (S2).
- Q-S1-12 (T2, follow-up to the `Q-S1-4` answer (c)). Proof system of the
  in-repo C prover and of the EVM verifier bytecode. (a) Groth16 over BN254.
  (b) PLONK with KZG. (c) Rule it at the prover slice. The USER gave text in
  place of a label: "Please find and choose a post-quantum eligible proof
  system." Section 1 (S1-12) records the choice.
