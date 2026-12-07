# vex lang Specification (v1.1)

**vex lang** (`.vex`) is a systems language transpiled 1-to-1 to C23 (`.h` + `.c` pairs with `#line` directives). It keeps flat structs, 16-byte generational handles, hard static C ABI, and zero hidden GC while removing manual headers, `__` macro noise, `->` pointer syntax, raw ambiguous array pointers, and manual `malloc`/`free` boilerplate.

## 1. Files, Packages, and Case-Sensitive Naming

- Every `.vex` file defines one top-level `class` whose name matches the filename **case-sensitively** (`Annotation.vex` -> `class Annotation`).
- `#package a.b.c` follows the directory structure relative to the package root (`core/annotation/Annotation.vex` -> `#package core.annotation`, `core/math/FastMath.vex` -> `#package core.math`).
- `#import a.b.c.ClassName` resolves directly against the project root and `-L` package roots (`core/`, `vexspoke/`, etc.).

## 2. Primitive Types & Typed Block Pointers

- **Integers:** `u8`, `u16`, `u32`, `u64`, `u128`, `i8`, `i16`, `i32`, `i64`, `i128`, `bytes` (platform size/length).
- **Floats:** `b16` (bfloat16, distinct from IEEE-754 half), `f16`, `f32`, `f64`.
- **Text, Slices, & Logical:**
  - `bool`, `utf8` (single UTF-8 byte/code unit).
  - `string`: immutable UTF-8 NUL-terminated text view (`const char *`), supporting `.len`, indexing `s[i]`, sub-slicing `s[first, last]`, and content equality `==`/`!=`.
  - `chars`: **distinct** mutable UTF-8 byte slice (`{ utf8 *ptr; bytes len; }`). Initializing `chars c = "abcdefg";` allocates `len + 1` bytes in `context.arena`, copies the literal + trailing NUL, and supports `c.len`, `c[i]`, `c[i] = 'X'`, and `c[first, last]`. `string` and `chars` are distinct types (`Chars.toString(c)` / `Chars.fromString(s)`).
  - `T[]`: typed block pointer (`{ T *ptr; bytes len; }`) instantiated via `T[n]` (e.g. `i32[] t = i32[43];`), cleared with `{}` (`t = {};`), copied via `Array.copy(t[first, last])`, freed with `deconstruct(t);`, with `.len`, `t[i]`, `t[first, last]`, and `for (T x : t)` iteration.
- **Dynamic & Empty:**
  - `any`: tagged runtime value carrying its `VexClass` descriptor; `Class.of(val)` returns its `Class`, or `null` if naked/untyped.
  - `null`: null reference value (paired with `#notnull` annotation; no `T?`/`??` syntax).
  - `fn`: void return type on functions.
  - `(discard)`: explicitly discards an unused function call return value only (e.g. `(discard) Math.sinf(x);`); applying `(discard)` to variables or objects is a compile error (`[DISCARD]`).

## 3. First-Class SIMD Vector & Matrix Primitives

Lowered directly to native hardware SIMD vector extensions (NEON on Apple Silicon, AVX2/SSE on x86_64) with `+ - * /`, lane indexing, and swizzles:

- **Vectors:** `vec2f`, `vec3f`, `vec4f`, `vec2d`, `vec3d`, `vec4d`, `vec2i`, `vec3i`, `vec4i`, `vec2u`, `vec3u`, `vec4u`.
- **Matrices:** `mat2f`, `mat3f`, `mat4f`, `mat2d`, `mat3d`, `mat4d`.

## 4. Qualifiers: `final`, `atomic`, Visibility

- **`final`** (replaces `readonly` / `const` everywhere):
  - `final u32 x = 5;` -- immutable variable, field, or parameter (compile-time error on reassignment).
  - `final fn work(self)` -- locked method (compile-time error if a subclass uses `#override` on it).
  - `final class Name {}` -- locked class (compile-time error if another class inherits from it).
- **`atomic`** (replaces `volatile` / `_Atomic`):
  - `atomic u64 counter = (atomic) 0;`
  - Converting a non-atomic expression into an `atomic` variable requires an explicit `(atomic)` cast: `x = (atomic) (non_atomic_var + 33);`.
  - Compound operations on an `atomic` variable (`x++`, `x--`, `x += n`, `x -= n`) are **always truly atomic** RMW instructions (`atomic_fetch_add` / `atomic_fetch_sub`).
