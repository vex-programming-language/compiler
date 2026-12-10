# Vex (`vexc`) Architecture Blueprint & Security/Soundness Audit

## 1. Target 3-Stage In-Process Architecture

`vexc` runs as a single binary sharing one `VexCompilerArena` (zero IPC or AST serialization overhead), cleanly split into four modules:

1. **Frontend** (`vex_lex.c`, `vex_parse.c`) -- lexes and parses `.vex` source into a depth-bounded (`VEX_MAX_PARSE_DEPTH = 256`), immutable AST (`VexFile[]`).
2. **Overseer** (`vex_overseer.c/.h`) -- maps all metadata once: symbol tables, declaring-class owners, resolved `TypeId` per expression/statement, constant-folded values, variable/field usage maps, whole-program call graph, and tree-shake reachability mask (reusable by `vex_lsp.py`).
3. **Doctor** (`vex_doctor.c/.h`) -- strict borrow/lifetime/safety checker operating on a small per-method CFG with distinct `fallthrough`, `continue`, `loop-break`, `switch-break`, and `return-crash` edges:
   - `[UAF]` / `[DOUBLE-FREE]` with may-alias sets and `self.field` slots
   - 3-state `#notnull` lattice (`NON_NULL`, `MAYBE_NULL`, `DEFINITELY_NULL`)
   - `[FINAL]`, `[ATOMIC]`, `[HOT]` / `[GETTER]` call-graph fixpoint
   - `[INFINITE-LOOP]` / `[FOR-STEP]`, `[RETURN]`, `[RECURSION]` SCC, `[INDEX]` / `[DIV-ZERO]` / `[SHIFT]`
4. **Compiler** (`vex_compiler.h` + `vex_emit_c.c` today; pluggable native ARM64 Mach-O or LLVM/QBE backend later) -- dumb lowering of verified, resolved, tree-shaken IR (zero re-inference, zero name resolution). Note: a direct Apple Silicon Mach-O backend will also require Mach-O segments/relocations/dyld fixups, Apple ARM64 ABI FFI, and mandatory ad-hoc codesigning.

> **Naming collision note:** `tools/doctor.py` (`vexlang doctor`) is currently the repo health-check runner. Rename it to `tools/health.py` when extracting `vex_doctor.c` so `doctor` unambiguously refers to the borrow/lifetime/safety checker.

## 2. Draft Module Contracts (C23, `(*ptr).field`, no `->`, no `//`)

### `vex_overseer.h`

```c
#ifndef VEX_OVERSEER_H
#define VEX_OVERSEER_H

#include "vex_ast.h"

typedef struct VexResolvedType {
    VexStr name;
    bool   isSlice;
    bool   isKnown;
    bool   isLValue;
} VexResolvedType;

typedef struct VexExprMeta {
    readonly VexExpr *expr;
    VexResolvedType   type;
    readonly VexFile *ownerClass;
    readonly VexMethod *calleeMethod;
    readonly VexField  *resolvedField;
    bool              hasConstInt;
    i64               constInt;
    bool              hasConstBool;
    bool              constBool;
} VexExprMeta;

typedef struct VexOverseer {
    VexCompilerArena  *arena;
    readonly VexFile  *files;
    bytes              fileCount;
    VexExprMeta       *exprMeta;
    bytes              exprMetaCount;
    bool             **liveMethods;
    bool               hadError;
} VexOverseer;

bool vex_overseer_run(VexOverseer *ov, VexCompilerArena *arena,
                      readonly VexFile *files, bytes fileCount, bool isLib);

#endif
```

### `vex_doctor.h`

```c
#ifndef VEX_DOCTOR_H
#define VEX_DOCTOR_H

#include "vex_overseer.h"

typedef enum VexEdgeKind {
    VEX_EDGE_FALLTHROUGH = 0,
    VEX_EDGE_CONTINUE,
    VEX_EDGE_LOOP_BREAK,
    VEX_EDGE_SWITCH_BREAK,
    VEX_EDGE_RETURN_CRASH
} VexEdgeKind;

bool vex_doctor_check(readonly VexOverseer *ov);

#endif
```

