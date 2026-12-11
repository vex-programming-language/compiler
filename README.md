# vex-programming-language/vexlang

The **vexlang** (`.vex`) v0.1.3 compiler (`vexc`), C23 runtime, language specifications, compiler corpus, `core.re` verification suite, TextMate grammar, and zero-dependency Python LSP server (`vex_lsp.py`).

## Repository Map

| Repository | Role | Source Language |
| :--- | :--- | :--- |
| **[`vex-programming-language/vex`](https://github.com/vex-programming-language/vex)** (this repo) | Compiler (`vexc`), C23 runtime, specs, corpus, editor bundle & LSP | C23, `.vex` fixtures, Python |
| **[`vex-programming-language/core`](https://github.com/vex-programming-language/core)** | Native `.vex` v0.1.3 stdlib (`core.annotation`, `core.lang`, `core.math`, `core.re`, `core.reactive`, `core.graphics`) & platform modules + thin shims | `.vex` + C23/ObjC shims |
| **[`vex-lib/vexspoke`](https://github.com/vex-lib/vexspoke)** | Preserved legacy C23 library snapshot (no `.vex` sources) | C23 |

## What's New in v0.1.3

- **`instance/` single-source word tables:** All language keywords, annotations, operators, primitives, and built-in methods live in `compiler/c23/instance/` (`grammar.h`, `annotation.h`, `operator.h`, `primitive.h`, `method.h`, `instance.c`) with zero stale removed-keyword tables.
- **`substrate/` static footprint analyzer:** Computes 64-bit ABI struct layouts (`size`, `align`, `padding`, `#packed`, `#scalar`), per-function local frame and call-graph `min..max` stack and heap/arena bounds (with recursion cycle detection), and whole-application lowest/largest substrate footprint via `vexc footprint <file.vex>` or `--substrate` on `check`/`emit`/`build`/`run`.
- **`bytes == u64` equivalence:** `bytes` and `u64` interoperate transparently without casts.
- **Two color primitives (`rgba8` and `color`):** `rgba8` is a 4-byte packed `u32` (`0xRRGGBBAA`, `.r/.g/.b/.a` as `u8`, usable in `rgba8[]` / `array<rgba8>`); `color` is a 16-byte `VexColor` (`f32 r, g, b, a`) with hex literals and explicit `(rgba8)` / `(color)` casts.
- **`#closeable` compile-time enforcement:** Classes annotated with `#closeable` must implement `#override bool close(self)` (`[CLOSEABLE]`), and CFG dataflow in `doctor/` rejects unclosed locals (`[UNCLOSED]`), double close (`[DOUBLE-CLOSE]`), and use-after-close (`[CLOSEABLE]`), while permitting escape via `return` or `self.field = obj`.
- **Chained declaration initializers:** Supported for both module-level declarations (`#final color white = WHITE = 0xFFFFFFFF;`) and locals (`i32 x = y = z = 42;`).
- **Modular C23 compiler layout:** Split `compiler/c23/` into `base/`, `instance/`, `diag/`, `ast/`, `lex/`, `parse/`, `overseer/`, `mir/`, `doctor/`, `check/`, `substrate/`, `emit/`, `cli/`, and a 12-line plugboard `main.c`, with zero `->`, zero `//`, zero `static inline` in compiler headers, and zero top-level `typedef struct`/`typedef enum` in compiler `.c` files.

## Directory Layout

- `compiler/c23/`: `vexc` C23 implementation organized by phase (`base/`, `instance/`, `diag/`, `ast/`, `lex/`, `parse/`, `overseer/`, `mir/`, `doctor/`, `check/`, `substrate/`, `emit/`, `cli/`, `main.c`), plus `compiler/compiler.properties` and `compiler/vex.tmLanguage.json`.
- `runtime/`: `vex_runtime.{h,c}` (arena allocator, 16-byte generational handles, `T[]` / `chars` helpers, `VexColor` / `rgba8` helpers, zero-alloc `System.crash` dump) and `vex_os_shim.{h,c}`.
- `spec/`: `SPEC.md`, `RULES.md`, `LEXICAL_RULES.md`, `SEMANTIC_RULES.md`, `FILE_AND_PACKAGE_RULES.md`.
- `corpus/`: Positive suites and negative compiler rule tests (`[LEX-*]`, `[DISCARD]`, `[UAF]`, `[DOUBLE-FREE]`, `[UNCLOSED]`, `[DOUBLE-CLOSE]`, `[NULL]`, `[HOT]`, etc.).
- `test/`: `test/re/Main.vex` native `core.re` verification suite and diagnostic checklists.
- `editors/`: `editors/vex/` TextMate bundle, `vex_lsp.py`, and `install_clion.sh` (see [`editors/vex/README.md`](editors/vex/README.md)).
- `build/`: Gitignored local CMake build output (`build/vexc`).

## Build & Usage

```zsh
cmake -S . -B build && cmake --build build
```

When compiling `.vex` programs that import `core.*`, pass `-L <parent_dir_containing_core>` to `./build/vexc`. To inspect static substrate bounds:

```zsh
./build/vexc footprint -L .. path/to/App.vex
```