- **Casts:** Explicit C-style `(Type) expr`. Numeric casts **truncate** (e.g. `(i32) 2.7 == 2`); use `Math.roundi(x)` / `Math.roundl(x)` for rounding.
- **Visibility:** `struct {}` fields are private by default (`public` generates getter/setter; `public final` generates getter only); functions are public by default unless marked `private`.

## 5. Class Anatomy, `extern` Shims, & Lambdas

Inside `class Name { ... }` (or `final class Name : Parent { ... }`):

- **Module-private statics:** declarations at class body scope outside `struct {}`.
- **`struct { ... }` or `struct<A, B, ...> { ... }`:** at most one per class; defines the instance layout and optional generic type parameters. Class handles are 16 bytes (`{ u64 id; NameData *ptr; }`) with 32-bit class tag + 32-bit generation.
- **`annotation { ... }`:** declares annotations owned by this class (e.g. `core.annotation.Annotation`), with ceremonial ASCII Javadoc `/** ... */` above each entry. Importing the class brings `#override`, `#intention("...")`, `#notnull`, `#hotcode`, etc. into scope; name collisions disambiguate with `#ClassName.annotation(...)`.
- **`enum { ... }` or `enum Name = { ... };`:** symbolic tag values with optional explicit integer values.
- **`extern "header.h" { ... }`:** direct hard-static C-ABI bindings so macOS Objective-C `.m`, Win32, Linux, Rust, or Zig shims plug in cleanly both ways.
- **`construct(...)` & universal `deconstruct(obj)`:** overloaded constructors (no named/default args). Custom `deconstruct(self)` methods are forbidden; classes holding OS handles (fds, sockets, mutexes, Metal objects) implement `close(self)`, which `deconstruct(obj)` invokes automatically before poisoning the 32-byte header and marking `obj` freed.
- **Methods & static functions:** instance methods take `self` as first parameter (`Class.method(obj, args)` externally, `method(self, args)` internally); static functions omit `self`.
- **Entry point:** `i32 main(string... args)` (or `fn main()`).
- **Function fields, references, & arrowless lambdas:**
  - `fn(...) cb` in `struct {}` and `Math::sinf` method references.
  - Inline arrowless lambdas: `(u32 x) { ... }` or `(u32 x, u32 y) { ... }` (zero `->` arrows anywhere in the language).

## 6. Typed Block Pointers & Generics

- **No fixed `T[N]` types or raw `T *`:** `T[N]` in type position is forbidden; `T[]` is the sole contiguous block pointer type (`{ T *ptr; bytes len; }`), instantiated via `T[n]` (or `chars(n)` for `chars`), rebound to empty via `{}`, and explicitly freed via `deconstruct(x)`.
- **Sub-ranges & Copies:** `s[first, last]` produces bounded views (`s.len`) over `string`, `chars`, and `T[]`; `Array.copy(src)` allocates an independent copy in `context.arena` with `T` inferred from `src`.
- **Generics:** `struct<K, V> { ... }` with `Class<K, V>` methods, monomorphized transitively at compile time by `vexc`.

## 7. Control Flow & Operators

- **Conditionals:** `if (...) { ... } else if (...) { ... } else { ... }`, plus ternary `cond ? a : b`.
- **Loops:** `while (...) { ... }`, `do { ... } while (...);`, multi-init `for (u32 i = 0, j = 10; i < j; i++) { ... }`, iterator/range `for (T item : iter)` / `for (i : Range.of(min, max)) { ... }`, with `break` and `continue`.
- **Exhaustive nested `switch`:** no implicit C fallthrough, supports arbitrary nesting (`switch` inside `switch`), and checks enum exhaustiveness when no `default` branch is present.
- **Operators:** arithmetic `+ - * / %`, **power `**`** (e.g. `2 ** 10`), bitwise **`^` (XOR)**, `&`, `|`, `~`, `<<`, `>>`, logical `&& || !`, comparisons `== != < <= > >=`, increments `++ --`, and compound assignments `+= -= *= /= %= &= |= ^= <<= >>=`.

