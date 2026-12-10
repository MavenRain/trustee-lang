# Formers on the tcc-evm-contract host

Paths below are relative to the repository root. `formers/FORMERS.md` gives
the host-neutral laws. `probe/CAPABILITY.md` holds the measured S1 probe
facts that set the statuses below. Slice S2 changed rows F6, F12 and F13
and the trap rule at the end of this file.

The front end (`langc check`, `langc eval`, `langc run`) comes from
`tcc-wasm`. Since S2 it is the Cubical TT front end (`Path`, `PathP`, `I`,
`transp`, `hcomp`, `Glue`, cell monads and cocells) merged with the contract
front end, which adds `U256`, `Addr`, `Map`, `state` (with `history` and
`REFUSE_HISTORY_WRITE`), and `event`. `langc build` lowers a program with
`state State` and `def init : State` to EVM creation and runtime bytecode
(`test/build.sh`, `test/dispatch.sh`, `test/evm.sh`, `test/diff.sh`). A
program without `state` and `init` refuses in `langc build` with
`REFUSE_LOWER`.

| ID | Former | Front end (`check`/`eval`/`run`) | EVM build (`langc build`) | Evidence |
|---|---|---|---|---|
| F1 | Product | DONE | PARTIAL: `Prod State (List Out)` lowers as an entry return; a `Prod` state field refuses (`REFUSE_LOWER`) | `examples/formers.lang`, `examples/contract.lang`, `test/lower/prod.lang` |
| F2 | Coproduct | DONE | PARTIAL: normalizes at compile time; `Sum Refusal (Prod State (List Out))` entry returns lower to `Refusal(uint256)` (`0xf9f116ec`) in S4, and failed `Out` `pay`/`pull` calls refuse with boundary code `TOKEN_CALL` (4) | `examples/formers.lang`, `examples/laws.lang`, `examples/refusal.lang`, `test/sum-call.lang` |
| F3 | Option | DONE | PARTIAL: `Option (Prod State (List Out))` lowers as entry ok or revert; an `Option` state field refuses (`REFUSE_LOWER`) | `examples/formers.lang`, `examples/contract.lang`, `test/lower/option.lang` |
| F4 | List | DONE | PARTIAL: a `List T` state field of a word type lowers to length + `keccak256(slot)` slots; writes allow only a `cons` chain over the old field or `nil`; nested or non-word `List` refuses (`REFUSE_LOWER`) | `examples/lists.lang`, `examples/storage.lang`, `test/lower/list-write.lang`, `test/lower/nested.lang`, `test/lower/records.lang` |
| F5 | Monad (`pure`, `map`, `bind`) | DONE over `Option`, `Sum E`, `List` | PARTIAL: normalizes at compile time or lowers through first-order word and `Option` code | `examples/monad.lang`, `examples/laws.lang` |
| F6 | Algebra `fold` | DONE over `Nat`, `List`, domain families | PARTIAL: lowers right `fold` over a `List` state field (eager since S2: no value can trap); `fold` over `Nat` at a run-time word position refuses (`REFUSE_LOWER`) | `examples/algebra.lang`, `examples/lists.lang`, `test/lower/nat-fold.lang` |
| F7 | Algebra `unfold` | DONE into `List` with a `Nat` step limit | PARTIAL: compile-time normalization only | `examples/algebra.lang` |
| F8 | Filter (`filter`) | DONE over `Option` and `List` (`Sum` gives `TYPE_MISMATCH`) | PARTIAL: compile-time normalization only | `examples/monad.lang`, `test/check/filter-sum.lang` |
| F9 | Non-dependent Pi | DONE | PARTIAL: first-order entries and views only (`Nat`, `Flag`, `U256`, `Addr` arguments and view result); no run-time closures | `examples/functions.lang`, `examples/contract.lang` |
| F10 | Dependent Pi | DONE over `Type 0` and `Nat` | DONE: erases on EVM | `examples/functions.lang`, `examples/inventory.lang` |
| F11 | Sigma | DONE (`pack`, `witness`, `payload`, eta by `refl`; `.1` and `(n, p)` give `LEX_CHAR`) | DONE: proof erases; witness projects at compile time | `examples/sigma.lang`, `probe/CAPABILITY.md` section 8 |
| F12 | Equality (`refl`, `sym`, `trans`) | DONE on `Path` since S2 (`Eq` is removed, `Q-S2-2`) | DONE: erases on EVM | `examples/equality.lang`, `probe/CAPABILITY.md` section 9 |
| F13 | Equality (`transport`, `cong`) | DONE on `Path` since S2 | DONE: erases on EVM | `examples/equality.lang`, `probe/CAPABILITY.md` section 9 |
| F14 | Universes | DONE (`Type 0`, `Type 1`, no cumulativity) | DONE: erases on EVM | `examples/universes.lang`, `test/check/universe.lang`, `test/check/universe-range.lang` |
| F15 | Indexed family | PARTIAL: only `domain/domain.lang` declares a family (`family Lot (size : Nat)`, or a type-parameter family `family Wrap (A : Type 0)`); constructors take indices or type parameters first; a program `family` gives `REFUSE_DATA` | PARTIAL: index and type parameters erase; domain families do not lower as state fields (`REFUSE_LOWER`) | `domain/domain.lang`, `examples/inventory.lang`, `probe/CAPABILITY.md` section 7 |

