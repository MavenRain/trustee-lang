# trustee-lang

trustee-lang is a domain-specific language for verifiable retainer contracts
governed autonomously by an LLM of at most 3 GB on disk that uses genetic
algorithms for future amendments and provides ZK proofs of its governance.
Programs cannot trap or raise an exception, type formers are restricted to
cell monads and their duals in Cubical Type Theory, and a codebase lives in
one portable SQLite database of AST-hashed, resolved, checked definitions.
Text is an input format and an export view. Planned targets are EVM
bytecode, Wasm module, JS ES module, PLONKish/AIR circuits, RISC-V zkVM ELF,
zkml Circuit IR and EVM verifier bytecode.

It comes from lang-template with the tcc-evm-contract host (TinyCC). Status:
S3 done. S1 filled the specification and the host probe, S2 ported the
Cubical TT kernel, and S3 built the SQLite codebase database (`langc
--db PATH add|export|rename|query`, 6 tables, Poseidon2 hashes and a
build-time `checker_hash`). `docs/PLAN.md` holds
the rulings, the slices and the open questions.

## When to use trustee-lang (draft)

| Use it when | Use something else when |
|---|---|
| A contract or tool must not trap or surface an exception at run time | Quick scripts where a crash is acceptable (Python) |
| One checked source must produce retainer EVM bytecode plus Wasm, ES module and ZK governance proofs | General systems code or arbitrary smart contracts (Rust, C, Solidity) |
| Agents change definitions and must see only typed, resolved, checked states via database queries | Code that stays in flat source files outside the database |
| Policy amendments must be bounded, deterministic and proof-gated by an autonomous <= 3 GB model | Human ballot voting or manual multisig governance |

## Files

- `SPEC.md`: the specification. Fill each section.
- `design/DESIGN.md`: the domain design. It is the only source of the core
  types and the core operations.
- `docs/PLAN.md`: the rulings, the slices and the open questions.
- `AGENTS.md`: agent guide (draft).
- `formers/FORMERS.md`: the type formers. `formers/tcc-evm-contract.md` gives their
  status on the tcc-evm-contract host.
- `probe/CAPABILITY.md`: the host probe.
- `docs/STATUS.md` and `docs/VALIDATION.md`: the status and the gate results.
- `docs/host/README.md`: how to build and test the host kit, and how to
  replace the sample domain in `domain/`.
- `src/db/`: the codebase database (S3): the Poseidon2 hash, the canonical
  tree encoder, the store, the export printer and the 8 query forms. The
  schema DDL is in `src/db/schema.h`.
- `test/dbtool.c` and `test/db/`: the database test tool (`build/dbtool`)
  and its step files, fixtures and expected outputs.
