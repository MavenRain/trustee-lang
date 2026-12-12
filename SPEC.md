# trustee-lang specification (draft)

Status: draft before milestone M0 (S1 rulings recorded 2026-12-07).
`trustee-lang` is a working name.

## 1. Purpose

`trustee-lang` is a domain-specific language for verifiable retainer
contracts governed autonomously by an LLM (at most 3,000,000,000 bytes on
disk) that uses genetic algorithms for future amendments and produces ZK
proofs of its governance (`design/DESIGN.md` sections 1 and 2).

The compiler `langc` checks every definition. It refuses every definition
that can trap or raise an exception at run time (PLAN R1, `docs/PLAN.md`
section 2). A codebase lives in one portable SQLite database of AST-hashed,
resolved, checked definitions (`docs/PLAN.md` section 3). Source text is an
input format and an export view.

From one checked codebase, `langc` writes three run targets (EVM bytecode,
Wasm module, JS ES module; no `--native` and no `--c99`) and four proof
forms (PLONKish/AIR circuits, RISC-V zkVM ELF, zkml Circuit IR, and EVM
verifier bytecode for an in-repo transparent hash-based STARK prover). The
host is TinyCC (`tcc-evm-contract` kit; `probe/CAPABILITY.md`).

Its type formers are F1 to F15 of `formers/FORMERS.md`, restricted to cell
monads and their duals as Cubical Type Theory computes them (`docs/PLAN.md`
section 4). Its core data types and core operations are only those of
`design/DESIGN.md` (the design).

## 2. Programs

Today a program is one file of definitions with `--` comments, plus the
host kit `state` and `event` declarations (`formers/tcc-evm-contract.md`):

```
def NAME : TYPE := TERM
```

The compiler refuses these host forms in a program
(`formers/tcc-evm-contract.md`; `test/check/expect.txt`,
`test/parse/expect.txt`, `test/lower/expect.txt`):

| Rule | Refused form | Code |
|---|---|---|
| Kit R1 | a `family` declaration in a program | `REFUSE_DATA` |
| Kit R2 | an `axiom` declaration | `REFUSE_AXIOM` |
| Kit R3 | `def rec`, or a definition that refers to itself or a later definition | `REFUSE_REC` |
| Kit R4 | a core name, domain name, event name, reserved name or duplicate name | `REFUSE_NAME` |
| Kit K3 | invalid `state` shape, invalid `history` field type, or non-first-order state field | `REFUSE_STATE` |
| Kit K3c | mutation, decrement, reset, key mismatch, non-parallel list append, or past-time append on a `history` field | `REFUSE_HISTORY_WRITE` |
| Kit K4a0 | unsupported `Map` key or value type | `REFUSE_MAP` |
| Kit K4a1 | unsupported `event` field type, duplicate field or more than 16 fields | `REFUSE_EVENT` |
| Kit K4 | unsupported storage shape, list write, runtime `Nat` fold, `emit`, or missing `state`/`init` | `REFUSE_LOWER` |
| Lexer | string literal, invalid char, `Nat >= 2^64`, `U256 >= 2^256`, invalid `Addr`/hex | `LEX_CHAR`, `LEX_NAT_RANGE`, `LEX_U256_RANGE`, `LEX_HEX` |

The kit rules R1 to R4 are distinct from PLAN R1 to R5 in `docs/PLAN.md`.
Slice S2 adds `REFUSE_TRAP` (open no-overflow or nonzero-divisor obligation,
S1-9) and `REFUSE_CELL` (family outside finitary cell monads). Slice S8
adds the seven governance codes `GOV_MODEL_SIZE`, `GOV_MEM`, `GOV_LIMIT`,
`GOV_MODEL_FMT`, `GOV_SCORER`, `GOV_PROOF` and `GOV_AMEND`.

A program cannot add a data type, an unproved axiom or general recursion.
Recursion comes only from `fold` and `unfold` (F6, F7). The compiler writes
the target; a program cannot.

The `retainer-lang` fixed first definitions `members`, `decisions`,
`policyOf` and `choice` are excluded. Autonomous LLM governance (PLAN R5)
replaces ballot and Kan-extension governance.

From slice S3, the primary unit is one portable SQLite codebase database
(`trustee.db`, or `--db PATH`) using vendored SQLite `3.54.1` with
`PRAGMA user_version = 1` and `PRAGMA foreign_keys = ON` verified on every
open (`docs/PLAN.md` section 3):

- Tables (6, one DDL text in `src/db/schema.h` for `src/db/db.c` and
  `probe/sqlite-probe.c`): `defs` (32-byte hash primary key, `kind`,
  canonical tree bytes, resolved `type_hash`, index `defs_type`), `refs`
  (`from_hash`, `to_hash`), `unfolds` (`from_hash`, `to_hash`: the
  definitions whose body the checker forced), `names` (`namespace`, `name`,
  `hash`), `checks` (`hash`, 32-byte `checker_hash`, `kind`, `verdict`,
  `cost`; primary key `(hash, kind)`, so a re-check replaces the row), and
  `txlog` (`verb`, names, repointed names, new hashes, counts, nullable
  `gov_proof` that S8 fills).
- Definition hash (S1-8): Poseidon2 over BN254 Fr (t = 3, RF = 8, RP = 56),
  32-byte big-endian, version element 1, over the canonical tree bytes of
  the checked core (encoding version 1). A reference to a program
  definition is its 32-byte hash. Binder names, spans and comments are not
  in the bytes. `type_hash` is the hash of the quoted type, and the def
  hash is the hash of the term bytes followed by `type_hash`. Thus
  alpha-equal bodies at one type have one hash.
- `checker_hash` (`Q-S3-3`): the Poseidon2 hash of the bytes of the checker
  source files (`src/front/*.c`, `src/front/*.h`, `src/db/tree.c`,
  `domain/domain.lang`, `src/ir.h`).
  `build/checkerhashtool` writes it at build time into
  `build/checker_hash.h`. `langc` has no option to change it; only
  `build/dbtool` can give a different value.
- Database verbs (`langc [--kit] [--db PATH] VERB`, default `trustee.db` in
  the working directory): `add PROG` (one `BEGIN IMMEDIATE` to `COMMIT`
  transaction; a failure rolls back and prints one JSON fault line with
  `fault`, `hash`, `name`, `constraint` and `kind`), `export DIR` (text
  views; `add` reads them back to the same hashes), `rename OLD NEW` (1
  `names` row changes), and `query FORM ARG` (`name`, `hash`, `refs`,
  `dependents`, `history`, `callers`, `type`, `find-by-signature`; one JSON
  object for each line). Database faults are `Busy`, `Full` and `Corrupt`.
- Update rule (`Q-S3-2`). The checker records, for each definition, the
  definitions whose body it forced (`unfolds`). C is the set of old hashes
  that the file repoints. The store walks the dependents of C in dependency
  order, and C grows with each dependent that gets a new hash. A dependent
  whose `unfolds` rows meet C is re-checked; a failure refuses the commit.
  Each other dependent gets a rehash only: the stored bytes with the
  references rewritten, a new `defs` row, the same verdict and no checker
  call. A type change of a definition is refused while a direct dependent
  of it is not in the same file.
- Normal-form rule. A stored definition is sound at its stored normal-form
  type, so a re-check checks the exported normal-form text. A re-checked
  type is the stored normal form, so its hash cannot change; the
  `store_type_channel` path in `src/db/store.c` stays only as a guard. After
  a re-check that keeps the hash, the old `unfolds` row stays and no row to
  the new hash is added. This agrees with the normal-form rule.
- Stale-row rule (`Q-S3-4`). Each definition in the transitive `refs`
  closure of the added definitions must have an `ok` row for the current
  `checker_hash`. A definition without one is re-checked in the same
  transaction and its row is replaced. A failure refuses the commit with
  one JSON fault. Rows outside the closure keep their old `checker_hash`.
- Fuel. The checker has one fuel budget for each `check_program` call, not
  one for each definition. Thus a re-check of a part of a program can pass
  where the full check gives `EVAL_FUEL`, or the reverse.

## 3. Type formers

The type formers are F1 to F15 of `formers/FORMERS.md`. This language uses
the `tcc-evm-contract` host column (`formers/tcc-evm-contract.md` and
`probe/CAPABILITY.md`). Deviations from DONE on the seed kit:

| ID | Status on `tcc-evm-contract` | Effect on this language | Open item |
|---|---|---|---|
| F1, F2, F3 | Front end DONE; EVM build PARTIAL (`Option`/`Prod` state fields refused; `Sum Refusal` entry returns lowered to `Refusal(uint256)` ABI in S4) | S4 added `Sum Refusal` entry returns with `Refusal(uint256)` (`0xf9f116ec`) boundary encoding (S1-1) and `TOKEN_CALL` (code 4) boundary refusal for failed `Out` `pay`/`pull` calls | O1 (ruled), O15 (closed for retainer) |
| F4 | Front end DONE; EVM build PARTIAL (word-typed `List` state field only; `cons` chain over old field or `nil` writes) | Policy history uses flat append-only storage lists; per-engagement counters use indexed maps (O15, O16 closed in S4) | O15, O16 (closed) |
| F5 | Front end DONE over `Option`, `Sum E`, `List`; EVM build PARTIAL (normalizes or lowers first-order) | Contract logic uses `Option` and `Sum` combinators; proofs erase | O15 |
| F6 | Front end DONE; EVM build PARTIAL (right `fold` over `List` state field; `Nat` fold at runtime word position refused) | Bounded stored-list folds for lazy `earned` checkpointing; no unbounded loop | O13, O15 |
| F7, F8 | Front end DONE; EVM build PARTIAL (compile-time normalization only) | Static tables and compile-time folds normalize before lowering | O15 |
| F9 | Front end DONE; EVM build PARTIAL (first-order entries and views only; no run-time closures) | All contract entries and views are first-order word functions | none |
| F12, F13 | Front end DONE on `Path` since S2 (Cubical TT kernel: `Path`, `PathP`, `I`, `transp`, `hcomp` and univalence, S1-7); `Eq` is removed (`Q-S2-2`) | Equality proofs use `Path` with `refl`, `sym`, `cong`, `funExt` and `transp`; proofs erase on EVM | O7, O14 |
| F15 | PARTIAL: only `domain/domain.lang` declares families; constructors take index or type parameters first (`probe/CAPABILITY.md` section 7) | Retainer and governance types live in core C or `domain/domain.lang` | O15 |

