# vex lang Lexical & Naming Rules (v1.1)

## 1. Source Encoding

- Source files must be valid UTF-8 (no BOM).
- Line endings may be LF (`\n`) or CRLF (`\r\n`).

## 2. Identifiers (`LEX-001`, `LEX-002`)

- **Allowed first character:** ASCII letters `a-z`, `A-Z`, or underscore `_`.
- **Forbidden first character:** digits `0-9` and any symbol (`$`, `@`, `-`, `#`, `!`, etc.).
- **Allowed continuation characters:** ASCII letters `a-z`, `A-Z`, digits `0-9`, or underscore `_`.
- **Regex:** `^[A-Za-z_][A-Za-z0-9_]*$`
- **Case sensitivity:** all identifiers are strictly case-sensitive (`counter` and `Counter` are distinct).
- **Double-underscore ban (`LEX-002`):** identifiers starting with `__` are reserved for the C23 backend and forbidden in `.vex` user code.
- **No non-ASCII identifiers:** Unicode/emoji are allowed inside string literals and comments, not in identifier names.

### Naming Conventions (Style)

| Construct | Convention | Example |
| :--- | :--- | :--- |
| Class / File | `PascalCase` (enforced exact match) | `FancyCounter` in `FancyCounter.vex` |
| Package segments | `lowercase` (`PKG-002`) | `#package core.reactive` |
| Enum name | `PascalCase` | `enum State = { idle, active };` |
| Enum variants | `camelCase` or `lowercase` | `idle`, `inProgress` |
| Functions / methods | `camelCase` | `setOnChanged`, `clamp` |
| Variables / fields | `camelCase` | `maxCount`, `isReady` |
| Generic type params | Single uppercase letter or `PascalCase` | `T`, `K`, `V`, `Item` |

## 3. Reserved Keywords (`LEX-003`)

These words are reserved by the lexer and cannot be used as variable, field, class, or function names (contextual exception: `#package` and `#import` path segments may use lowercase folder names such as `core.annotation.Annotation`):

| Category | Keywords |
| :--- | :--- |
| Declarations | `class`, `struct`, `enum`, `annotation`, `inherits`, `extern`, `intrinsic`, `construct`, `deconstruct`, `fn` |
| Qualifiers | `public`, `private`, `final`, `atomic`, `discard` |
| Control flow | `if`, `else`, `while`, `do`, `for`, `switch`, `case`, `default`, `break`, `continue`, `return`, `asm` |
| Context & Values | `context`, `push_context`, `self`, `true`, `false`, `null`, `sizeof`, `alignof` |
| Directives | `#package`, `#import`, `#override`, `#native`, `#<AnnotationName>`, `#<ClassName>.<AnnotationName>` |

## 4. Reserved Primitive & SIMD Type Names (`LEX-004`)

Built-in type names cannot be shadowed by user classes or variables:

- **Signed integers:** `i8`, `i16`, `i32`, `i64`, `i128`
- **Unsigned integers & size:** `u8`, `u16`, `u32`, `u64`, `u128`, `bytes`
- **Floating point:** `b16` (bfloat16), `f16` (IEEE-754 half), `f32`, `f64`
- **Logical, text, dynamic:** `bool`, `utf8`, `string`, `chars`, `any`
- **SIMD vectors:** `vec2f`, `vec3f`, `vec4f`, `vec2d`, `vec3d`, `vec4d`, `vec2i`, `vec3i`, `vec4i`, `vec2u`, `vec3u`, `vec4u`
- **SIMD matrices:** `mat2f`, `mat3f`, `mat4f`, `mat2d`, `mat3d`, `mat4d`

## 5. Forbidden Syntax (`LEX-005`)

- `->` (arrow operator / arrow lambda) -- **forbidden everywhere**. Use `.` for member access and `(u32 x) { ... }` for inline lambdas.
- `readonly` / `const` / `volatile` -- **removed**. Use `final` and `atomic`.
- Raw C preprocessor macros (`#define`, `#ifdef`, `#include`) -- **forbidden**. Use `#package`, `#import`, `final`, and `extern "header.h" { ... }`.

## 6. Literals & Comments

- **Integers:** decimal (`42`, `1000000`), hex (`0xFF`), binary (`0b1010`).
- **Floats:** decimal with fraction (`0.0`, `3.14159`, optional `f`/`F` suffix).
- **Strings:** double-quoted UTF-8 (`"hello\n"`) with escapes (`\"`, `\\`, `\n`, `\r`, `\t`, `\0`, `\xHH`). No `${...}` interpolation.
- **Comments:** `// line comment`, `/* block comment */`, and Javadoc `/** ... */` (standard libraries use Javadoc `/** ... */` strictly above declarations).
