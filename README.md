# vex-programming-language/vex

The **vex lang** (`.vex`) v0.1.2 compiler (`vexc`), C23 runtime, language specifications, compiler corpus, `core.re` verification suite, TextMate grammar, and zero-dependency Python LSP server (`vex_lsp.py`).

## Repository Map

| Repository | Role | Source Language |
| :--- | :--- | :--- |
| **[`vex-programming-language/vex`](https://github.com/vex-programming-language/vex)** (this repo) | Compiler (`vexc`), C23 runtime, specs, corpus, editor bundle & LSP | C23, `.vex` fixtures, Python |
| **[`vex-programming-language/core`](https://github.com/vex-programming-language/core)** | Native `.vex` v0.1.2 stdlib (`core.annotation`, `core.lang`, `core.math`, `core.re`, `core.reactive`) & 21 platform modules + thin shims | `.vex` + C23/ObjC shims |
| **[`vex-lib/vexspoke`](https://github.com/vex-lib/vexspoke)** | Preserved legacy C23 library snapshot (no `.vex` sources) | C23 |

## Directory Layout

- `compiler/`: `vexc` C23 implementation (`vex_lex`, `vex_parse`, `vex_check`, `vex_emit_c`, `main`), plus `vex.tmLanguage.json` mirror.
- `runtime/`: `vex_runtime.{h,c}` (arena allocator, 16-byte generational handles, `T[]` / `chars` helpers, zero-alloc `System.crash` dump) and `vex_os_shim.{h,c}`.
- `spec/`: `SPEC.md`, `RULES.md`, `LEXICAL_RULES.md`, `SEMANTIC_RULES.md`, `FILE_AND_PACKAGE_RULES.md`.
- `corpus/`: Positive suites and 27 negative compiler rule tests (`[LEX-*]`, `[DISCARD]`, `[UAF]`, `[DOUBLE-FREE]`, `[NULL]`, `[HOT]`, etc.).
- `test/`: `test/re/Main.vex` native `core.re` verification suite.
- `editors/`: `editors/vex/` TextMate bundle, `vex_lsp.py`, and `install_clion.sh` (see [`editors/vex/README.md`](editors/vex/README.md)).
- `build/`: Gitignored local CMake build output (`build/vexc`).

## Build & Usage

```zsh
cmake -S . -B build && cmake --build build
```

When compiling `.vex` programs that import `core.*`, pass `-L <parent_dir_containing_core>` to `./build/vexc`.