PLAN R2 restricts type formers to finitary cell monads and their duals as
Cubical Type Theory computes them (`docs/PLAN.md` section 4). A family with
a type parameter must place that parameter as the single field of one
generator, and each other field must be closed base data, the family at its
own parameters, or a path in it; otherwise `REFUSE_CELL`.

PLAN R1 removes all seed-kit trap paths in slices S2 and S4 under S1-1 and
S1-9. S2 removed the front-end paths. `natAdd`, `natMul`, `u256Add` and
`u256Mul` take a no-overflow witness (`AddFits`, `MulFits`, `U256AddFits`,
`U256MulFits`), and `u256Div` takes a `NonZero U256` divisor. `addFits`,
`mulFits`, `u256AddFits`, `u256MulFits` and `nonZero` give the witness as an
`Option`. The closed witness `fits` checks only when the two operands are
literals and the result is in range; if not, `langc check` gives
`REFUSE_TRAP`. `REFUSE_TIME` and `REFUSE_CELL` are the other S2 refusal
codes. The evaluator has no trap value (`VAL_TRAP` is removed). The EVM
lowering erases each witness and lowers each guard to an `Option` branch
(`IR_OP_ADD_CARRY`, `IR_OP_MUL_CARRY`). S4 removed the EVM `Trap()`
`0xae96083a` block (U3) and replaced the empty untyped `REVERT` with one
shared `Refusal(uint256)` block (U4, section 7.1). In guest mode, `REFUSE_TIME`
still refuses time-word declarations, binders, and bare or non-`Env` uses while
admitting the explicit `Env.now` projection (`now e` for `e : Env`).

## 4. Structures

- **Monad**: `pure`, `map`, `bind` on `Option`, `Sum E` and `List`.
- **Algebra**: `fold` on `Nat`, `List` and domain families. `unfold` into
  `List` with a `Nat` step limit.
- **Filterable**: `filter` on `Option` and `List` (`filter` on `Sum`
  refuses with `TYPE_MISMATCH`, `test/check/filter-sum.lang`).

Retainer base types shipped in S4 (`domain/domain.lang` and core C). Carriers
not yet provided by the seed host: cofree duals (cocells, guarded final
coalgebras for `Time -> Amount` accrual behavior and contract state machines)
and governance types (S8).

## 5. Core types

The core types are only those of `design/DESIGN.md`: the retainer domain of
`retainer-lang` `SPEC.md` section 5 (with ballot and Kan governance types
removed), EVM carriers, and autonomous governance types (PLAN R5).

Excluded from `retainer-lang` because PLAN R5 replaces them: `D`, `Ballot`,
`Tally`, `ChoiceRule`, constitution, `Aggregation`.

| Type | Meaning (design section) | Definition |
|---|---|---|
| `Time` | Non-negative continuous time sampled at block time (`DESIGN.md` section 1, `retainer-lang`) | Unary domain family (`tzero \| tsucc (tpred : Time)`) with `fold` in the checker, so universal laws over `Time` are `Path` proofs (Q-S4-5; overrides the S1 probe note `Nat` 64-bit). Evaluator holds closed values `<= 2^64 - 1` as 64-bit words and runs exact O(1) operations without saturating `tsucc` or `timeAdd` (preserving Peano soundness); explicit `timeAddCap`, `timeSuccSat`, and `timeAddSat` saturate soundly via `timeMin`. EVM lowering uses `uint64` ABI (`DIRTY_ARG` code 2), exact 256-bit intermediates on bounded depth, and refuses (`REFUSE_LOWER`) unguarded `tsucc`/`timeAdd` crossing a 64-bit boundary (Q-S4-5a). |
| `Amount` | Cancellative commutative monoid with residual subtraction (`DESIGN.md` section 1, `retainer-lang`) | `def Amount : Type 0 := U256` (256-bit unsigned token units; one ERC-20 token per engagement). Probe-forced: host `U256` is 256-bit (`probe/CAPABILITY.md` section 4). |
| `Segment`, `Mass`, `Rate` | Piecewise locally constant density and Dirac comb impulses for `earnedAt` | `Segment = segment (segFrom : Nat) (segUntil : Nat) (segNum : Amount) (segDen : Nat)` with `segFrom <= segUntil`, `segDen != 0`, and `segNum * (segUntil - segFrom)` fitting in `U256` (S1-9, reading R-U8-1), checked by `checkSegment`. `Mass = mass (massAt : Nat) (massAmount : Amount)`. `Rate = rate (rateSegments : List Segment) (rateMasses : List Mass)`, checked by `checkRate`. Offsets count seconds from engagement start. |
| `Window` | Accrual time window | `window (winStart : Nat) (winEnd : Nat)` with `winStart <= winEnd` in block time, checked by `checkWindow`. |
| `Instrument`, `Auth` | Authorization indicator `1_{Auth(E,s)}` and settlement channel | `Instrument = push \| pullI \| stream` (reading R-3: `pullI` avoids the `Out` constructor `pull`; `[[scheduled]]` reads as `[[push]]`). `Auth = auth (authInstrument : Instrument) (authPaused : Flag)`. Pull selects actor without changing obligation. |
| `Dispute` | Residual split rule | `dispute (disputeBps : List Nat)`: firm share of `unearned` residual in basis points (`<= 10000`) per verdict `v`, checked by `checkDispute` (and `checkBps` for one basis-point value). Out-of-range verdict refuses with typed code (S1-1). |
| `Policy` | Governed contract policy | `policy (policyRate : Rate) (policyWindow : Window) (policyAuth : Auth) (policyDispute : Dispute)`, checked by `checkPolicy`. Governance decides a policy, not a balance. |
| `PolicyEntry`, `PolicyHistory` | Ordered list of proven policy history entries | `PolicyEntry = policyEntry (peAt : Nat) (pePolicy : Policy)`; `PolicyHistory = List PolicyEntry`. Entry `i` is in force on `(t_i, t_(i+1)]`. |
| `Engagement` | Signed scope of work | `engagement (engClient : Addr) (engFirm : Addr) (engToken : Addr) (engArbiter : Addr) (engScopeHash : Bytes32) (engWindow : Window) (engCountersignedAt : Option Nat) (engCancelledAt : Option Nat)`, checked by `checkEngagement` (`engArbiter` per Q-S4-7). |
| `Book` | Custody and lazy accrual state | `mkBook (bookFunded : Amount) (bookWithdrawn : Amount) (bookHistory : Amount) (bookCursor : Nat)`. Close runs only at `T = now` with no funding log (Q-S4-6, Q-S4-U11-4). |
| `Addr`, `U256`, `Bytes32`, `Event`, `Refusal` | EVM carriers and typed refusal code (S1-1) | `Addr` (160-bit), `U256` (256-bit), `Bytes32` (32-byte digest or hash), named `Event` (`UnearnedRevenue`), finite sum `Refusal` for entry-boundary refusals. |
| `Model`, `Prompt`, `Genome`, `Population`, `Fitness`, `Seed`, `GovProof`, `GovRefusal` | Autonomous LLM governor, genetic algorithm and governance proof (PLAN R5, `DESIGN.md` section 2) | Core in C (`VIS_GUEST`, probe-forced: programs cannot declare families, `probe/CAPABILITY.md` section 7; S8 ports upstream S9). `Model` carries static disk size `<= 3,000,000,000` bytes (`NMOD` v1 pure integer C99, `int8` weights, `int32` scales; `SCORER` v1 `<= 4306` bytes; peak memory `<= 4,000,000,000` bytes, S1-5). `Genome` is a candidate DB transaction repointing a name (`Bytes <= 4096` + target name `<= 255` B, S1-2). `Population` has static `pop` (`1..32`) and `gens` (`1..64`). `GovProof` carries a full transparent STARK proof of inference, scoring, GA and admission (S1-3, S1-12). `GovRefusal` carries the 7 `GOV_*` codes. |
| `Bool`, `U32`, `U64`, `FieldId`, `F`, `Stmt`, `Witness`, `Proof` | ZK guest surface (S6a, O20, port of the upstream `85f7d1c` front end) | Core in C (`VIS_GUEST`). `Bool` has the constructors `true` and `false`; it is a type different from `Flag`. `U32` and `U64` are unsigned words of 32 and 64 bits. `FieldId` has the two values `BN254` (the scalar field Fr) and `Goldilocks` (modulus `2^64 - 2^32 + 1`). `F : FieldId -> Type 0` is the type of canonical field elements. `NonZero` accepts the base types `Nat`, `U256`, `U32`, `U64` and `F p`; another base type gets `TYPE_MISMATCH`. `Stmt : Type 0 -> Type 0` holds the public value of a relation, `Witness : Type 0 -> Type 0` holds the private value, and `Proof : Type 0` is the type of a `zkProve` term. S6a adds 45 `Op` codes (9 for `Bool`, 14 for `U32` and `U64`, 14 for fields, 8 for the proof forms); `src/front/core.h` has 132 `Op` codes in total. |

The retainer records live in `domain/domain.lang` (Q-S4-1). Checked
constructors (`checkSegment`, `checkWindow`, `checkDispute`, `checkRate`,
`checkPolicy`, `checkEngagement`, `checkBps`) return `Sum Refusal T` for the
first failed invariant in field order (Q-S4-3). Per Q-S4-U7-1, `Rate`,
`Dispute`, and `PolicyHistory` keep `List` fields; under the U9 host ABI rule
(`host_list_elem`), guest mode admits `List`, `nil`, `cons`, `pure`, `map`,
`bind`, and `filter` only for word types (`Nat`, `Flag`, `U256`, `Addr`,
`Bytes32`, `Time`) and `Out`. List-free records and `Dispute` (`List Nat`)
work with `List` literals in guest mode, while `Rate` (`List Segment`,
`List Mass`), `PolicyHistory` (`List PolicyEntry`), and `Policy` literals
built from `Rate` literals fail with `REFUSE_CELL` in guest mode and remain
`--kit`-only.

Hex literals (S6a). `0x` and 1 to 64 hex digits with no suffix is the token
`TOK_HEX`. Zero digits or more than 64 digits is the parse refusal `LEX_HEX`.
`0x` digits with the suffix `u` stay a `U256` literal. The checker gives a
hex literal its type from the expected type:

- `Addr`: exactly 40 digits, else `TYPE_MISMATCH`. `Bytes32`: exactly 64
  digits, else `TYPE_MISMATCH`.
- `U32`: a value of at most `2^32 - 1`, else `WORD_RANGE`. `U64`: a value of
  at most `2^64 - 1`, else `WORD_RANGE`.