## 8. Native `re` Memory, Jai-Style `context`, & Compile-Time Lifetime Checker

- **Pool -> Arena -> Handle (`re`-native):** OS page-backed `VexPool` (`16 KiB` on Apple Silicon, `4 KiB` elsewhere), 32-byte payload alignment floor, 32-byte negative `VexMemoryHeader` (`typeId` with `0xBE6C` sugar, veto `hash`, `length`, `pointer`), and `VEX_FREED_SENTINEL` poison.
- **Implicit `context` & `push_context`:** Every thread carries `context.arena` and `context.temp`. `Class(...)` allocates in `context.arena`; `push_context (myArena) { ... }` swaps the active arena cleanly for the block (restoring on exit, `return`, `break`, or `continue`).
- `vexc` statically rejects:
  - **Use-After-Free (`[UAF]`):** referencing a variable or alias after `deconstruct(obj)`, including across loop back-edges. Re-assigning via `obj = Class(...)` revives it.
  - **Double-Free (`[DOUBLE-FREE]`):** calling `deconstruct(obj)` twice.
  - **Typed `deconstruct` (`[LIFE]`):** `deconstruct(x)` accepts class handles only.
  - **`final` violations (`[FINAL]`):** reassigning a `final` binding, overriding a `final fn`, or inheriting a `final class`.
  - **`atomic` violations (`[ATOMIC]`):** assigning a non-atomic value to an `atomic` binding without `(atomic)`.
  - **`#hotcode` violations (`[HOT]`):** allocating or calling `Console.print` / `Console.throw` inside `#hotcode` methods.
  - **Nullability (`[NULL]`):** passing `null` to `#notnull` parameters or dereferencing provably `null` handles.
  - **Case-sensitive filename mismatch (`[NAME]`):** `class Name` must live in `Name.vex`.

## 9. Standard Library (`vex/`) & Diagnostics

Readable `.vex` stdlib sources live in `core/`:
- `core.annotation.Annotation` (`override`, `native`, `intention`, `overload`, `notnull`, `hotcode`, `packed`, `inline`)
- `core.lang.*` (`Class`, `Console`, `System`, `Range`, `Chars`)
- `core.math.Math` (`sinf`, `cosf`, `sqrtf`, `powf`, `pow`, `roundi`, `roundl`, `roundf`, `round`, `truncf`, `trunc`, `clamp`, `lerp`, ...)
- `core.reactive.Reactive` (`Reactive<T>`)
- `core.re.*` (native `re` floor: `MemoryArena`, `Transient`, `BitPool<T>`, `TypeId`, `StringBuilder`, `ByteBuffer`, `Variable`, `Varchar`, `TryCode`, `Try<T>`, `Array<T>`, `List<T>`, `ChunkedList<T>`, `Deque<T>`, `Queue<T>`, `Stack<T>`, `Ring<T>`, `HashMap<K, V>`, `HashSet<T>`, `LinkedList<T>`, `SymbolTable`, `Hash`, `SpinLock`, `File`, `Platform`).

## 10. Execution, Safety, & Comments

- **Build modes:** `--debug` traps integer overflow, divide-by-zero, stale/null handle deref, and `T[]`/`chars` bounds errors via `System.crash`; pure `-O2` mode strips validation layers for bare C speed.
- **`System.crash(...)`:** zero-alloc stderr dump (`FATAL`, location, message, `tip:`, stack trace) followed by `abort()` (`SIGABRT`) -- zero null-deref UB.
- **Zero-init:** uninitialized bindings and fixed arrays default to zero (`0`, `false`, `null`).
- **Equality:** `==`/`!=` work on primitives (including `string` content comparison) and `null` checks; class-to-class `==` is a compile error (`Class.equals(a, b)` required).
- **Comments:** `//` and `/* ... */` are valid in `.vex`; standard libraries and ceremony files use Javadoc `/** ... */` strictly above declarations with `@param`, `@return`, and `@field`.
- **Native intrinsics & inline `asm`:** `#native intrinsic ...;` declares compiler/runtime intrinsics; `asm(...)` lowers directly to `__asm__ volatile (...)` under `-O2`.
