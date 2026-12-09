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
| Kit K3 | invalid `state` shape or non-first-order state field | `REFUSE_STATE` |
| Kit K3c | mutation, decrement or reset of a `history` field | `REFUSE_HISTORY_WRITE` |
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
  source files (`src/front/*.c`, `src/front/*.h`, `src/db/tree.c`).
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
| F1, F2, F3 | Front end DONE; EVM build PARTIAL (`Option`/`Prod` state fields refused; no run-time `Sum` ABI yet) | S4 adds ERC-20 `Sum` and typed refusal encoding at entry boundary (S1-1) | O1, O15 |
| F4 | Front end DONE; EVM build PARTIAL (word-typed `List` state field only; `cons` chain over old field or `nil` writes) | Policy history and funding logs use flat append-only storage lists or indexed maps | O15, O16 |
| F5 | Front end DONE over `Option`, `Sum E`, `List`; EVM build PARTIAL (normalizes or lowers first-order) | Contract logic uses `Option` and `Sum` combinators; proofs erase | O15 |
| F6 | Front end DONE; EVM build PARTIAL (right `fold` over `List` state field; `Nat` fold at runtime word position refused) | Bounded stored-list folds for lazy `earned` checkpointing; no unbounded loop | O13, O15 |
| F7, F8 | Front end DONE; EVM build PARTIAL (compile-time normalization only) | Static tables and compile-time folds normalize before lowering | O15 |
| F9 | Front end DONE; EVM build PARTIAL (first-order entries and views only; no run-time closures) | All contract entries and views are first-order word functions | none |
| F12, F13 | Front end DONE on `Path` since S2 (Cubical TT kernel: `Path`, `PathP`, `I`, `transp`, `hcomp`, `Glue`, S1-7); `Eq` is removed (`Q-S2-2`) | Equality proofs use `Path` with `refl`, `sym`, `cong`, `funExt` and `transp`; proofs erase on EVM | O7, O14 |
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
(`IR_OP_ADD_CARRY`, `IR_OP_MUL_CARRY`). S4 removes the EVM `Trap()`
`0xae96083a` block and the empty untyped `REVERT`: after S2, `src/lower.c`
emits no trap statement, and the block stays only as a defense (`Q-S2-3`).

## 4. Structures

- **Monad**: `pure`, `map`, `bind` on `Option`, `Sum E` and `List`.
- **Algebra**: `fold` on `Nat`, `List` and domain families. `unfold` into
  `List` with a `Nat` step limit.
- **Filterable**: `filter` on `Option` and `List` (`filter` on `Sum`
  refuses with `TYPE_MISMATCH`, `test/check/filter-sum.lang`).

Carriers not yet provided by the seed host: cofree duals (cocells, guarded
final coalgebras for `Time -> Amount` accrual behavior and contract state
machines), retainer base types (S4), and governance types (S8).

## 5. Core types

The core types are only those of `design/DESIGN.md`: the retainer domain of
`retainer-lang` `SPEC.md` section 5 (with ballot and Kan governance types
removed), EVM carriers, and autonomous governance types (PLAN R5).

Excluded from `retainer-lang` because PLAN R5 replaces them: `D`, `Ballot`,
`Tally`, `ChoiceRule`, constitution, `Aggregation`.