- `F BN254`: a value below the BN254 Fr modulus. `F Goldilocks`: a value
  below `2^64 - 2^32 + 1`. A value that is not below the modulus gets
  `FIELD_RANGE`. A field identifier that is not `BN254` or `Goldilocks` (a
  variable) gets `TYPE_MISMATCH`.
- `NonZero U32`, `NonZero U64` and `NonZero (F p)`: the same limits, and the
  value 0 gets `REFUSE_PARTIAL`.
- No expected type: 40 digits is an `Addr` and 64 digits is a `Bytes32`.
  Another digit count gets `TYPE_INFER`.
- Each other expected type (for example `Nat`) gets `TYPE_MISMATCH`.

A decimal literal is a `U32` (at most `2^32 - 1`, else `WORD_RANGE`), a `U64`
or an `F p` value (`FIELD_RANGE` when it is not below the Goldilocks modulus)
when that type is expected. `langc eval` prints a `U32` or `U64` value as
decimal digits, and an `F p` value as `0x` and lowercase hex digits with no
leading zeros (`0xc`).

Builtin names (rule R4). Each guest builtin name of this section and of
section 6 (for example `F`, `Bool` and `fAdd`) is a core name: a `def` or a
`family` with that name gets `REFUSE_NAME`. A local binder can have the name
of a builtin, and it shadows the builtin in its scope.

## 6. Core operations

Excluded from `retainer-lang` because PLAN R5 replaces them: `policyOf`,
`choice`, `Gov`, `GovPi`, `IsSelfConstitutingPolicy`, `regime`, `cast`.

Arithmetic obeys S1-9: one canonical form per operation with static
no-overflow and nonzero-divisor obligations (`AddFits`, `MulFits`, `den !=
0`). The checker discharges them or the program proves them; there is no
run-time trap (`REFUSE_TRAP` on open obligation). Subtraction on `Nat` and
`U256` saturates at 0; domain residuals (`recognized <= funded`,
`withdrawn <= recognized`) are proved as invariants.

| Operation | Type | Meaning |
|---|---|---|
| `rateAt` | `PolicyHistory -> Nat -> Rate` | Rate of the proven policy history entry in force at block time `s` (Q-S4-U8-1). |
| `earnedAt` (`earned` in section 6.1) | `PolicyHistory -> Engagement -> Nat -> Amount` | Cumulative authorized accrual from `start(E)` to `min(t, end(E))`. Zero before start, nondecreasing in `t` (section 6.1, Q-S4-U8-1). Named `earnedAt` to avoid a rule R4 clash with the `state` field `earned` in existing contract and history tests (Q-S4-U8-2). `earnedSpan h e t1 t2` gives `earnedAt h e t2 - earnedAt h e t1`. |
| `recognized` | `PolicyHistory -> Engagement -> Book -> Nat -> Amount` | `min(funded(t), earnedAt(t))` (Q-S4-U8-1). |
| `unearned` | `PolicyHistory -> Engagement -> Book -> Nat -> Amount` | Residual `funded(t) - recognized(t)` (`recognized <= funded`, Q-S4-U8-1). |
| `withdrawable` | `PolicyHistory -> Engagement -> Book -> Nat -> Amount` | Residual `recognized(t) - withdrawn(t)` (`withdrawn <= recognized <= funded`, Q-S4-U8-1). Amount-level helpers in `domain/domain.lang`: `settleAmount`, `disputeFirm`, `disputeClient`. |
| `open`, `countersign` | `Env -> State -> ... -> Sum Refusal (Prod State (List Out))` | Client opens engagement (`start <= end`); firm countersigns (`countersignedAt = now`). |
| `fund` | `Env -> State -> Id -> Amount -> Sum Refusal (Prod State (List Out))` | Client transfers ERC-20 into custody (emits `Out` `pull` effect, lowered to `transferFrom` after `SSTORE`s, reverting with boundary code `TOKEN_CALL` on failure); `funded += amount`; identity on earned history. |
| `settle` | `Env -> State -> Id -> Sum Refusal (Prod State (List Out))` | Firm settles `w = withdrawable(now)` across `push`, `pull` or `stream`; `withdrawn += w`. |
| `cancel` | `Env -> State -> Id -> Sum Refusal (Prod State (List Out))` | Client or firm sets `cancelledAt = now` (only while `now < end`), stops future accrual, and escrows `unearned` until an arbiter verdict (Q-S4-7); firm keeps recognized amount. |
| `dispute` (`arbitrate` in `examples/retainer.lang`) | `Env -> State -> Id -> Nat -> Sum Refusal (Prod State (List Out))` | Fixed arbiter splits `unearned` residual only by verdict `v` basis points (`checkBps`); never rewrites recognized revenue. Named `arbitrate` in `examples/retainer.lang` because `dispute` is the `Dispute` constructor (rule R4, Q-S4-U11-3). |
| `close` | `Env -> State -> Id -> Nat -> Sum Refusal (Prod State (List Out))` | In S4 (Q-S4-6, Q-S4-U11-4): closes only at `T = now` when uncancelled and `now >= end`, or when cancelled and a verdict is given; pays final withdrawable to the firm and refunds `unearned - disputed` to the client (`refundedOf` history map). |
| `amend` (`amendPolicy` in `examples/retainer.lang`) | `Env -> State -> ... -> Sum Refusal (Prod State (List Out))` | Closed in S4 (always returns `inl refuseAmend`, S1-3). Named `amendPolicy` in `examples/retainer.lang` because `amend` is reserved in the DAO signature table (`REFUSE_SIG`, Q-S4-U11-5). In later slices, verifies full governance STARK proof on chain (S1-3, S1-4, S1-12) and appends `(now, policy_new)` to policy history (`REFUSE_HISTORY_WRITE`). |
| `mkModel`, `mkPrompt`, `mkGenome`, `seedFromRoot`, `infer`, `score`, `govSelect`, `govCrossover`, `govMutate`, `govEvolve`, `govProve`, `govVerify`, `govAmend` | Governance operations (S8 port of upstream S9, plus S9/S10 proof generation and verification) | Deterministic pure-integer `NMOD` v1 inference, `SCORER` v1 scoring, SHA-256 counter-DRBG genetic algorithm (`pop <= 32`, `gens <= 64`, elitist argmax with lowest-index tie-break), full STARK proving and verification, and atomic candidate DB transaction admission (`langc amend`, S1-2). |
| `true`, `false`, `boolIf`, `boolNot`, `boolAnd`, `boolOr`, `boolXor`, `boolEq` | `true, false : Bool`; `boolIf : Bool -> A -> A -> A`; `boolNot : Bool -> Bool`; `boolAnd, boolOr, boolXor, boolEq : Bool -> Bool -> Bool` | `Bool` logic of the ZK guest surface (S6a). The type `A` of `boolIf` comes from the expected type or from the second argument. |
| `u32Add`, `u32Mul`, `u64Add` | `u32Add : (a b : U32) -> U32AddFits a b -> U32`; `u32Mul : (a b : U32) -> U32MulFits a b -> U32`; `u64Add : (a b : U64) -> U64AddFits a b -> U64` | Exact word arithmetic under S1-9. The third argument is a static no-overflow proof. A program writes the proof `fits` when the two operands are literals and the result is in range; else the checker gives `REFUSE_TRAP`. There is no run-time trap. |
| `U32AddFits`, `U32MulFits`, `U64AddFits`, `u32AddFits`, `u32MulFits`, `u64AddFits` | `U32AddFits, U32MulFits : U32 -> U32 -> Type 0`; `U64AddFits : U64 -> U64 -> Type 0`; `u32AddFits : (a b : U32) -> Option (U32AddFits a b)`, and the same form for `u32MulFits` and `u64AddFits` | The no-overflow proof types, and the operations that decide them for values that are not literals (`none` when the result is out of range). |
| `u32Eq`, `u64Eq`, `u32ToU64` | `u32Eq : U32 -> U32 -> Bool`; `u64Eq : U64 -> U64 -> Bool`; `u32ToU64 : U32 -> U64` | Word equality and the exact change from 32 to 64 bits. |
| `nonZero`, `nonZeroValue` (S6a extension) | `nonZero : A -> Option (NonZero A)`; `nonZeroValue : NonZero A -> A` | `A` is `Nat`, `U256`, `U32`, `U64` or `F p`. `nonZero` gives `none` for the value 0. |
| `fZero`, `fOne`, `fAdd`, `fSub`, `fMul`, `fNeg`, `fInv`, `fEq`, `fFromU64` | `fZero, fOne : (p : FieldId) -> F p`; `fAdd, fSub, fMul : (p : FieldId) -> F p -> F p -> F p`; `fNeg : (p : FieldId) -> F p -> F p`; `fInv : (p : FieldId) -> NonZero (F p) -> F p`; `fEq : (p : FieldId) -> F p -> F p -> Bool`; `fFromU64 : (p : FieldId) -> U64 -> F p` | Field arithmetic modulo the modulus of `p` (`src/base/field.c`). The field identifier is an explicit first argument. `fInv` takes a `NonZero (F p)` argument, thus there is no division by 0; an `F p` argument that is not `NonZero` gets `TYPE_MISMATCH`. |
| `mkStmt`, `stmtPub`, `mkWitness`, `witnessVal` | `mkStmt : (P : Type 0) -> P -> Stmt P`; `stmtPub : (P : Type 0) -> Stmt P -> P`; `mkWitness : (W : Type 0) -> W -> Witness W`; `witnessVal : (W : Type 0) -> Witness W -> W` | The wrappers for the public statement and the private witness of a relation, and their projections. |
| `zkProve` | `(P W : Type 0) -> (r : P -> W -> Type 0) -> (s : Stmt P) -> (w : Witness W) -> r (stmtPub P s) (witnessVal W w) -> Proof` | The proof form of the ZK guest surface (Q-S6-1). The last argument is evidence that the relation `r` holds on the statement and the witness (`refl` for a `Path` relation that is true). The checker refuses a term without such evidence (`PATH_END` or `TYPE_MISMATCH`). `langc eval` keeps a `zkProve` term as a value that holds its 6 arguments; S6a makes no proof bytes. The flags `--plonkish` and `--air` (S6b) lower the relation to a circuit. |

Domain laws expressed as Cubical paths (S2/S4, Q-S4-U8-1):

- **Instrument equivalence**: `[[push]] = [[pullI]] = [[stream]]`
  (`[[scheduled]]` in `DESIGN.md` reads as `[[push]]`, reading R-3).
  Universal `entryAccrual` and `settleAmount` equalities across `push`,
  `pullI`, and `stream` hold by `refl`.
