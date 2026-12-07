# vex lang Rule Index (v1.1)

This directory is the canonical rulebook for **vex lang**. Every rule has a stable ID so compiler diagnostics (`vexc`) and negative tests (`language/corpus/`) map 1-to-1 to the spec.

## Spec Documents

| File | Scope |
| :--- | :--- |
| `SPEC.md` | High-level v1.1 language specification and examples |
| `LEXICAL_RULES.md` | Allowed characters, identifier rules, reserved keywords, primitive/SIMD names, literals |
| `FILE_AND_PACKAGE_RULES.md` | One-class-per-file, case-sensitive naming, duplicate-file bans, `#package` and `#import` truth |
| `SEMANTIC_RULES.md` | `final`, `atomic`, `T[]` block pointers (`T[n]`, `{}`), `chars(n)`, `re` arenas, `context`, UAF/double-free, `switch`, `^` XOR / `**` power, lambdas, `extern` |

## Master Rule ID Table

| Rule ID | Summary | Enforcement |
| :--- | :--- | :--- |
| `LEX-001` | Identifiers must match `[A-Za-z_][A-Za-z0-9_]*` (cannot start with digit or symbol) | `vexc` lexer |
| `LEX-002` | Leading `__` double-underscore identifiers are reserved and forbidden in user code | `vexc` lexer/check |
| `LEX-003` | Reserved keywords cannot be used as variable, field, class, or function names | `vexc` lexer/parse |
| `LEX-004` | Reserved primitive, slice (`chars`), and SIMD type names cannot be shadowed | `vexc` check (`[LEX-004]`) |
| `LEX-005` | Arrow token `->` is forbidden everywhere in vex lang | `vexc` lexer |
| `NAME-001` | Exactly one top-level `class` per `.vex` file | `vexc` parse |
| `NAME-002` | Top-level `class` name must match filename stem case-sensitively (`Foo.vex` -> `class Foo`) | `vexc` check (`[NAME]`) |
| `NAME-003` | No two files in the same directory may collide case-insensitively (`Foo.vex` vs `foo.vex`) | `vexc` check (`[NAME]`) |
| `PKG-001` | `#package` path must match directory path relative to package root | `vexc` check (`[PKG]`) |
| `PKG-002` | `#package` segments must be lowercase `[a-z][a-z0-9_]*` | `vexc` check (`[PKG]`) |
| `PKG-003` | No duplicate/wildcard `#import`; annotation collisions must disambiguate via `#ClassName.annotation(...)` | `vexc` check (`[PKG]`/`[ANNOT]`) |
| `FINAL-001` | Cannot inherit from a `final class` | `vexc` check (`[FINAL]`) |
| `FINAL-002` | Cannot `#override` a `final` method | `vexc` check (`[FINAL]`) |
| `FINAL-003` | Cannot reassign or mutate (`++`, `--`, `+=`, `^=`, etc.) a `final` binding, field, or param | `vexc` check (`[FINAL]`) |
| `ATOMIC-001` | Initializing or assigning non-atomic value into `atomic` requires explicit `(atomic)` cast | `vexc` check (`[ATOMIC]`) |
| `ATOMIC-002` | `++`, `--`, `+=`, `-=` on `atomic` variables must emit true atomic RMW instructions | `vexc` emit |
| `LIFE-001` | No use of a binding or alias after `deconstruct(x)` (including loop back-edges) | `vexc` check (`[UAF]`) |
| `LIFE-002` | No second `deconstruct(x)` on an already-deconstructed binding without reconstruction | `vexc` check (`[DOUBLE-FREE]`) |
| `LIFE-003` | No raw `T *` array pointers or fixed `T[N]` types; use `T[]` (`T[n]`, `{}`) or `chars` (`chars(n)`) | `vexc` parse/check |
| `LIFE-004` | `deconstruct(x)` accepts class handles only; custom `deconstruct(self)` declarations are forbidden (use `close(self)`) | `vexc` parse/check (`[LIFE]`) |
| `CTRL-001` | `switch` has zero implicit fallthrough and supports arbitrary nesting | `vexc` parse/emit |
| `CTRL-002` | `switch` over an `enum` without `default` must cover every variant exhaustively | `vexc` check (`[SWITCH]`) |
| `CTRL-003` | `break` and `continue` are only valid inside loops (`while`, `do-while`, `for`) | `vexc` check (`[CTRL]`) |
| `FFI-001` | `extern "header.h" { ... }` binds hard static C-ABI functions only | `vexc` parse/emit |
| `INTR-001` | `#native` + `intrinsic` functions end with `;` (no `{}` body) and lower directly in compiler/runtime | `vexc` parse/emit |
| `ASM-001` | `asm(...)` lowers directly to `__asm__ volatile (...)` under `-O2` | `vexc` parse/emit |
| `ANNOT-001` | Annotations enforce valid target and retention | `vexc` check (`[ANNOT]`) |
| `SAFE-001` | Debug mode (`--debug`) traps overflow, div-by-zero, handle liveness, and `T[]`/`chars` bounds via `System.crash`; `-O2` strips checks | `vexc` emit |
| `INIT-001` | Uninitialized bindings and fixed arrays are always zero-initialized (`0` / `false` / `null`) | `vexc` emit |
| `CAST-001` | Numeric conversions require explicit `(T) expr` and **truncate**; `string` and `chars` are distinct | `vexc` check/emit (`[CAST]`) |
| `EQ-001` | `==` / `!=` apply to primitives (`string` by UTF-8 content) and `null`; class-to-class `==` requires `Class.equals(a, b)` | `vexc` check (`[EQ]`) |
| `LAMBDA-001` | Arrowless lambdas `() { ... }` / `(T x) { ... }` lower to plain C function pointers | `vexc` parse/emit |
| `HOT-001` | `#hotcode` methods cannot allocate (`Class(...)`, `chars` literal) or call `Console.print` / `Console.throw` | `vexc` check (`[HOT]`) |
| `NULL-001` | Literal `null` cannot be passed/returned to `#notnull`; provably-null locals cannot be dereferenced | `vexc` check (`[NULL]`) |