| Type | Meaning (design section) | Definition |
|---|---|---|
| `Time` | Non-negative continuous time sampled at block time (`DESIGN.md` section 1, `retainer-lang`) | `Nat` (64-bit unsigned seconds). Probe-forced: host `Nat` is u64 (`probe/CAPABILITY.md` section 4). |
| `Amount` | Cancellative commutative monoid with residual subtraction (`DESIGN.md` section 1, `retainer-lang`) | `U256` (256-bit unsigned token units; one ERC-20 token per engagement). Probe-forced: host `U256` is 256-bit (`probe/CAPABILITY.md` section 4). |
| `Segment`, `Mass`, `Rate` | Piecewise locally constant density and Dirac comb impulses for `earned` | `Segment = (from : Nat, until : Nat, num : U256, den : Nat)` with `from <= until` and `den != 0` (S1-9). `Mass = (at : Nat, amount : U256)`. `Rate = (segments : List Segment, masses : List Mass)`. Offsets count seconds from engagement start. |
| `Window` | Accrual time window | `(start : Nat, end : Nat)` with `start <= end` in block time. |
| `Instrument`, `Auth` | Authorization indicator `1_{Auth(E,s)}` and settlement channel | `Instrument = push \| pull \| stream`. `Auth = (instrument : Instrument, paused : Flag)`. Pull selects actor without changing obligation. |
| `Dispute` | Residual split rule | `List Nat`: firm share of `unearned` residual in basis points (`<= 10000`) per verdict `v`. Out-of-range verdict refuses with typed code (S1-1). |
| `Policy` | Governed contract policy | `(rate : Rate, window : Window, auth : Auth, dispute : Dispute)`. Governance decides a policy, not a balance. |
| `Engagement` | Signed scope of work | `(client : Addr, firm : Addr, token : Addr, scopeHash : Bytes32, window : Window, countersignedAt : Option Nat, cancelledAt : Option Nat)`. |
| `Book` | Custody and lazy accrual state | `(funded : U256, withdrawn : U256, history : U256, cursor : Nat)` plus funding log `(time, funded)` and close state `(T_prev, recognized_prev)`. |
| `Addr`, `U256`, `Bytes32`, `Event`, `Refusal` | EVM carriers and typed refusal code (S1-1) | `Addr` (160-bit), `U256` (256-bit), `Bytes32` (32-byte digest or hash), named `Event` (`UnearnedRevenue`), finite sum `Refusal` for entry-boundary refusals. |
| `Model`, `Prompt`, `Genome`, `Population`, `Fitness`, `Seed`, `GovProof`, `GovRefusal` | Autonomous LLM governor, genetic algorithm and governance proof (PLAN R5, `DESIGN.md` section 2) | Core in C (`VIS_GUEST`, probe-forced: programs cannot declare families, `probe/CAPABILITY.md` section 7; S8 ports `notary-lang` S9). `Model` carries static disk size `<= 3,000,000,000` bytes (`NMOD` v1 pure integer C99, `int8` weights, `int32` scales; `SCORER` v1 `<= 4306` bytes; peak memory `<= 4,000,000,000` bytes, S1-5). `Genome` is a candidate DB transaction repointing a name (`Bytes <= 4096` + target name `<= 255` B, S1-2). `Population` has static `pop` (`1..32`) and `gens` (`1..64`). `GovProof` carries a full transparent STARK proof of inference, scoring, GA and admission (S1-3, S1-12). `GovRefusal` carries the 7 `GOV_*` codes. |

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
| `rateAt` | `PolicyHistory -> Time -> Rate` | Rate of the proven policy history entry in force at `s`. |
| `earned` | `PolicyHistory -> Engagement -> Time -> Amount` | Cumulative authorized accrual from `start(E)` to `min(t, end(E))`. Zero before start, nondecreasing in `t` (section 6.1). |
| `recognized` | `Engagement -> Book -> Time -> Amount` | `min(funded(t), earned(t))`. |
| `unearned` | `Engagement -> Book -> Time -> Amount` | Residual `funded(t) - recognized(t)` (`recognized <= funded`). |
| `withdrawable` | `Engagement -> Book -> Time -> Amount` | Residual `recognized(t) - withdrawn(t)` (`withdrawn <= recognized <= funded`). |
| `open`, `countersign` | `Env -> State -> ... -> Sum Refusal (Prod State (List Out))` | Client opens engagement (`start <= end`); firm countersigns (`countersignedAt = now`). |
| `fund` | `Env -> State -> Id -> Amount -> Sum Refusal (Prod State (List Out))` | Client transfers ERC-20 into custody (`Sum Refusal Unit` call result); `funded += amount`; identity on earned history. |
| `settle` | `Env -> State -> Id -> Sum Refusal (Prod State (List Out))` | Firm settles `w = withdrawable(now)` across `push`, `pull` or `stream`; `withdrawn += w`. |
| `cancel` | `Env -> State -> Id -> Sum Refusal (Prod State (List Out))` | Client or firm sets `cancelledAt = now`, clips future accrual, returns `unearned(now)` to client; firm keeps recognized amount. |
| `dispute` | `Env -> State -> Id -> Nat -> Sum Refusal (Prod State (List Out))` | Splits `unearned` residual only by verdict `v` basis points; never rewrites recognized revenue. |
| `close` | `Env -> State -> Id -> Time -> Sum Refusal (Prod State (List Out))` | Period close at `T` (`T_prev < T <= now`): emits `UnearnedRevenue(id, recognized(T) - recognized(T_prev))`. |
| `amend` | `Env -> State -> Candidate -> GovProof -> Sum Refusal (Prod State (List Out))` | Verifies full governance STARK proof on chain (S1-3, S1-4, S1-12) and appends `(now, policy_new)` to policy history (effective on `(now, end]` only; `REFUSE_HISTORY_WRITE`). Closed until full inference proof exists (S1-3). |
| `mkModel`, `mkPrompt`, `mkGenome`, `seedFromRoot`, `infer`, `score`, `govSelect`, `govCrossover`, `govMutate`, `govEvolve`, `govProve`, `govVerify`, `govAmend` | Governance operations (S8 port of `notary-lang` S9, plus S9/S10 proof generation and verification) | Deterministic pure-integer `NMOD` v1 inference, `SCORER` v1 scoring, SHA-256 counter-DRBG genetic algorithm (`pop <= 32`, `gens <= 64`, elitist argmax with lowest-index tie-break), full STARK proving and verification, and atomic candidate DB transaction admission (`langc amend`, S1-2). |