- **Period additivity**: `earnedAt(t2) = earnedAt(t1) + earnedSpan(t1, t2)`
  for `t1 <= t2`. Under Q-S4-U8-1 (the audited U256 law table stays at 8
  rows, R-2), universal `periodAdd` carries an explicit monotonicity `Path`
  premise `Path Flag (u256Le (earnedAt h e t1) (earnedAt h e t2)) flagYes`
  and fits witness (`u256AddSubCancel`), with per-segment monotonicity
  (`segTermMono`) proved by `u256MulDivMono`.
- **Custody**: `recognized <= funded`, `recognized <= earnedAt`, post-settle
  `withdrawn <= funded`, `withdrawn <= earnedAt`, `balance = unearned`, and
  `disputeFirm` + `disputeClient` acting on the `unearned` residual only.
- **Causality**: an `amend` at `t*` acts on `(t*, end]` only; rule D-9
  (`REFUSE_HISTORY_WRITE`) admits `history` on `Nat`, `U256`, `Map K V` with
  `V` in `{Nat, U256}` (per-key `natAdd`/`u256Add` only), and word `List E`
  (keep or single `cons`). Parallel `history` lists append together or not at
  all, and the first `history` list in declaration order is the time list
  whose new head must be `now e`.

### 6.1 The definition of `earned`

The policy history is an ordered list of proven entries `(t_i, policy_i)`.
Entry `i` is in force on `(t_i, t_(i+1)]`; the last entry is in force after
`t_i`; before the first entry, the rate is zero.

The accrual interval of entry `i` for engagement `E` at time `t` is the
intersection of:

- the interval where entry `i` is in force,
- the window of `E` and the window of `policy_i`,
- the interval from `countersignedAt` to `cancelledAt`,
- the interval up to `t`.

Entry `i` adds zero if its interval is empty or `paused` is set in `Auth`.
Otherwise, for `(a, b]`, it adds `G(b - S) - G(a - S)` where `S = start(E)`
and `G` is the cumulative integral of the rate of `policy_i`:

```
G(x) = sum over segments of floor(num * (clamp(x, from, until) - from) / den)
     + sum of amount over masses with at <= x
```

The first accrual interval of `E` includes its start `[S, b]` when policy,
windows and signature authorize accrual at `S`, and adds `G(b - S)` without
subtracting `G(0)` so a mass at offset 0 accrues once at `S`. Later
intervals are left-open `(a, b]` so amendments and later countersignatures
never re-accrue past masses. `G` is always evaluated from the segment start
so a linear stream of deposit `d` across `end - start` earns `d` exactly at
`end`.

### 6.2 Audited U256 path laws (Q-S4-5b, R-2)

`trustee-lang` has no general `axiom` form (`REFUSE_AXIOM`, rule R2). To prove
universal `U256` properties in guest mode without axioms, the checker provides
one closed, audited C table of 8 primitive `Path` constants
(`U256_LAW_TOTAL = 8`, `VIS_GUEST`). The table is closed at S4 close; any new
row requires a USER ruling (R-2).

At closed `U256` words and closed `fits` evidence, when all premises hold and
both endpoints evaluate to the same closed value, each law reduces to `refl`
(canonicity on closed terms). On open arguments, missing `fits` evidence,
overflow, a zero divisor, or a false premise, the law stays neutral and its
`i0` and `i1` endpoints come from its `Path` type.

The differential grid in `test/lawtool.c` tests every row across the 10
boundary and representative `U256` words `0`, `1`, `2`, `3`, `7`, `2^64 - 1`,
`2^64`, `2^128`, `2^256 - 2`, and `2^256 - 1`, plus neutral, quote,
conversion, and negative type checks (3990 pinned checks).

| Name | Statement | Grid row |
| --- | --- | --- |
| `u256AddComm` | `(a b : U256) (w : U256AddFits a b) (v : U256AddFits b a) -> Path U256 (u256Add a b w) (u256Add b a v)` | 10 x 10 grid (70 fitting pairs, 30 overflow stuck) |
| `u256AddAssoc` | `(a b c : U256) (w1 : U256AddFits a b) (w2 : U256AddFits (u256Add a b w1) c) (w3 : U256AddFits b c) (w4 : U256AddFits a (u256Add b c w3)) -> Path U256 (u256Add (u256Add a b w1) c w2) (u256Add a (u256Add b c w3) w4)` | 10 x 10 x 10 grid (524 fitting triples) |
| `u256AddZero` | `(a : U256) (w : U256AddFits a 0u) -> Path U256 (u256Add a 0u w) a` | 10 grid words |
| `u256AddSubCancel` | `(a b : U256) (e : Path Flag (u256Le a b) flagYes) (w : U256AddFits a (u256Sub b a)) -> Path U256 (u256Add a (u256Sub b a) w) b` | 10 x 10 grid (55 `a <= b` pairs, 45 `a > b` stuck) |
| `u256MinSub` | `(a b : U256) -> Path U256 (u256Min a b) (u256Sub a (u256Sub a b))` | 10 x 10 grid (100 pairs) |
| `u256MinComm` | `(a b : U256) -> Path U256 (u256Min a b) (u256Min b a)` | 10 x 10 grid (100 pairs) |
| `u256MinLeft` | `(a b : U256) -> Path Flag (u256Le (u256Min a b) a) flagYes` | 10 x 10 grid (100 pairs) |
| `u256MulDivMono` | `(num k1 k2 : U256) (d : NonZero U256) (e : Path Flag (u256Le k1 k2) flagYes) (w1 : U256MulFits num k1) (w2 : U256MulFits num k2) -> Path Flag (u256Le (u256Div (u256Mul num k1 w1) d) (u256Div (u256Mul num k2 w2) d)) flagYes` | 10^4 grid (2916 valid quadruples, 3 stuck guards) |

## 7. Target and instance encoding

One target flag per `langc build PROG <TARGET> OUT` call. Run targets `--native`
and `--c99` are excluded (`design/DESIGN.md` section 5, Q1); `langc eval`
is the reference evaluator for differential checks.

Use this build command.

    langc [--kit] build PROG [--evm OUT | --wasm OUT | --esm OUT | --plonkish OUT | --air OUT | --riscv OUT | -o OUT] [--runtime]

From S5 the run target flags are `--evm OUT`, `--wasm OUT` and `--esm OUT`
(Q-S5-2). The S6b circuit target flags are `--plonkish OUT` and
`--air OUT` (`src/plonkish.c`, `src/air.c`). The S7 RISC-V target flag is
`--riscv OUT` (`src/rv_lower.c`, `src/riscv.c`). `-o OUT` and a bare
`langc build PROG` stay as EVM aliases. `--runtime` is legal only with the
EVM target. `langc build` refuses `--native`, `--c99`, two target flags in
one call, and `--runtime` with `--wasm`, `--esm`, `--plonkish`, `--air`
or `--riscv`. For circuit targets, `circuit_lower_program` in
`src/circuit.c` selects proof definitions; for `--riscv OUT`,
`rv_lower_program` in `src/rv_lower.c` selects pure scalar definitions
(section 7.2). `langc abi` stays a separate command.
A refusal leaves `OUT` absent or unchanged. `src/main.c` writes to a
temporary file and copies it to `OUT` only on success. If the copy or
close fails, it removes the partial file. For the run targets,
`lower_build_target` of `src/lower.c`
makes one `LowerContract` (the IR program, the initial storage pairs and the
view flags; `src/lower.h`) and gives it to the writer of the selected run
target. `src/ir.h` did not change in S5, S6b or S7.

### 7.1 Run targets (T1)