### `vex_compiler.h`

```c
#ifndef VEX_COMPILER_H
#define VEX_COMPILER_H

#include "vex_overseer.h"

typedef struct VexCompileOptions {
    string outDir;
    bool   isDebug;
    bool   isSanitize;
    bool   isLib;
} VexCompileOptions;

bool vex_compiler_emit(readonly VexOverseer *ov, VexCompileOptions opts);

#endif
```

## 3. Security & Soundness Audit Status Ledger

| ID | Severity | Area | Summary & Location | Status | Target Owner |
| --- | --- | --- | --- | --- | --- |
| A-1 | Critical | Static Checker | Loop `break`/`continue` & `switch` `break` discard `VEX_LIVE_DECONSTRUCTED` (`vex_check.c:3545-3692`) | OPEN | `doctor` |
| A-2 | Critical | Static Checker | Alias groups drop on reassignment/slices/branches (`vex_check.c:3287-3696`) | OPEN | `doctor` |
| A-3 | Critical | Static Checker | Untracked `deconstruct(self.field)` & missing inter-procedural/dup-arg aliasing (`vex_check.c:3488-3508, 4323-4331`) | OPEN | `doctor` |
| A-4 | Critical | Static Checker | `self.method()` & `Owner::fn` bypass call/vis/effect checks (`vex_check.c:1974-1982, 902-948`) | OPEN | `overseer` |
| A-5 | High | Static Checker | Negative/signed slice lengths & bounds (`[INDEX]`); `u32 x = -1` / `u8 x = 999999` (`vex_check.c:1651-1727, 955-996`) | PARTIAL (const negative/inverted bounds FIXED; `int_lit` range & signed var OPEN) | `doctor` / `overseer` |
| A-6 | High | Static Checker | `#notnull` 3-state lattice gaps (`vex_check.c:94, 1613-1622, 3345-3575`) | OPEN | `doctor` |
| A-7 | High | Static Checker | `[INFINITE-LOOP]` / `[FOR-STEP]` `switch break`, unreachable code, `|| true`, narrow wrap, `u32 >= 0` (`vex_check.c:2572-3637`) | OPEN | `doctor` |
| A-8 | High | Static Checker | `[DIV-ZERO]` / `[SHIFT]` / `[OP]` on compound assigns, folded constants, `INT_MIN / -1`, `int_lit` shift width (`vex_check.c:1099-1129, 3307-3401`) | OPEN | `doctor` |
| A-9 | High | Static Checker | `[HOT]` fails open past depth 8, skips header/slice/member nodes, wrong overload (`vex_check.c:1362-1529`) | OPEN | `overseer` / `doctor` |
| A-10 | High | Static Checker | Unchecked non-local assigns, arbitrary slice casts, universal `null`, fail-open `!src.isKnown` (`vex_check.c:735-1037, 3329-3400`) | OPEN | `overseer` |
| A-11 | High | Static Checker | `[FINAL]` bypass via non-`self` receivers, inherited fields, `deconstruct`, unannotated overrides (`vex_check.c:1840-4271`) | OPEN | `overseer` / `doctor` |
| A-12 | High | Static Checker | `[ATOMIC]` bypass on compound assigns, inherited fields, chained members, modVar inits (`vex_check.c:286-3398, 4094-4113`) | OPEN | `doctor` |
| A-13 | High | Static Checker | `[VIS]` bypass on non-`IDENT` receivers, inherited fields, private ctors, `packageMatchesPath` suffix (`vex_check.c:1601-4002`) | OPEN | `overseer` |
| A-14 | Medium | Static Checker | `[GETTER]` ignores callees, `self` aliases, `self.arr[0]=v`, headers (`vex_check.c:1234-1357`) | OPEN | `doctor` |
| A-15 | Medium | Static Checker | `[SWITCH]` / `[RETURN]` / `[RECURSION]` gaps (`vex_check.c:2191-2511`) | OPEN | `doctor` |
| A-16 | Medium | Static Checker | C23 UB, `buf[128]` truncation, null-stmt deref (`vex_check.c:403-468, 3186-3374`) | PARTIAL (null-stmt/target guards FIXED; `buf[128]`/UB OPEN) | `overseer` |
| B-1 / C-1 | Critical | Emitter / Lexer / Parser | `extern "..."` `#include` injection, `#line` escaping, raw newlines in strings, `snprintf` bounds (`vex_emit_c.c:3609, 4021-4041`, `vex_lex.c:168-200`, `vex_parse.c:1551-1560`) | FIXED | `frontend` / `compiler` |
| B-2 | Critical | Runtime / Emitter | Integer overflows in arena & slice allocators (`vex_runtime.c:225-253, 425-482, 795-825`, `vex_runtime.h:323-404`) | FIXED (`vex_slice_alloc_raw`, `vex_block_copy_raw`, `vex_chunk_new`, `vex_arena_can_grow`, `vex_arena_try_alloc`, `vex_align_up_checked`, `vex_utf8_to_string`; `T[signedVar]` OPEN) | `runtime` |
| B-3 | Critical | Checker / Emitter | `Console.printf` unchecked format-string pass-through (`vex_check.c`, `vex_emit_c.c:1734-1744`) | FIXED | `doctor` / `compiler` |
| B-4 | Critical | Runtime / Emitter | `vex_unbox_handle` pre-validation read & generationless `VexAny` (`vex_runtime.h:120-123, 385`, `vex_runtime.c:865-880`, `vex_emit_c.c:1369-1399, 3522`) | FIXED (`VexAny.id` + `vex_checked_handle_live(val.id, ...)`; non-`IDENT` `(Class) expr` emitter fallback OPEN) | `runtime` / `compiler` |
| B-5 | High | Emitter | `VexEmitCtx.loopCtxDepths[32]` stack buffer overflow (`vex_emit_c.h:49-51`, `vex_emit_c.c:2631-2794`) | FIXED (`loopDepth >= 32u` guard + `hadError`) | `compiler` |
| B-6 | High | Runtime | Stale-handle UAF in `vex_arena_reset`/`leave` & outer-scope wipe in `vex_os_temp_leave` (`vex_runtime.c:381-693`, `vex_os_shim.c:72-88`) | OPEN | `runtime` |
| B-7 | High | Runtime | Cross-thread data races & use-after-unmap TOCTOU in `VexArena` (`vex_runtime.c:110-693`) | OPEN | `runtime` |
| B-8 | High | Emitter | Multiple expression evaluation & unsequenced `obj.ptr + start` in `T[expr]`/`obj[i]`/`obj[s,e]` (`vex_emit_c.c:1202-1332`) | OPEN | `compiler` |
| B-9 | High | Runtime | Raw `u64` atomic/arena casts, OOB `write_str`, hardcoded fallback RNG (`vex_os_shim.c:17-269`) | OPEN | `runtime` |
| B-10 | High | `core/shim/` | `offset + len` wraps, texture mul overflows, CLI/URL option injection, `thread_os` UAF/arena leaks, `proc_listpids` OOB | OPEN | `core/shim` |
| B-11 | Medium | Runtime | Async-signal-unsafe `backtrace()` & missing `sigaltstack` (`CWE-479`) (`vex_runtime.c:267-301`) | OPEN | `runtime` |
| B-12 | Medium | Emitter / Runtime | Missing signed overflow/negation/compound-assign/release shift & float-cast checks (`vex_emit_c.c:2374-2566`, `vex_runtime.h:635-709`) | OPEN | `compiler` / `runtime` |
| B-13 | Medium | Emitter / Runtime | Fixed-size field/module array bounds, abstract vtable null checks, `deconstruct` `close` order, `{ nullptr, len }` copy (`vex_runtime.h:346` copy FIXED; rest OPEN) | PARTIAL | `compiler` |
| B-14 | Medium | Runtime | `VEX_MAX_CHUNK_SPANS = 4096` silent drop, `lo` offset bug, keyless hash, 32-bit gen (`vex_runtime.c:57-196`) | OPEN | `runtime` |
| B-15 | Low | Emitter / Runtime | Unmangled `_vex_*` / C keywords, `Console.print` `bytes` `_Generic` & `flockfile`, portability (`vex_emit_c.c:2704`, `vex_runtime.h:831-856`) | PARTIAL (`Console.print` `puts`/`putchar` fast path FIXED; rest OPEN) | `compiler` / `runtime` |
| C-2 | High | Driver | Silent `runtimeDir` hijacking via `-I` (`main.c:391-400`, `tools/vexlang:578`) | FIXED (`--runtime-dir`) | `driver` |
| C-3 | High | Parser | Infinite loop + quadratic OOM in `VexParser_structBlock` (`vex_parse.c:1463-1541`) | FIXED | `frontend` |
| C-4 | High | Parser | Unbounded parser recursion stack overflow (`vex_parse.h`, `vex_parse.c`) | FIXED (`VEX_MAX_PARSE_DEPTH = 256`) | `frontend` |
| C-5 | High | Base / Lexer / Parser | Unsigned integer wraparound in `VexCompilerArena_alloc` & `VexStr_dupC` (`vex_base.h:148-188`) | PARTIAL (`vex_base.h` FIXED; `vex_parse.c` shared checked grow helper OPEN) | `frontend` |
| C-6 | High | Driver | `cc`/`ar` flag & `@rspfile` injection + `$PATH` hijack in `vexc run` (`main.c:261-638`) | FIXED | `driver` |
| C-7 | High | CLI | Path traversal & `#package` template injection in `vexlang new` (`tools/vexlang:189-306`) | FIXED | `driver` |
| C-8 | Medium | Driver | Unchecked `snprintf` & `relPath[512]` silent truncation (`main.c:144-622`) | OPEN | `driver` |
| C-9 | Medium | Parser | Quadratic `+ 1u` array growth & speculative generic parse leak (`vex_parse.c:164-2006`) | PARTIAL (`fields` geometric FIXED; remaining arrays/generics OPEN) | `frontend` |
| C-10 | Medium | Base / Parser | `memcmp(nullptr, "", 0)` UB in `VexStr_equalsC`, alloc null checks, `count - 1u` underflow (`vex_base.h:82-92`, `vex_parse.c:3-17`) | FIXED | `frontend` |
| C-11 | Medium | Driver / Lexer | `VexCli_readFile` non-regular files & embedded `\0` truncation differential (`main.c:40-65`, `vex_lex.c:83-91`) | OPEN | `frontend` / `driver` |
| C-12 | Medium | Parser / Driver | `dottedPath` raw comment slicing, CWD shadowing, symlink containment, `ValueError` on `#import .` (`vex_parse.c:92-113`, `tools/vexlang:335`) | OPEN | `frontend` / `driver` |

