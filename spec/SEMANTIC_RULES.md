# vex lang Semantic, Memory, & Control-Flow Rules (v1.1)

## 1. `final` Qualifier Rules (`FINAL-001` .. `FINAL-003`)

`final` replaces `const` and `readonly` across the entire language:

- `final class Name { ... }` cannot be inherited by any other class (`[FINAL]`).
- `final fn work(self)` (or `final u32 calc(self)`) cannot be overridden with `#override` in any subclass (`[FINAL]`).
- `final u32 x = 5;` cannot be reassigned (`=`) or mutated (`++`, `--`, `+=`, `-=`, `^=`, etc.) after initialization (`[FINAL]`).
- `public final T field` in `struct {}` generates a public getter only -- no setter is generated, and external writes are rejected.

## 2. `atomic` Qualifier Rules (`ATOMIC-001`, `ATOMIC-002`)

`atomic` replaces `volatile` and C11 `_Atomic`:

- Initializing or assigning a non-atomic expression into an `atomic` variable requires an explicit `(atomic)` cast:
  - Valid: `x = (atomic) (nonAtomic + 33);`
  - Invalid: `x = nonAtomic + 33;` -> `[ATOMIC]` error
- Compound operations (`x++`, `x--`, `x += n`, `x -= n`) on an `atomic` binding are allowed directly and **must** emit real atomic RMW instructions (`atomic_fetch_add`, `atomic_fetch_sub`).

## 3. Native `re` Memory, `context`, Block Pointers, & Lifetimes (`LIFE-001` .. `LIFE-004`)

- **Pool -> Arena -> 16-byte Handle:** `VexPool` allocates OS pages (`16 KiB` on Apple Silicon, `4 KiB` elsewhere) via `mmap` / `VirtualAlloc`, 32-byte payload alignment, 32-byte negative `VexMemoryHeader`, and 16-byte class handles `{ u64 id; ClassData *ptr; }`.
- **Jai-style `context`:** Every thread carries `context.arena` and `context.temp`. `Class(...)` allocates in `context.arena`; `push_context (arenaExpr) { ... }` temporarily swaps `context.arena` for the scope (restoring on normal exit, `return`, `break`, and `continue`).
- **No raw array pointers or fixed `T[N]` types (`LIFE-003`):** Use postfix `T[]` typed block pointers (`{ T *ptr; bytes len; }`, instantiated via `T[n]` and cleared via `{}`) or `chars` (`{ utf8 *ptr; bytes len; }`, instantiated via `chars(n)`). Both `T[]` and `chars` are freed via `deconstruct(x)`.
- **Universal typed `deconstruct(obj)` (`LIFE-004`):**
  - Custom `deconstruct(self)` declarations are forbidden; classes owning OS resources define `close(self)`, which `deconstruct(obj)` invokes automatically before poisoning the block.
  - `deconstruct(x)` accepts class handles only (`[LIFE]` error on primitives/slices/enums).
  - Referencing a variable or alias after `deconstruct(x)` (including across loop back-edges) is `[UAF]`.
  - Calling `deconstruct(x)` twice without reinitializing via `x = Class(...)` is `[DOUBLE-FREE]`.
- **Nullability (`NULL-001`):** Use `#notnull` on parameters/returns; literal `null` or provably-null dereferences fail at compile time (`[NULL]`).

## 4. Control Flow & Operator Rules (`CTRL-001` .. `CTRL-003`)

- **Conditionals & loops:** `if/else`, ternary `?:`, `while`, `do-while`, `for (init; cond; step)`, `for (T x : sliceOrRange)`, `break` / `continue` (`[CTRL]`).
- **Exhaustive nested `switch` (`CTRL-001`, `CTRL-002`):** no implicit fallthrough; enum switches without `default` must cover every variant (`[SWITCH]`).
- **Operators:** `**` is power (`2 ** 10`); `^` is bitwise XOR (`^=` XOR-assign); `a[first, last]` views sub-ranges of `string`, `chars`, and `T[]`; `Array.copy(src)` copies `T[]` or `chars` with inferred `T`.
- **Arrowless lambdas:** `(Type param) { ... }` lowers to plain static C function pointers (`LAMBDA-001`).

## 5. Hard Static FFI, `intrinsic`, Inline `asm`, & Diagnostics (`FFI-001`, `INTR-001`, `ASM-001`, `HOT-001`)

- `extern "header.h" { ... }` binds hard static C-ABI functions.
- `#native` + `intrinsic` declares runtime/compiler intrinsics.
- `asm(...)` lowers to `__asm__ volatile (...)`.
- `#hotcode` methods statically forbid allocations (`Class(...)`, `chars` literal) and `Console.print` / `Console.throw` (`[HOT]`).
- `System.crash(...)` emits a zero-alloc stderr dump (`FATAL`, location, message, `tip:`, backtrace) and calls `abort()` (`SIGABRT`) -- zero null-deref UB.

## 6. Build Profiles, Casts, & Equality (`SAFE-001`, `INIT-001`, `CAST-001`, `EQ-001`)

- **`--debug` vs `-O2`:** `--debug` checks integer overflow, div-by-zero, handle liveness, and `T[]`/`chars` bounds; `-O2` strips checks.
- **Zero-init (`INIT-001`):** uninitialized locals and fixed arrays zero-initialize.
- **Truncating casts (`CAST-001`):** numeric conversions require `(T) expr` and truncate (`(i32) 2.7 == 2`); `string` and `chars` are distinct types.
- **Equality (`EQ-001`):** `==`/`!=` work on primitives (`string` by UTF-8 content) and `null` checks; class-to-class `==` is rejected in favor of `Class.equals(a, b)`.