1. **EVM bytecode (`--evm OUT`)**: emits creation and runtime bytecode plus
   Solidity JSON ABI with static per-entry gas bounds.
   - **Storage layout**: words, word `List`s, and word `Map`s only (no new
     storage forms, Q-S4-4): `Model commitment` (32-byte digest of the
     admitted governor model), `Policy history` as parallel `history` word
     `List`s (first `history` list is the `now e` time list), `Engagement
     counter`, `Engagements` and `Book` fields as one `Map Nat word` per
     field (`history` on `Nat`/`U256` counters), and per-engagement close and
     dispute maps (`closedOf`, `verdictOf`, `history` `disputedOf`, `history`
     `refundedOf`; `close` runs only at `T = now` and S4 has no funding log per
     Q-S4-6 and Q-S4-U11-4). No `Member addresses` and no `Ballots` array.
   - **Entries**: `open`, `countersign`, `fund`, `settle`, `cancel`,
     `dispute`, `close`, `amend` (no `cast`). Views: `earned`, `recognized`,
     `unearned`, `withdrawable`. In `examples/retainer.lang` (kit mode,
     Q-S4-U11-1), the entry `dispute` is `arbitrate` (Q-S4-U11-3, rule R4)
     and the entry `amend` is `amendPolicy` (Q-S4-U11-5, `REFUSE_SIG`). Its
     views are `fundedView`, `withdrawnView`, `earnedView`, `unearnedView`,
     `balanceView` and `escrowView`. The operation `earned` is `earnedAt`
     in `domain/domain.lang` (Q-S4-U8-2, rule R4 of section 2). At S4
     close, `langc build --evm` does not emit `examples/retainer.lang`.
     Each of `settle`, `arbitrate` and `close` is larger than the
     24,576-byte runtime limit alone. The cause: `src/lower.c` has no
     sharing or common subexpression elimination (CSE) of beta-reduced
     normal forms. The retainer EVM rows move to a post-S4 sharing/CSE
     slice (Q-S4-U12-3, O19). Until then, the `langc run` rows of
     `test/run/retainer.script` cover the retainer entries. From S5, the
     Wasm and ESM columns of the 3-way `retainer` row of `test/grid4.sh`
     also cover them (Q-S5-6).
   - **Checks-effects-interactions and ERC-20**: state writes precede token
     `CALL`s. `pay` and `pull` items in `List Out` lower to `IR_STMT_CALL`
     (`transfer` and `transferFrom`) executed after all `SSTORE`s; the EVM
     wrapper accepts a 32-byte word 1 or empty return data when
     `EXTCODESIZE > 0`, and otherwise reverts the transaction with boundary
     refusal `Refusal(4)` (`TOKEN_CALL`), rolling back state writes.
   - **No-trap EVM encoding (S1-1)**: each entry returns a sum of a typed
     `Refusal` and `(State, List Out)`. At the entry boundary only, the
     refusal arm encodes as `REVERT` carrying the 36-byte custom error
     `Refusal(uint256)` (4-byte selector `0xf9f116ec` followed by the 32-byte
     big-endian `uint256` code) with state unchanged, and the JSON ABI
     declares `error Refusal(uint256 code)`. Emitted runtime bytecode contains
     one shared `REVERT` block, zero `INVALID` (`0xfe`), zero `Panic`, zero
     `Trap()` (`0xae96083a`), zero untyped empty `REVERT`, and no unbounded
     loop.

     | Code | Name | Meaning |
     |---|---|---|
     | `0` | `BAD_CALLDATA` | Call data shorter than 4 bytes or shorter than `4 + 32 * N` for the matched entry or view. |
     | `1` | `CALL_VALUE` | Nonzero ETH `CALLVALUE`. |
     | `2` | `DIRTY_ARG` | Nonzero high bits above the scalar width (`Nat` 64, `Flag` 1, `Addr` 160). |
     | `3` | `UNKNOWN_SELECTOR` | Call data selector does not match any entry or view. |
     | `4` | `TOKEN_CALL` | Failed ERC-20 `CALL` or invalid token return data. |
     | `5` | `LIST_FULL` | Fixed-capacity list overflow. |
     | `6` | `NONE` | `Option` entry returned `none`. |
     | `7..15` | Reserved | Reserved for host boundary refusals. |
     | `16 + i` | Guest `Refusal` | Constructor `i` of the contract `Refusal` family (`REFUSAL_CODE_BASE + i`). |
   - **Caps (Q-S4-12, Q-S4-U12-1, Q-S4-U12-2)**: `src/ir.h` sets two global
     caps. `LIST_MAX = 64` is the maximum length of a `List` state field. A
     push at the cap refuses with code 5 `LIST_FULL` on EVM and prints
     `full` in `langc run`. An `init` list longer than 64 gives
     `REFUSE_LOWER`. `TOKEN_GAS_CAP = 100000` is the gas that each ERC-20
     `CALL` forwards (it replaces `GAS`).
   - **Static gas bound (Q-S4-12)**: an emit-time IR cost walk gives one
     upper bound per entry and view. These are the rules:
     - A block costs the sum of its statements.
     - `IF` costs its condition plus the larger arm.
     - `REPEAT` costs its setup plus `LIST_MAX` times its body.
     - `CALL` costs `2600 + TOKEN_GAS_CAP`. A token call also adds the
       `EXTCODESIZE` check.

     Each function item of the JSON ABI carries the
     bound as `"gas":N`. The gate checks that each measured `gasUsed` is at
     most the bound.
   - **Opcode scan (Q-S4-11, D-S4-U12-1)**: `build/evmscantool` walks the
     creation code and the runtime code and skips `PUSH` data. It fails on
     `INVALID` (`0xfe`), on any opcode undefined on Shanghai, on a truncated
     `PUSH`, on any `PUSH4` to `PUSH32` encoding of `0xae96083a` (`Trap()`)
     or `0x4e487b71` (`Panic(uint256)`), and on a `REVERT` outside the pinned
     blocks starting at a decoded instruction boundary. Runtime code has
     exactly 1 `REVERT`, at the end of the 18-byte `Refusal(uint256)` block.
     The creation code must have a non-empty init prefix ending with the
     runtime code, and its init prefix has at most 1 `REVERT`, at the end of
     the call-value block `5b5f5ffd` (`JUMPDEST PUSH0 PUSH0 REVERT`). At S4
     close the scan passes on every built EVM contract: zero `INVALID` and
     zero `Trap()`.
   - **Proof erasure**: Cubical domain path proofs erase before lowering.
     Governance proofs do not erase: `amend` invokes the on-chain STARK
     verifier before updating policy history.
2. **Wasm module (`--wasm OUT`)**: a Wasm 1.0 MVP binary with no trap
   (Q-S5-3, Q-S5-4; port of upstream S2/S5).
   - **Words**: each IR value is one 256-bit little-endian word of 4 `i64`
     limbs in a fixed 32-byte slot of linear memory. `mul` uses widened
     32-bit products. `divmod` is a 256-step shift-subtract loop and gives 0
     for divisor 0, thus the module has no Wasm division trap. The module
     computes Keccak-256 itself.
   - **Memory**: one fixed linear memory (`min == max`), exported as
     `memory`. Arguments are at `__args_ptr` (0, a maximum of 32 words) and
     the view result is at `__ret_ptr` (1024). The caller gives no pointer.
   - **Host ABI**: 6 imports from `"env"`: `now`, `caller`, `sload`,
     `sstore`, `log` and `token_call` (`kind` 0 is `transfer`, `kind` 1 is
     `transferFrom`; result 1 is success).
   - **Exports**: `__init` writes each initial storage pair through
     `sstore`. Each entry and view is one function with result `i32`: 0 for
     success, or a refusal code of the table above (2 `DIRTY_ARG`, 4
     `TOKEN_CALL`, 5 `LIST_FULL`, 6 `NONE`, `16 + i`).
   - **Scans**: `build/notraptool` (opcode list `src/wasmop.h`) permits no
     `unreachable`, `memory.grow`, `call_indirect` or float opcode, no
     unguarded `i64.div_u` or `i64.rem_u`, no call cycle and no data segment
     out of the memory bounds. `wasm-validate` also checks each module.
3. **JS ES module (`--esm OUT`)**: one ES module with `BigInt` 256-bit words
   (`BigInt.asUintN(256, ...)`), no `throw`, and Keccak-256 in the module
   (Q-S5-3; port of upstream S5).
   - **Host ABI**: each export takes a `host` object with the same 6 hooks
     as the Wasm target.
   - **Exports**: `initStorage` (the initial storage pairs), `__init(host)`
     and one function for each entry and view. Each function returns
     `[status, value]`: `[0n, 0n]` for stop, `[0n, value]` for a view result
     and `[code, 0n]` for a refusal.
   - **Scan**: `build/esmtool` permits no `throw`, `eval`, `Function`,
     `new` of an `Error` type, dynamic `import(`, unguarded `JSON.parse`,
     `/=`, `%=`, unguarded `/` or `%`, and no bare number that is not a
     `BigInt`. The widths in `BigInt.asUintN(64, ...)`,
     `BigInt.asUintN(256, ...)` and `new BigUint64Array(W)` are the
     exceptions.

**Host rollback (Q-S5-3).** On Wasm and ESM the host makes a snapshot of
contract storage, token balances and logs before each call. It keeps the
changes on status 0 and restores the snapshot on a nonzero refusal code.
`test/run-wasm.mjs` and `test/run-esm.mjs` are the two thin drivers that do
this in the gate. They are the only Node files of the gate (Q-S5-1). Shell
scripts and C tools do all comparison and scan work.

**Differential grid (Q-S5-5, Q-S5-6, Q-S5-7).** `test/grid4.sh` compares
`langc run`, EVM, Wasm and ESM on all 14 built EVM contracts: the 10
`test/evm.sh` chains, `contract`, `sum-call`, `state-no-history`, the 21
mock ERC-20 rows of `test/diff.sh` (modes 0, 1, 2, 3, 4 and no code),
initial storage, and 5 dirty argument refusals. The EVM column is the
`geth evm` path of S4 (`test/evmchain.sh`), and `test/evmtool.c` stays the
`IR_OP_KECCAK` unit test. `examples/retainer.lang` is a 3-way row
(`langc run`, Wasm, ESM) on `test/run/retainer.script`; its EVM column stays
open (O19). At S5 close the grid has 56 checks and 0 failures, and the Wasm
and ESM scans pass on 15 of 15 programs.

### 7.2 Proof forms (T2) and the governance proof path

| Form | CLI flag | Specification |
|---|---|---|
| PLONKish, AIR | `--plonkish OUT`, `--air OUT` | One constraint IR and two JSON writers. The compiler checks each witness before it writes JSON. The gate checks the file independently. |
| RISC-V zkVM ELF | `--riscv OUT` | Static RV64IM ELF64 for the SP1 `v6.3.1` ABI (Q-S1-10). Use `build/rvtool OUT --check` and `build/rvtool OUT --run`. |
| zkml Circuit IR | `--zkml OUT` | Model forward pass emitted as `zkml-lang` Circuit IR word stream with LLZK/Halo2/Plonky3 printers (S9). Constrains `SCORER` v1 `score` and, under the reading of S1-3 below, `NMOD` v1 `infer`. |
| EVM verifier bytecode | `--verifier OUT` | On-chain verifier bytecode gating `amend` (S10), using only `KECCAK256`, `MULMOD`, `ADDMOD` (and at most modular exponentiation precompile `0x05`), never BN254 curve or pairing precompiles `0x06`, `0x07`, `0x08` (S1-12). |

#### Circuit files (S6b)

Each circuit entry is a closed top-level `Proof` definition. Its body
must call `zkProve` with a closed `mkStmt` and `mkWitness`. The relation
must reduce to a `Path`. A program can contain a contract and proofs.
The circuit targets skip the contract. The run targets skip the proofs.
For example, `test/circuit-coexist.lang` builds on EVM, Wasm, ESM and
PLONKish.

The compiler writes a JSON object with a version key, `field` and a
`circuits` array. Each array item pairs a `circuit` with its `witness`.
The file contains the witness values. Keep it private if the witness
is private. The file does not prove an amendment.

| Flag | Version key and value | Field | Constraints |
|---|---|---|---|
| `--plonkish` | `"trustee-plonkish":1` | `"bn254-fr"` | Polynomial gates, copies and lookups over BN254 Fr |
| `--air` | `"trustee-air":1` | `"goldilocks"` | Boundary and transition constraints on a trace of `2^k` rows |

For example, run these commands from the repository root.

    build/langc build examples/circuit-bn254.lang --plonkish bn254.json
    build/sattool bn254.json
    build/langc build examples/circuit-goldilocks.lang --air goldilocks.json
    build/sattool goldilocks.json

| Refusal | Cause |
|---|---|
| `CIRCUIT_ENTRY` | No proof, an open proof, or an invalid entry form |
| `CIRCUIT_FIELD` | The field does not match the target |
| `CIRCUIT_LOWER` | The relation uses an unsupported type, operation or contract value, or exceeds a limit |
| `CIRCUIT_UNCONSTRAINED` | A witness value has no constraint |
| `CIRCUIT_UNSAT` | The witness fails a constraint |

For E-5, `cir_check` checks each circuit in memory before either writer
runs. In the gate, `build/sattool` reads the JSON and checks the
constraints independently. `build/cirtool` tests 8 hand-built cases,
8 faults in lowered circuits and 2 JSON cases. The circuit gate runs
16 witness cases per writer and 2 public-input cases per writer. For
AIR it requires 8 rows at `k = 3` for 5 public values and 64 rows at
`k = 6` for 33. This checks trace growth and the last padding cell.