## 4. Phased Roadmap

1. **Phase 1 (Current):** Land all self-contained P0 security & crash fixes across `vex_base.h`, `vex_lex.c`, `vex_parse.*`, `vex_check.c`, `vex_runtime.*`, `vex_emit_c.*`, `main.c`, and `tools/vexlang`.
2. **Phase 2 (Extract `overseer`):** Move symbol tables, type inference, constant folding, call graph, and tree-shaking into `vex_overseer.c/.h`, and delete duplicated lookup/inference from `vex_emit_c.c`.
3. **Phase 3 (Extract `doctor`):** Build per-method CFG with separate `continue` / `loop-break` / `switch-break` / `return` edges in `vex_doctor.c/.h`, fixing all P1 `[UAF]`, alias, `#notnull`, `[INFINITE-LOOP]`, `[HOT]`, `[FINAL]`, and `[ATOMIC]` soundness gaps.
4. **Phase 4 (Runtime & `core/shim/` P1 Hardening):** Add RWLock + slab poisoning + `VexOS` `getrandom()` + async-signal-safe `vex_sig_handler` + `core/shim/` fixes.
5. **Phase 5 (Optional Native Mach-O Backend):** Evaluate direct ARM64 Mach-O emission behind `vex_compiler.h` once `overseer` and `doctor` own all semantics.