Domain laws expressed as Cubical paths (S2/S4):

- **Instrument equivalence**: `[[scheduled]] = [[pull]] = [[stream]]`.
- **Period additivity**: `earned(t2) = earned(t1) + earned(t1, t2)` for
  `t1 <= t2`.
- **Custody**: `withdrawn <= earned`, `withdrawn <= funded`,
  `balance >= unearned`, and `dispute` acts on `unearned` residual only.
- **Causality**: an `amend` at `t*` acts on `(t*, end]` only; no history
  field decreases (`REFUSE_HISTORY_WRITE`).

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

## 7. Target and instance encoding

One target flag per `langc build PROG <TARGET> OUT` call. Run targets `--native`
and `--c99` are excluded (`design/DESIGN.md` section 5, Q1); `langc eval`
is the reference evaluator for differential checks.

### 7.1 Run targets (T1)

1. **EVM bytecode (`--evm OUT`)**: emits creation and runtime bytecode plus
   Solidity JSON ABI with static per-entry gas bounds.
   - **Storage layout**: `Model commitment` (32-byte digest of the admitted
     governor model), `Policy history` (append-only proven entries `(t_i,
     policy_i)`), `Engagement counter`, `Engagements` map (`Engagement` +
     `Book`), `Funding log` per engagement, `Close state` `(T_prev,
     recognized_prev)` per engagement. No `Member addresses` and no
     `Ballots` array.
   - **Entries**: `open`, `countersign`, `fund`, `settle`, `cancel`,
     `dispute`, `close`, `amend` (no `cast`). Views: `earned`, `recognized`,
     `unearned`, `withdrawable`.
   - **Checks-effects-interactions and ERC-20**: state writes precede token
     `CALL`s. Each ERC-20 `transfer`/`transferFrom` returns a `Sum Refusal
     Unit` value (accepting a 32-byte word 1 or empty return data with
     `EXTCODESIZE > 0`, returning a typed refusal otherwise).
   - **No-trap EVM encoding (S1-1)**: each entry returns a sum of a typed
     `Refusal` and `(State, List Out)`. At the entry boundary only, the
     refusal arm encodes as `REVERT` carrying the typed refusal code with
     state unchanged. Emitted bytecode contains zero `INVALID` (`0xfe`),
     zero `Panic`, zero `Trap()` (`0xae96083a`), zero untyped empty
     `REVERT`, and no unbounded loop.
   - **Proof erasure**: Cubical domain path proofs erase before lowering.
     Governance proofs do not erase: `amend` invokes the on-chain STARK
     verifier before updating policy history.