The gate builds each of these files twice. Both SHA-256 digests must
match the value in the table.

| File | SHA-256 |
|---|---|
| `bn254.json` | `d4976f6447ff274cae8967cad0b125e772f87942dc7dffbccc843208a8fc72b9` |
| `grid-bn254.json` | `c55fc94e59298a78e983ceb31e672a2059fc34265b87d6f45b31e1dae96ac06b` |
| `goldilocks.json` | `6240830bca4cb129593426ce8986ef8b64ac14331de46483c97b0a2d1470da09` |
| `grid-goldilocks.json` | `a44673ec24f21c7b498af4ef397211019f3d7f0ea69193ae4807856f176f299a` |

#### RISC-V scalar guest (S7)

Use `langc [--kit] build PROG --riscv OUT`. The default mode is guest.
Select the same mode for `langc eval`. The compiler checks the entire
source. It exports pure program definitions in source order, including
constants. Each entry has 0 to 32 arguments and one result. Each type
at this boundary must be `Nat` or `Flag`. State, effects, views, proofs,
library definitions and other signatures have no entry. A contract,
a proof and scalar functions can share one file.

The compiler applies each selected definition to neutral arguments.
It lowers the remaining operations to the common IR. Subtraction stops
at zero. Comparisons use unsigned words. Addition and multiplication
require evidence that the result fits. A carry or a nonzero high
product selects `none`. Division and remainder require a nonzero
divisor. The compiler keeps each operation on the path with its
evidence. It can lower `flagIf`, internal `Option` elimination, `map`
and `bind`. It refuses an unsupported operation in any selected body,
even a wide comparison with a `Flag` result. It never emits a partial
entry list. The writer checks the IR again before it emits code.

**Call format.** Use the table in this ELF. Send one private hint of
little-endian unsigned 64-bit words. The first word is the zero-based
entry index. The arguments follow in parameter order. A call with no
arguments still needs the index. The length is `8 * (1 + arity)` bytes.
The guest checks the length, index and arity before it checks each
`Flag`. Every 64-bit word is a valid `Nat`.

The guest writes one public record of 24 bytes. Its three words use
the same byte order. Let M be 18446744073709551615.

| Call | Index | Status | Value | Host output line |
|---|---|---|---|---|
| Success | Selected index | 0 | Nat or Flag (0 or 1) | Unsigned decimal value |
| Correct shape with a Flag above 1 | Selected index | 1 | 0 | `Refused` |
| Missing hint, bad length, unknown index or wrong arity | M | 2 | 0 | `status 2` |

For `examples/entries.lang`, `discount 3 5` and `cheap 101` both print
`0`. Their records are `(0,0,0)` and `(1,0,0)`. The call `pick 2 4 9`
gives `(2,1,0)`. The short call `pick 2 4` gives `(M,2,0)`. Check the
index and status before use of the value. The record contains no
separate commitment to the arguments. A source change can move an
entry. Pin the whole ELF or a trusted name map. The load image alone
does not bind the names in the note.

**SP1 calls.** Each ECALL follows `addi x5,x0,CODE`. The guest uses
these six codes in order. The arguments are in a0, a1 and a2.

| Call | Code | Rule |
|---|---|---|
| HINT_LEN | `0xf0` | Get the length in x5, or M for no hint. |
| HINT_READ | `0xf1` | Read once into a fresh page only for a multiple of 8 from 8 to 264 bytes. Supply the exact length. Reserve one extra word. |
| WRITE | `0x02` | Write 24 bytes from the start of BSS to file descriptor 13. |
| COMMIT | `0x10` | Hash exactly those bytes with SHA-256. Send indices 0 to 7 and the corresponding little-endian 32-bit digest words with zero extension. |
| COMMIT_DEFERRED_PROOFS | `0x1a` | Send indices 0 to 7 with value 0. |
| HALT | `0x00` | Halt with code 0 for all three records. |

**ELF and entry table.** The file is little-endian ELF64, version 1,
`ET_EXEC`, `EM_RISCV`, flags 0. It has no section table, interpreter
or timestamp. The 64-byte header precedes four 56-byte program
headers. The first three are 4096-byte aligned loads. Let P be the
text size rounded up to a page and X be `0x78001000`. The entry is
an aligned instruction in text. All gaps contain zeros.

| Header | File offset | Address | Contents |
|---|---|---|---|
| RX | 4096 | X | Four-byte instructions |
| R | 4096 + P | X + P | 288 bytes of SHA-256 constants |
| RW | 0 | X + P + 4096 | No file bytes. BSS holds the 24-byte record and 256 bytes of scratch space. |
| R, PT_NOTE | 4096 + P + 288 | 0 | 20 bytes plus the descriptor. The file ends here. |

The hint page follows the BSS page and lies outside all loads. The
1 MiB stack ends at `0x78000000`. The note has name size 8, descriptor
size in bytes, type 1 and owner `TRUSTEE` with a final NUL. The
descriptor starts with version 1 and the entry count. For each entry,
write the name length, ASCII name without NUL, arity, result tag and
one tag byte per argument. Use little-endian u32 for all numbers
except the argument bytes. Tag 0 means Nat and tag 1 means Flag.
Pad each name and each argument list with zeros to four bytes. Names
are unique identifiers. The first character is a letter or underscore.
Later characters can also be digits or apostrophes.

| Limit | Inclusive maximum |
|---|---|
| Entries, name bytes, locals per function including parameters | 1024, 255, 255 |
| Active levels including the root, visits per module traversal | 200, 524288 |
| Instructions, descriptor bytes, file bytes | 262144, 307208, 1360188 |
| Host instructions per call, raw hint bytes, text bytes before LF | 20000000, 4096, 1024 |

**Failures.** Use one output flag. A repeated or conflicting flag,
missing path, stray argument or `--runtime` with `--riscv` gives
`USAGE` and exit 2. The front end keeps its own diagnostics. An empty
entry list, unsupported body or invalid IR gives `REFUSE_LOWER`.
Depth, other limits and allocation failures give `RISCV_DEPTH`,
`RISCV_LIMIT` and `OOM` respectively. These refusals exit 1 before
the compiler opens OUT. An absent file stays absent. An existing file
keeps its bytes. A write failure gives `IO_WRITE` and exit 2. Cleanup
after an output write failure applies only to a regular file. A
successful file build writes nothing to stdout.

The independent host checks the entire image before execution. It
reports `RV_ELF` for layout or table errors, `RV_OPCODE` for invalid
instructions or transfers, and `RV_ECALL` for invalid call sites or
protocol. `RV_MEM` and `RV_FUEL` cover memory and execution limits.
`RV_COMMIT` and `RV_EXIT` cover publication, digest, result and halt
errors. Each gives exit 1. Bad host input gives `USAGE` and exit 2.
Each verified record gives one line. A batch of valid records exits
0, including refusals and malformed binary calls. This local test
does not prove execution on SP1 or authorize an amendment.

#### Governance proof path (S1-2, S1-3, S1-4, S1-12)

- **Amendment unit (S1-2)**: one mechanism: a candidate database
  transaction repointing a name. A contract policy amendment is the case
  where the name is the contract policy. One proof statement covers both.
- **Closure of `amend` (S1-3)**: the `amend` entry stays closed until a
  full proof of the model inference exists. A proof of only the model
  commitment, the genetic algorithm and winner admission does not open
  `amend`; the policy stays at the last proven one.
  *Assistant reading of "full" (the USER can overrule this reading)*: the
  proof constrains every `infer` call (`NMOD` v1) and every `score` call
  (`SCORER` v1) of the genetic algorithm run, together with the model
  commitment, the genetic algorithm transitions and the admission of the
  winner.
- **In-repo TinyCC prover (S1-4)**: the prover is a C program in this
  repository built by TinyCC (`tcc`). There is no external prover binary
  and no prover pin. Each prover run obeys the 4,000,000,000-byte peak
  memory limit; if a model's full inference proof does not fit the machine,
  `amend` stays closed for that model.
- **Proof system (S1-12)**: *assistant choice under USER delegation
  ("Please find and choose a post-quantum eligible proof system"); the USER
  can overrule this choice*: a transparent hash-based STARK:
  - Constraint IR over the BN254 scalar field Fr (2-adicity 28; field only,
    no BN254 curve and no pairing), matching the PLONKish printer and the
    Poseidon2 definition hash (S1-8) so definition hashes open natively and
    each field element fits one 256-bit EVM word (`MULMOD`/`ADDMOD`).
  - Low-degree test: FRI over Reed-Solomon codes with a proximity threshold
    below the Johnson bound. The query count follows from the concrete
    soundness bound (`docs/PLAN.md`, S1-12).
  - Commitments and Fiat-Shamir: Keccak-256 Merkle trees with full 32-byte
    digests (`src/keccak.c` in host; `KECCAK256` opcode on EVM).
  - No trusted setup, no elliptic curve, no pairing precompiles `0x06`,
    `0x07`, `0x08`. The post-quantum soundness analysis must account for
    Fiat-Shamir in the quantum random oracle model, with Keccak-256
    instantiating the oracle, and the chosen FRI parameters. WHIR is a
    noted later replacement behind the same constraint IR.

## 8. Host and target

- **Host and tools**: `tcc-evm-contract` kit seeded from `lang-template`
  `5265a2a` (seed commit `24b3833`). Compiler host: `tcc 0.9.28rc
  2026-09-04 mob@0fb54300 (AArch64 Darwin)`. Syntax check: `Apple clang
  21.0.0`. EVM test runner: `geth evm 1.14.12-stable`. Wasm and ESM test
  tools (S5): `node v23.10.0`, and `wasm-validate` and `wat2wasm` of WABT
  `1.0.39`. Vendored SQLite:
  `3.54.1` (`vendor/sqlite/PIN`, copied from upstream `2f8bab8`, built
  with `-DSQLITE_DISABLE_INTRINSIC`).
