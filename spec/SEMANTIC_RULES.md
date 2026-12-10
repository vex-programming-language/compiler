# vex lang Semantic, Memory, & Control-Flow Rules (v0)

## 1. Visibility, `#final`, & `u32` Default (`VIS-001`, `FINAL-001`, `TYPE-001`)

- **Public by default:** `public` is removed (`[LEX-008]`). Declarations are public unless marked `internal` (same `#package`) or `private` (same class/file). Cross-package `internal` or external `private` access fails with `[VIS]`.
- **Effectively final + `#final`:** `vexc` infers finality for locals/parameters that are never reassigned. Attach `#final` explicitly to lock locals, parameters, fields, or methods (`[FINAL]`).
- **`u32` default integer rule (`TYPE-001`):** Use `u32` as the default integer type for all non-negative counts, indices, lengths, capacities, loops, and return values to prevent sign-flipping bugs. Reserve `i32` / `i64` for genuinely negative numbers and OS exit codes (`i32 main(string... args)`).

## 2. `atomic` Concurrency Rules (`ATOMIC-001`)

- Reading an `atomic` variable or field into a non-atomic expression performs a cached acquire load (`atomic_load_explicit(..., memory_order_acquire)`).
- Writing a non-atomic expression into an `atomic` slot requires an explicit `(atomic)` cast (`[ATOMIC]`):
  - Valid: `x = (atomic) (nonAtomic + 33);`
  - Invalid: `x = nonAtomic + 33;` -> `[ATOMIC]`
- `x++`, `x--`, `++x`, `--x`, `x += n`, `x -= n` on `atomic` slots emit true atomic RMW instructions.

## 3. Compiler-Internal `re` Arenas, `utf8[]`, `T[]`, & Lifetimes (`LIFE-001` .. `LIFE-004`)

- **Compiler-internal `re` arenas:** Arenas (`VexArena`, `16 KiB` pages on Apple Silicon, `4 KiB` elsewhere, 32-byte payload alignment, 32-byte `VexMemoryHeader`) live inside `vex_runtime.c`. There is no user-facing `push_context` or `context` boilerplate.
- **Text & slices (`utf8[]` vs `string`):**
  - `utf8` is an 8-bit UTF-8 code unit; `utf8[]` is a mutable UTF-8 slice backed by `core.lang.UTF8`.
  - `string` is an immutable UTF-8 view (`s.len`, `s[i]`, `s[first, last]`, `String.sub(s, start, end)`, `String(utf8[] buf)`).
- **No raw array pointers or fixed `T[N]` types (`LIFE-003`):** Use `T[]` (`T[n]`, cleared via `{}`, copied via `Array.copy(src)`).
- **Universal `deconstruct(obj)` (`LIFE-004`):**
  - Custom `deconstruct(self)` declarations are forbidden; classes owning OS resources define `close(self)`, which `deconstruct(obj)` invokes automatically before poisoning the block.
  - `deconstruct(x)` accepts class handles or `T[]` blocks only (`[LIFE]` on primitives/null).
  - Use after `deconstruct(x)` (including aliases, loop back-edges, and unreturned branches) is `[UAF]`.
  - Double `deconstruct(x)` without reconstruction is `[DOUBLE-FREE]`.
- **Nullability (`NULL-001`):** Use `#notnull` on parameters/returns; literal `null` or provably-null dereferences fail with `[NULL]`.

## 4. Inheritance, `Enum`, & `Annotation` (`INHERIT-001`, `ANNOT-001`)

- **Sealed by default:** Concrete `class Name {}` cannot be inherited (`[INHERIT]`). Only `abstract class Base {}` can be inherited in a single acyclic downward chain (`[CYCLE]`, `[ABSTRACT]`). Subclass `struct {}` blocks inherit parent fields automatically.
- **`Enum` as a class:** Static `Enum` members inside a class (`Enum RED = 1;`) accessed as `Class.RED`, with exhaustive `switch` checking (`[SWITCH]`).
- **`Annotation` as a class:** Static `Annotation` members (`Annotation #pragma(string... comment);`).

## 5. Lookup, Resolution, & Call Errors (`CLASS-001`, `METHOD-001`, `FIELD-001`, `IDENT-001`, `ARG-001`)

- **Class not found (`[CLASS]` / `[IMPORT]`):** Unknown or unimported class/type reference.
- **Method not found (`[METHOD]`):** Calling a missing or wrongly-cased method on a class or instance (`obj.missing()`, `Console.Print(...)`).
- **Field not found (`[FIELD]`):** Reading/writing a missing or wrongly-cased field on `self` or an object.
- **Undeclared identifier (`[IDENT]`):** Using an undeclared local, parameter, or constant.
- **Arguments & varargs (`[ARG]` / `[VARARGS]` / `[OVERLOAD]`):** Mismatched arity/types, `T...` not in trailing position, or ambiguous overloads.

## 6. Control Flow, Blocks, & Safety (`CTRL-001`, `CTRL-002`, `RETURN-001`, `BLOCK-001`, `SAFE-001`)

- **Loops & `switch`:** `while (cond)`, four `for` forms (`for (cond)`, `for (T x : arr)`, `for (init; cond; update)`, `for (init1, init2; cond; update)`), and exit-required `for (;;)` (`[INFINITE-LOOP]` if no reachable non-final exit). `switch` has zero implicit fallthrough and checks `Enum` exhaustiveness (`[SWITCH]`).
- **Blocks & returns:** No empty method/lambda bodies (`[EMPTY]`), no bare `{}` blocks (`[BLOCK]`), all paths in non-`fn` functions must return (`[RETURN]`), and unconditional self-recursion is rejected (`[RECURSION]`).
- **Call-only `(fn)` discard (`DISCARD-001`):** `(fn) call()` discards a return value; rejected on variables (`[DISCARD]`).
- **Always-on runtime traps (including `-O2`):** Bounds checks, div/mod-by-zero, handle liveness (`if (obj)` traps on freed handles), and `(Class) anyVar` unboxing (`TYPE_FAULT`).