2. **Wasm module (`--wasm OUT`)**: no-trap Wasm MVP module (port of
   `notary-lang` S2/S5), checked by `build/notraptool` opcode scan and
   4-way differential grid against `langc eval`.
3. **JS ES module (`--esm OUT`)**: `BigInt` words, total decode, zero
   `throw` and zero unguarded `JSON.parse` (port of `notary-lang` S5),
   checked by `build/esmtool` and differential grid under Node.

### 7.2 Proof forms (T2) and the governance proof path

| Form | CLI flag | Specification |
|---|---|---|
| PLONKish, AIR | `--plonkish OUT`, `--air OUT` | Single constraint IR, two JSON printers (BN254 Fr and Goldilocks; port `notary-lang` S6). `cir_check` and `build/sattool` verify every grid witness before emit. |
| RISC-V zkVM ELF | `--riscv OUT` | Static RV64IM ELF64 targeting the SP1 `v6.3.1` ABI with 6 pinned syscalls (S1-10; port `notary-lang` S8). Checked by `build/rvtool --check` and `--run`. |
| zkml Circuit IR | `--zkml OUT` | Model forward pass emitted as `zkml-lang` Circuit IR word stream with LLZK/Halo2/Plonky3 printers (S9). Constrains `SCORER` v1 `score` and, under the reading of S1-3 below, `NMOD` v1 `infer`. |
| EVM verifier bytecode | `--verifier OUT` | On-chain verifier bytecode gating `amend` (S10), using only `KECCAK256`, `MULMOD`, `ADDMOD` (and at most modular exponentiation precompile `0x05`), never BN254 curve or pairing precompiles `0x06`, `0x07`, `0x08` (S1-12). |

**Governance proof path (S1-2, S1-3, S1-4, S1-12)**:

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
  21.0.0`. EVM test runner: `geth evm 1.14.12-stable`. Vendored SQLite:
  `3.54.1` (`vendor/sqlite/PIN`, copied from `notary-lang` `2f8bab8`, built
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
  en-dash scan outside `design/DESIGN.md`). Later slices add `notraptool`,
  `esmtool`, `sattool`, `rvtool`, `govtool`, zkml validation, and native +
  on-chain STARK verification.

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
- **O7 (`Q-S1-7`, R2)**. RULED 2026-12-07 (USER): "Port notary-lang S2
  kernel (Recommended)".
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
  diagnostic, not a guest trap (the same ruling as `notary-lang` `Q-S2-3`).
- **O14** (RULED in S2, `Q-S2-2`: "Path replaces Eq"). `Eq` and `OP_EQ` are
  removed. `refl`, `sym`, `cong`, `funExt` and `transp` work on `Path`, and
  each guest use of `Eq` was rewritten (the same ruling as `notary-lang`
  `Q-S2-4`).
- **O15** (Probe-forced, `probe/CAPABILITY.md` section 7). Placement of
  retainer and governance core types: core in C (`VIS_GUEST`) vs
  `domain/domain.lang`. To be ruled in S4 and S8.
- **O16** (Carried from `retainer-lang` `SPEC.md` O1 to O6 and O9).
  Retainer contract details to be ruled in S4: pull-book accounting (`funded`
  and `withdrawn` updated together on `pull`), engagement/policy window
  intersection, dispute timing after `cancel` and verdict actor `v`,
  policy-history gas growth, two-tx vs EIP-712 engagement signature,
  non-standard ERC-20 handling, and funding log vs `close` at `T = now`.
- **O17** (S10 measurement). STARK proof byte size, EVM verifier gas,
  prover wall time and prover peak RSS (must stay below 4 GB). Measured in
  S10.
- **O18** (S1-6). Outward adoption actions (MCP registry, live x402
  deployment, AgentFund campaign, public repository flip). Gated on
  explicit USER go-ahead in S12/S13.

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