- **Probe facts setting design (`probe/CAPABILITY.md`)**:
  - `langc` takes one file and has no `import`; S3 moves the unit to
    `trustee.db` (section 2). S3 is done: `langc add` commits the
    definitions of one file into the database.
  - `Nat` (u64) and `U256` (256-bit) arithmetic currently trap on overflow
    and division by zero, and EVM emits `Trap()` `0xae96083a`; S2 and S4
    remove all traps (sections 1 and 4).
  - Evaluator stops at 20,000,000 steps (`EVAL_FUEL`, 431.6 MB peak RSS)
    and nesting depth 2000 (`EVAL_DEPTH`, hit by `chain1000`); a flat
    1000-def contract checks, builds and executes in geth `evm` in under
    0.06 s and 28.4 MB (sections 3 and 6).
  - Programs cannot declare `family` (`REFUSE_DATA`) or `axiom`
    (`REFUSE_AXIOM`); base types live in core C or `domain/domain.lang`
    (sections 7 and 10).
  - No `Path` in seed kit; S2 ports the Cubical TT kernel (section 9).
  - SQLite `3.54.1` builds under TinyCC in 0.234 s / 14.4 MB peak RSS and
    passes `PRAGMA foreign_keys = ON` and `checks.checker_hash` controls
    (`PROBE OK sqlite 3.54.1 tables 5 defs 1 foreign_keys 1`). From S3 U2
    the probe uses the 6-table DDL of `src/db/schema.h` and prints
    `tables 6`.
- **Compiler and gate checks**: `make check` runs `tcc -std=c99 -Wall
  -Werror`, `clang -std=c99 -Wall -Wextra -Wswitch-enum -Werror`, all kit
  shell and C gates (examples, parse/check/lower/run/build/dispatch/evm/
  mock/diff, `sqlite-probe` requiring `foreign_keys 1`, and the em-dash and
  en-dash scan outside `design/DESIGN.md`). S5 added `test/notrap.sh`
  (`build/notraptool`), `test/wasm.sh`, `test/esmtool.sh`
  (`build/esmtool`), `test/esm.sh` and `test/grid4.sh`. S6b adds the
  errand-lang circuit gate `test/errand/circuit.lang` (`Q-S6-12`). It runs
  `build/cirtool` and `build/sattool` and checks both targets (section 7.2).
  S7 adds `build/rvchecktool` and the errand-lang RISC-V gate
  `test/errand/riscv.lang`, which invokes `build/rvchecktool` and
  `build/rvtool` to check `--riscv OUT` (section 7.2). Later slices add
  `govtool`, zkml validation, and native + on-chain STARK verification.

## 9. Open items

### S1 rulings (2026-12-07)

- **O1 (`Q-S1-1`, R1)**. RULED 2026-12-07 (USER): "REVERT with typed code
  (Recommended)". Entry-boundary refusal arm encodes as `REVERT` carrying
  the typed refusal code with state unchanged; zero `INVALID`, `Panic`,
  `Trap()` `0xae96083a` or untyped `REVERT`.
- **O2 (`Q-S1-2`, R5)**. RULED 2026-12-07 (USER): "One mechanism: DB
  transaction (Recommended)". Every amendment is a candidate DB transaction
  repointing a name; policy amendment is the case where the name is the
  contract policy.
- **O3 (`Q-S1-3`, R5)**. RULED 2026-12-07 (USER, not the recommended
  answer): "No amend until full proof". `amend` stays closed until a full
  proof of model inference exists; policy stays at the last proven one.
  Assistant reading of "full" (`infer` of `NMOD` v1 + `score` of `SCORER`
  v1 + commitment + GA + admission): open to USER overrule.
- **O4 (`Q-S1-4`, T2)**. RULED 2026-12-07 (USER, not the recommended
  answer): "Prover in C in this repo". In-repo C prover built by TinyCC; no
  external prover and no prover pin.
- **O5 (`Q-S1-5`, R5, R6)**. RULED 2026-12-07 (USER): "Integer C99 NMOD,
  3e9 B (Recommended)". Pure integer C99 `NMOD` v1 (`<= 3,000,000,000` B,
  `int8` weights, `int32` scales, peak memory `<= 4,000,000,000` B) +
  `SCORER` v1 (`<= 4306` B) on TinyCC.
- **O6 (`Q-S1-6`, A1)**. RULED 2026-12-07 (USER): "Private; outward steps
  wait (Recommended)". Repo stays private; outward discovery, payment
  deployments and public flip wait for explicit USER action or go-ahead.
- **O7 (`Q-S1-7`, R2)**. On 2026-12-07 the user selected the upstream
  S2 kernel port.
- **O8 (`Q-S1-8`, R3)**. RULED 2026-12-07 (USER): "Poseidon2 over BN254 Fr
  (Recommended)". 32-byte BE, version element 1.
- **O9 (`Q-S1-9`, R1)**. RULED 2026-12-07 (USER): "Static obligations
  (Recommended)". One canonical form per op with static `AddFits`,
  `MulFits` and `den != 0` obligations; no run-time check or trap.
- **O10 (`Q-S1-10`, T2)**. RULED 2026-12-07 (USER): "RV64IM ELF64, SP1
  v6.3.1 (Recommended)". Static RV64IM ELF64 with 6 pinned syscalls.
- **O11 (`Q-S1-11`)**. RULED 2026-12-07 (USER): "S0 to S13 as planned
  (Recommended)".
