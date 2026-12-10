# Vex Doctor Formalization (`language/compiler/lean/`)

Formal Lean 4 specification and proof ledger for the **vex lang** static analyzer
(`doctor`), 16-byte generational handle runtime, and diagnostic tier boundary.

Zero external dependencies (pure Lean 4 core `Init`) so `lake build` compiles
quickly and offline once Lean 4 (`elan`) is installed.

## Modules

- `VexDoctor/Lattice.lean` -- 4-state handle liveness lattice (`uninit`, `alive`,
  `deconstructed`, `maybeDead`), join semilattice laws (`join_comm`, `join_assoc`,
  `join_idem`), and branch-join soundness (a `deconstructed` branch can never
  collapse back to `alive`).
- `VexDoctor/GenerationalHandle.lean` -- 16-byte generational handle runtime
  model (`alloc`, `deconstruct`, `checkHandle`) and proofs that use-after-free
  and double-free always trap (`use_after_free_always_traps`,
  `double_free_always_traps`).
- `VexDoctor/SafetyLedger.lean` -- Formal split between `styleIntent` diagnostics
  (suppressible via `#intention("...")`) and `safetyCve` diagnostics (never
  suppressible), plus the explicit verification goal ledger tracking every
  compiler safety obligation.

## Verify Locally

```bash
cd language/compiler/lean
lake build
```