## Host contract extensions and refusal rules

- Core word types: `Nat` (u64), `Flag`, `U256` (256-bit unsigned), `Addr`
  (160-bit address). `Map K V` stores word values at `keccak256(k . s)` for
  word keys `K` in `Nat`, `U256`, `Addr`.
- Program refusals (`test/check/expect.txt`, `test/parse/expect.txt`,
  `test/lower/expect.txt`): kit R1 `family` (`REFUSE_DATA`), R2 `axiom`
  (`REFUSE_AXIOM`), R3 `def rec` or self/later reference (`REFUSE_REC`),
  R4 core/domain/event/reserved/duplicate name (`REFUSE_NAME`), plus
  `REFUSE_STATE`, `REFUSE_HISTORY_WRITE`, `REFUSE_MAP`, `REFUSE_EVENT`,
  `REFUSE_LOWER`, `LEX_NAT_RANGE`, `LEX_U256_RANGE`, `LEX_HEX`, `LEX_CHAR`.
- Trap rule after S2 (`docs/PLAN.md` section 2, `Q-S2-3`, `Q-S2-5`): the
  front end has no trap. `natAdd`, `natMul`, `u256Add` and `u256Mul` take a
  no-overflow witness (`AddFits`, `MulFits`, `U256AddFits`, `U256MulFits`),
  and `u256Div` takes a `NonZero U256` divisor. `addFits`, `mulFits`,
  `u256AddFits`, `u256MulFits` and `nonZero` give the witness as an `Option`.
  `u256Sub` saturates at 0. The S2 refusal codes of `langc check` are
  `REFUSE_TRAP` (a closed witness `fits` that the checker cannot compute),
  `REFUSE_TIME` and `REFUSE_CELL`. `langc build` erases each witness and
  lowers each guard to an `Option` branch (`IR_OP_ADD_CARRY`,
  `IR_OP_MUL_CARRY`). The ABI has no `crash()` entry (`test/abi.expect`).
  The EVM `Trap()` block (`0xae96083a`) and the checked IR ops stay as a
  defense until S4: `src/lower.c` emits no trap statement. `langc ir` stops
  with `langc: PLANNED`.
- S2 gate (2026-12-08): `make check` exit 0 with 41 examples, 191 check
  refusals, 171 evals, 75 EVM chain steps and 32 emit execution regressions.
  A mutation check killed 33 of 33 mutants.