- **O12 (`Q-S1-12`, T2)**. DELEGATED 2026-12-07 (USER text: "Please find
  and choose a post-quantum eligible proof system."). Assistant choice
  (open to USER overrule): transparent hash-based STARK (FRI over BN254
  Fr, Keccak-256 Merkle 32-byte digests, Keccak-256 Fiat-Shamir,
  Johnson-bound queries, no setup, no pairing; EVM verifier uses
  `KECCAK256`, `MULMOD`, `ADDMOD` and at most `0x05`, not `0x06`/`0x07`/
  `0x08`).

### Open items for later slices

- **O13** (RULED in S2, `Q-S2-1`: "Host tool limit"). The evaluator step
  limit (`EVAL_FUEL` = 20,000,000) and depth limit (`EVAL_DEPTH` = 2000) are
  limits of the `langc` tool. A program that reaches a limit gets a tool
  diagnostic, not a guest trap (the same ruling as upstream `Q-S2-3`).
- **O14** (RULED in S2, `Q-S2-2`: "Path replaces Eq"). `Eq` and `OP_EQ` are
  removed. `refl`, `sym`, `cong`, `funExt` and `transp` work on `Path`, and
  each guest use of `Eq` was rewritten (the same ruling as upstream
  `Q-S2-4`).
- **O15** (Probe-forced, `probe/CAPABILITY.md` section 7). Placement of
  retainer and governance core types: core in C (`VIS_GUEST`) vs
  `domain/domain.lang`. CLOSED in S4 for the retainer types (Q-S4-1,
  "Hybrid"): the carriers that lowering and the ABI must know (`Bytes32`,
  `Refusal`, and the contract prelude carriers `Env` and `Out`) are in C, and
  the records and the accrual math are in `domain/domain.lang` (section 5).
  The governance types stay core in C by the section 5 row; S8 examines that
  row again when it ports them.
- **O16** (Carried from `retainer-lang` `SPEC.md` O1 to O6 and O9).
  Retainer contract details. CLOSED in S4:
  - Pull-book accounting and window (Q-S4-6): pull `settle` calls
    `transferFrom(client, firm, w)` and adds `w` to `funded` and to
    `withdrawn` together; the accrual window is the intersection of the
    engagement and policy windows.
  - Dispute (Q-S4-7): `cancel` escrows `unearned` until a verdict; the fixed
    arbiter `engArbiter` gives the verdict `v` (`arbitrate`).
  - Non-standard ERC-20 (Q-S4-7, Q-S4-8): success is a 32-byte word 1, or
    empty return data when the callee has code; else boundary refusal
    `TOKEN_CALL`.
  - Policy-history gas growth (Q-S4-12, Q-S4-U12-1): each `history` list
    holds at most `LIST_MAX = 64` entries, and the static gas bound covers
    `LIST_MAX` loop bodies.
  - Engagement signature (Q-S4-7): S4 uses two transactions (`open`, then
    `countersign`). EIP-712 moves to a later slice.
  - Funding log vs `close` (Q-S4-6, Q-S4-U11-4): `close` runs only at
    `T = now`; S4 has no funding log.
- **O17** (S10 measurement). STARK proof byte size, EVM verifier gas,
  prover wall time and prover peak RSS (must stay below 4 GB). Measured in
  S10.
- **O18** (S1-6). Outward adoption actions (MCP registry, live x402
  deployment, AgentFund campaign, public repository flip). Gated on
  explicit USER go-ahead in S12/S13.
- **O19** (S4 U12, Q-S4-U12-3). Retainer EVM size. `settle`, `arbitrate`
  and `close` of `examples/retainer.lang` are each larger than 24,576 bytes
  alone, and three views are approximately 20 KB each. A post-S4 slice adds
  sharing or CSE to `src/lower.c` and then adds the retainer EVM rows
  (build, dispatch, gas bound and opcode scan). Until then the `langc run`
  rows of `test/run/retainer.script` cover the retainer entries. S5 added
  the Wasm and ESM columns for `retainer.lang` (3-way row of
  `test/grid4.sh`, Q-S5-6). The EVM column stays open.
- **O20** (S6 rulings). The compiler uses these rules for circuit entries,
  target selection and the gate.
  - `Q-S6-1` ("Port the zkProve surface"): S6 adds the upstream ZK guest
    surface to the front end (`F BN254`, `F Goldilocks`, `U32`, `U64`,
    `mkStmt`, `mkWitness`, `zkProve`, `Proof`). The flags `--plonkish` and
    `--air` (S6b) lower a `zkProve` relation, not a contract entry. The
    checker changes, and thus `CHECKER_HASH` changes in S6a.
  - `Q-S6-2` ("New src/base/field.c"): the field code (BN254 Fr and
    Goldilocks) is in the new files `src/base/field.c` and `src/base/field.h`
    on top of `src/db/fr.c`. `src/db/fr.c` does not change.
  - `Q-S6-3` ("Verbatim types"): a `zkProve` relation uses `F BN254`,
    `F Goldilocks`, `NonZero` over `F`, `Bool`, `U32`, `U64` and `Prod`, as
    in upstream. A relation that uses `Nat`, `Flag`, `U256`, `Addr` or
    `Bytes32` gets the refusal `CIRCUIT_LOWER` (S6b).
  - `Q-S6-4`. Only closed proof definitions are circuit entries. A contract
    can share their file. A relation cannot depend on state, `Env`, `Out`
    or events. See section 7.2 for the refusal codes.
  - `Q-S6-5`. Use `"trustee-plonkish":1` and `"trustee-air":1` as the
    format identifiers. The reader checks the identifier and the field.
  - `Q-S6-7`. Run the circuit checks as a separate gate after `grid4`.
    Print the counts for each group. `Q-S6-12` specifies the runner.
  - `Q-S6-9`. Put the lowering in `src/circuit.c` next to `src/lower.c`.
    The back end is outside `CHECKER_FILES`. S6b keeps the S6a checker hash.
  - `Q-S6-10` ("S6a surface, S6b circuits"): S6 has two closes and two
    commits. S6a is the guest surface and the field module. S6b is the
    constraint IR, `cir_check`, the two printers, `build/sattool`,
    `build/cirtool`, the flags `--plonkish` and `--air`, and the grid.
  - `Q-S6-11` ("Use `$TMPDIR` + `FAIL` line"): `test/checkerhashcheck.c`
    takes its work folder from `$TMPDIR` (fallback `/tmp`) and prints a
    `FAIL` line when `mkdtemp` or a check fails.
  - `Q-S6-12` ("errand-lang program"): the S6b circuit gate is the
    errand-lang program `test/errand/circuit.lang`, run from `make check`
    through the `Makefile` variable `ERRAND_LANGC`.

### S7 decisions (2026-12-11)

| Ruling | Decision |
|---|---|
| Q-S7-1 | Export pure evaluator functions. Keep contract state and effects on the run targets. |
| Q-S7-2 | Use Nat and Flag at the boundary. Allow internal Option elimination. Refuse an unsupported selected body. |
| Q-S7-3 | Refuse a file with no eligible function. Preserve the output even for an empty or proof-only program. |
| Q-S7-4 | Publish the index, status and value in that order. |
| Q-S7-5 | Use one private hint with a little-endian u64 index and arguments. Resolve indices with the TRUSTEE v1 note. |
| Q-S7-6 | Use (UINT64_MAX,2,0) for a malformed call. Keep status 1 for a bad Flag in a complete call. |

### Work still open after S7

The numbers below are the project issue numbers. O19 above describes
the size limit for item 14.

| Item | Work still open |
|---|---|
| 2 | On an absent database, `langc rename` creates an empty file before it returns `no name`. |
| 3 | Every caller sets `QueryEnv.out_limit` to 0. The gate does not test truncation in `query_rows`. |
| 10 | If two names share a hash, `store_finals` uses only the first outside name to find a member of R. |
| 13 | The gate does not test the `recheck == NULL` refusal for a repoint with dependents. |
| 14 | Each of `settle`, `arbitrate` and `close` exceeds 24576 bytes alone on EVM (`Q-S4-U12-3`, O19). Keep the three-way run, Wasm and ESM row (`Q-S5-6`) until sharing or common subexpression elimination reduces the size. |

## 10. Milestones

The slice plan (`docs/PLAN.md` section 9, S1-11) maps onto M0 to M3:

| Milestone | Slices | Content |
|---|---|---|
| M0 | S0, S1, S2, S3 | Seed (`24b3833`); S1 rulings, `SPEC.md`, host + SQLite probe (`probe/CAPABILITY.md`); S2 Cubical TT kernel port + core/eval trap removal; S3 SQLite codebase database (`src/db/` + queries + `checker_hash`) |
| M1 | S4, S5 | S4 retainer base signature + trap-free EVM lowering; S5 run targets (`--evm`, `--wasm`, `--esm`) and 4-way differential gate |
| M2 | S6, S7, S8, S9, S10 | S6 PLONKish/AIR; S7 RISC-V zkVM ELF; S8 autonomous governor, GA and `GovProof`; S9 zkml Circuit IR (`score` + `infer`); S10 in-repo TinyCC STARK prover, EVM verifier bytecode (`--verifier`) and `amend` |
| M3 | S11, S12, S13 | S11 agent surface (`fmt`, `check --json`, `mcp`, `SKILL.md`, `TOKENS.md`); S12 discovery and payment prep (private); S13 close, final `STATUS.md` and `VALIDATION.md`, full cross-target gate |

Status 2026-12-08: S0 done (`24b3833`, private on `MavenRain/trustee-lang`
with Sponsor ON). S1 done (rulings S1-1 to S1-12 recorded, host + SQLite
probe complete, `SPEC.md`, `probe/CAPABILITY.md` and
`formers/tcc-evm-contract.md` filled). S2 done (rulings `Q-S2-1` to
`Q-S2-5`): the Cubical TT front end (`Path` replaces `Eq`, cell monads and
cocells with `REFUSE_CELL`) is merged with the contract front end, and the
core and the evaluator have no trap (witness arithmetic with `AddFits`,
`MulFits` and `NonZero`; `REFUSE_TRAP` and `REFUSE_TIME`). The EVM lowering
has the minimal bridge of `Q-S2-3` (`IR_OP_ADD_CARRY`, `IR_OP_MUL_CARRY`).
`make check` gives exit 0 with 41 examples, 19 parse refusals, 191 check
refusals, 16 kit-only refusals, 171 evals, 75 EVM chain steps and 32 emit
execution regressions. A mutation check of 33 mutants in
`src/front/check.c`, `src/front/eval.c`, `src/lower.c` and `src/evm.c`
killed 33 of 33.

S3 is done (2026-12-09): the SQLite codebase database (section 2) with
`langc --db PATH` verbs `add`, `export`, `rename` and `query`, the 6-table
schema, Poseidon2 definition hashes, the build-time `checker_hash`, the
update rule with unfold tracking and the stale-row rule. `make check` gives
exit 0 with `db: 61 checks`. A mutation check of 57 mutants (U2 to U9) in
`src/db/` and `src/front/` killed 57 of 57. Next: S4 (base signature).

S4 is done (2026-12-10): the retainer base signature (sections 5 and 6)
and trap-free EVM lowering (section 7.1). S4 admits contracts (including
`Env.now` projections) in guest mode and adds the `Refusal` family with
`Refusal(uint256)` payloads (boundary codes 0 to 6). It removes `Trap()` and
checked arithmetic traps, adds exact unary `Time` with an O(1) non-saturating
64-bit fast path (plus explicit `timeAddCap`, `timeSuccSat`, `timeAddSat`),
and adds the 8 audited U256 path laws (section 6.2). It extends D-9 history
checks to maps and parallel lists (with Env provenance and same-State checks),
adds `Sum` entry lowering with ERC-20 `TOKEN_CALL` handling, and adds
`examples/retainer.lang`. It also adds `build/evmscantool` (Shanghai opcode
table, instruction-boundary pin checks, `PUSH4..PUSH32` selector scan),
`LIST_MAX = 64`, `TOKEN_GAS_CAP = 100000` and ABI `"gas"` bounds. `make check`
gives exit 0 with 47 examples, 19 parse refusals, 230 check refusals, 4
kit-only refusals, 266 evals, `db: 68 checks` and `i3 excluded names: 0 hits`.
The target and tool gates pass with 8 runs, 10 run refusals, `evmscan: 29
checked`, 31 dispatch checks, 131 EVM chain steps, 15 mock rows, 29 diff rows
and 43 emit execution regressions. The grid checks pass with 17598 time checks
and 3990 U256 law checks. A full replay of 33 mutants across U2 to U12 killed
33 of 33. Retainer EVM rows defer to a post-S4 lowering sharing/CSE slice
(O19).

S5 is done (2026-12-10, units U1 to U8; rulings `Q-S5-1` to `Q-S5-7`).
`langc build` has the run targets `--evm`, `--wasm` and `--esm` (sections 7
and 7.1). `make check` gives exit 0 with 47 examples, 19 parse refusals, 230
check refusals, 4 kit-only refusals, 266 evals, `db: 68 checks` and `i3
excluded names: 0 hits`. The S4 target and tool gates pass with 8 runs, 10
run refusals, `evmscan: 29 checked`, 4 builds, 21 lower refusals, 149 build
checks, 31 dispatch checks, 131 EVM chain steps, 15 mock rows, 29 diff rows,
43 emit execution regressions, 17598 time checks and 3990 U256 law checks.
The S5 gates pass with 17 `notrap` checks, 41 `wasm` checks, 20 `esmtool`
checks, 42 `esm` checks and `grid4: 56 checked` with 0 failures. The Wasm
and ESM scans pass on 15 of 15 programs. The U8 replay of the U2 to U7
mutant scripts killed 18 of 18 mutants. The EVM column of
`examples/retainer.lang` stays open (O19). Next: S6.

S6a is done (2026-12-11, units U1 to U4; rulings `Q-S6-1`, `Q-S6-2`,
`Q-S6-3` and `Q-S6-10`, O20). S6a adds the field module (`src/base/field.c`,
BN254 Fr and Goldilocks, `build/fieldtool`), `0x` hex literals (`TOK_HEX`)
and the ZK guest surface of sections 5 and 6 (`Bool`, `U32`, `U64`,
`FieldId`, `F`, `NonZero` on `U32`, `U64` and `F p`, the field operations,
`Stmt`, `Witness`, `Proof` and `zkProve`; 132 `Op` codes in total). S6a adds
no target: the `--evm`, `--wasm` and `--esm` outputs of the 47 S5 examples
are the same bytes as at the S5 commit. `make check` gives exit 0 with 48
examples, 20 parse refusals, 250 check refusals, 4 kit-only refusals, 296
evals, `db: 68 checks`, `i3 excluded names: 0 hits` and `fieldtool: 55
checked`. The S4 and S5 target and tool gates pass with the S5 counts (8
runs, 10 run refusals, `evmscan: 29 checked`, 4 builds, 21 lower refusals,
149 build checks, 31 dispatch checks, 131 EVM chain steps, 15 mock rows, 29
diff rows, 43 emit execution regressions, 17598 time checks, 3990 U256 law
checks, 17 `notrap` checks, 41 `wasm` checks, 20 `esmtool` checks, 42 `esm`
checks and `grid4: 56 checked` with 0 failures). The U4 replay of the U2 and
U3 mutant scripts killed 6 of 6 mutants. The EVM column of
`examples/retainer.lang` stays open (O19).

S6b is done (2026-12-11, U5 to U12). Both circuit targets use the same
constraint IR. Section 7.2 specifies the two formats and the checks.
`make check` passed with 0 failures. The checker hash is unchanged.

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

S7 adds the RISC-V target in section 7.2. The gate kept the S6b
counts above and passed all 24 strict Clang checks.

| S7 gate | Result |
|---|---|
| Compiler | 49 scalar, 30 instruction and 21 image checks passed. |
| Host and CLI | 148 static, 113 execution and 83 CLI checks passed. |
| Execution | All 256 calls matched the evaluator. There were 238 numbers, 18 refusals and 0 mismatches. |
| Public data and files | 5 records and the reset sequence passed. Six checked ELF builds gave three equal pairs with the expected hashes. |

S8 covers the governor, genetic algorithm and `GovProof`.
