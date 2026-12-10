# vex lang v1 Readiness Audit: Exhaustive Bug & Semantic-Ruling Catalog

This document is the complete, code-grounded audit of **every** open bug, soundness hole, missing semantic ruling, emitter UB, runtime/shim defect, driver gap, and `core/` rewrite item blocking **vex lang v1.0**.

> Scope: `language/compiler/` (`vex_lex.c`, `vex_parse.c`, `vex_ast.h`, `vex_check.c`, `vex_emit_c.c`, `main.c`), `language/runtime/` (`vex_runtime.c`, `vex_runtime.h`, `vex_os_shim.c`), `tools/vexlang`, and `core/`.

---

## Summary Ledger

| Subsystem | Open Defects / Gaps | Primary Blocker for v1.0 |
| :--- | :---: | :--- |
| 1. Lexical & Literal Rules (`vex_lex.c`) | 16 | Embedded `\0`, raw-bytes vs UTF-8, numeric/escape edge cases |
| 2. Parser & AST (`vex_parse.c`, `vex_ast.h`) | 24 | Lookahead ambiguities, quadratic arena growth, `for`/`switch`/lambda/generic edge cases |
| 3. Control Flow: `if` / `else` / `else if` | 14 | Non-bool conditions, broken `isNullKnown` joins, `else` narrowing missing, dead-branch handling |
| 4. Control Flow: `while()` | 12 | Non-bool conditions, `switch break` miscounted as loop exit, back-edge UAF/nullability |
| 5. Control Flow: `for` (all 4 forms + `for-in`) | 18 | Unchecked init types/shadowing, `for (u32 a, i64 b)` C mis-emit, unchecked `for-in` iterable/elem types |
| 6. Control Flow: `switch` | 16 | Non-enum/non-int switch exprs, unchecked case types, `break` inside `switch`, empty arms, missing null-join |
| 7. Slicing `[first, last]` & Indexing `T[N]` / `arr[i]` | 16 | Double-evaluation UB, pre-check pointer arithmetic UB, signed-var `T[n]` wrap, `[first, last]` half-open mismatch |
| 8. Functions, Lambdas, `construct` & Empty-Body Rules | 18 | Empty `;` arms in `if`/`while`/`for`/`switch`, non-private empty `construct()`, closure captures, `fn` equality |
| 9. Types, Primitives, `#primitive`, Casts & Operators | 22 | `u32 x = -1` / `u8 x = 999999`, `INT_MIN / -1`, compound-assign `[DIV-ZERO]`/`[SHIFT]`/`[OP]`, non-local assigns |
| 10. Memory Safety, `doctor` CFG, `#notnull`, `#final`, `atomic`, `#hotcode` | 26 | Loop/switch CFG breaks liveness, alias drops, `self.field` UAF, `#hotcode` depth>8 fail-open, `#final`/`atomic` bypasses |
| 11. `extern` FFI & Multi-Language Targets (`.h`, `.class`, `.py`, etc.) | 14 | Missing header-not-found check in `vexc`, unchecked C ABI signatures, no `.class`/`.py`/`.dylib` bridge |
| 12. C23 Emitter (`vex_emit_c.c`) | 22 | Double evaluation, unmangled `_vex_*`/C keywords, non-`IDENT` `(Class) expr` fallback, missing release overflow/shift traps |
| 13. Runtime & OS Shim (`vex_runtime.*`, `vex_os_shim.c`) | 18 | Cross-thread `VexArena` races, `temp_leave` outer-scope wipe, 32-bit gen wrap, `backtrace()` in signal handler, fallback PRNG |
| 14. Driver & CLI (`main.c`, `tools/vexlang`) | 12 | Sequential clang loop, mtime-only `.o` cache, `snprintf` truncation, non-regular file read, CWD shadowing |
| 15. `core/` Internal Library Rewrites & `core/shim/` | 28 | `File()` vs `File.create()`, `i32` violating `TYPE-001`, `#primitive` wrappers, `core/test/Main.vex` warnings, `core/shim/` CVEs |

---

## 1. Lexical & Literal Rules (`vex_lex.c`, `vex_lex.h`)

1. **[FIXED] Embedded NUL (`\0`) source truncation (`CWE-170`)** -- `vex_lex_all` now takes exact `srcLen` from `VexCli_readFile` and reports `[LEX-011]` on embedded NUL bytes across source, comments, and strings instead of truncating.
2. **Octal / hex escape validation gaps (`LEX-010`)** -- `vex_lex.c`: Unrecognized or malformed `\x` / `\u` escapes in strings/chars are not uniformly rejected with `[LEX-010]`.
3. **Multi-byte UTF-8 inside char literals (`'ab'` vs `'é'`)** -- `vex_lex.c`: `utf8` char literals need an explicit ruling on whether non-ASCII UTF-8 codepoints (`'é'`) are forbidden (since `utf8` is 1 byte) or must be `string`.
4. **Integer literal overflow at lex/parse boundary** -- `vex_lex.c` / `vex_check.c`: `99999999999999999999999` overflows `i64` in `strtoll` during constant folding without an explicit `[LEX-009]` overflow diagnostic.
5. **[FIXED] Leading-zero decimal vs octal confusion** -- `vex_lex.c` now rejects leading-zero decimal integers (`0123`) with `[LEX-009]` while allowing `0`, `0.5`, `0x...`, and `0b...`.
6. **Float literals without leading/trailing digits** -- `vex_lex.c`: `.5` and `5.` handling vs `1.field` / `1..2` must be explicitly ruled (`0.5` required or allowed).
7. **Hex float literals (`0x1.fp3`)** -- Not explicitly ruled in `LEXICAL_RULES.md` vs `vex_lex.c`.
8. **[FIXED] Underscore placement in numeric literals (`_100`, `100_`, `1__0`, `0x_1`)** -- `vex_lex.c` now rejects leading/trailing/consecutive underscores and underscores adjacent to `0x`/`0b`/`.` with `[LEX-009]`.
9. **[FIXED] Float exponent sign/digits (`1e`, `1e+`, `1e_2`)** -- `vex_lex.c` now rejects incomplete or malformed float exponents with `[LEX-009]`.
10. **[FIXED] Raw CR (`\r`) line endings in strings/comments** -- `vex_lex.c` stops string scanning at raw `\r` (and `\\\r`) and reports `[LEX-010]`.
11. **[FIXED] Unterminated block comments (`/* ...`)** -- `vex_lex.c` now reports `[LEX-010]` at the opening `/*` line and column.
12. **Nested block comments (`/* /* */ */`)** -- Needs an explicit ruling (forbidden vs nested) in `LEXICAL_RULES.md` and `vex_lex.c`.
13. **Control characters (`0x01..0x1F`, `0x7F`) in source** -- Stray ASCII control bytes outside strings/comments are not explicitly rejected.
14. **[FIXED] BOM (`0xEF 0xBB 0xBF`) handling** -- `vex_lex_all` strips a leading UTF-8 BOM at offset 0 cleanly.
15. **Token `line`/`col` overflow on huge generated files** -- `u32` line/col tracking has no overflow guard.
16. **Reserved `__` check (`LEX-002`) vs C23 `_` + uppercase (`_Foo`)** -- `_Foo` in C23 is reserved in file scope; `vex_emit_c.c` emits user identifiers verbatim without prefixing, risking C stdlib macro/reserved-name collisions.

---

## 2. Parser & AST (`vex_parse.c`, `vex_ast.h`)

17. **[FIXED] `dottedPath` raw comment slicing** -- `VexParser_dottedPath` now rebuilds multi-segment dotted paths from identifier tokens joined by `.` in the arena.
18. **Quadratic `+ 1u` array growth across parser lists** -- `vex_parse.c`: `imports`, `methods`, `enums`, `annotations`, `externs`, `modVars`, `nestedClasses`, `variants` still grow by `+ 1u` per item (`O(n^2)` arena waste).
19. **Speculative generic parse leak** -- `vex_parse.c`: Failed `VexParser_parseGenericArgs` calls allocate into the arena before rewinding `(*p).pos`.
20. **`VexCompilerArena_grow` overflow risk in parser** -- `vex_parse.c` calls grow without a shared checked-mul wrapper in all call sites.
21. **Ambiguous `a < b > (c)` vs generic call `fn<T>(c)`** -- `vex_parse.c:525-540`: `(x < y) > (z)` can mis-backtrack or fail if `y` is an identifier.
22. **[FIXED] Generic type arguments on `for (Box<u32> b : items)` and `for (Box<u32> b = ...; ...)`** -- Parsed in `VexParser_forStmt` with `genericArgs`/`genericArgCount` on `VexForInitVar` and `forIn`, checked unmangled in `vex_check.c`, and mangled on emission in `vex_emit_c.c`.
23. **[FIXED] `#final` / `atomic` / `#notnull` on `for` loop variables** -- Parsed in `VexParser_forStmt`, stored on `VexForInitVar`/`forIn`, and wired into `VexScope_add` in `vex_check.c` so `#final` reassignment raises `[FINAL]`.
24. **Function-typed variables in `for` headers** -- `for (fn() f = ...; ...)` is not supported by `VexParser_forStmt`.
25. **[FIXED] Cast expression `(T) expr` vs parenthesized `(expr)` ambiguity** -- `VexParser_unaryImpl` now parses generic type arguments `(Box<u32>) x` and stores `genericArgs`/`genericArgCount` on `VexExpr.cast`, keeping `typeName` unmangled for `vex_check.c` and mangling in `vex_emit_c.c`.
26. **[FIXED] Cast of negative/unary expressions `(u32) -1` vs binary `(u32) - 1`** -- `(x) - 1` where `x` is a local variable can be misparsed as a cast if `x` happens to be an `IDENT` followed by `RPAREN` and `MINUS` (`VexParser_isExprStart(VEX_TOK_MINUS)` is `true`!). **Critical parser bug!** `(x) - 1` parses as `(x)(-1)` cast instead of subtraction!
27. **[FIXED] Same cast bug for `(x) ++` / `(x) --`** -- `VexParser_isExprStart` includes `PLUS_PLUS` and `MINUS_MINUS`, so `(x) + 1` works only because `+` is not in `isExprStart`, whereas `(x) - 1` and `(x) ++y` misparse as casts!
28. **[FIXED] Array/slice length in `for-in` (`for (u32[] row : matrix)`)** -- `vex_emit_c.c` and `vex_doctor.c` now propagate `forIn.isSlice` to `VexEmit_typeSpec`, `VexEmit_pushLocal`, and `VexDoctor_addSlot`.
29. **Nested class visibility & `#import` resolution** -- `Outer::Inner` `#import` parses, but nested classes inside nested classes (`A::B::C`) and private nested classes are inconsistently checked.
30. **Module variables (`modVars`) with `fn()` type** -- `VexParser_parseClassBody` does not support `fn() callback = ...;` at class/module scope.
31. **`#primitive` nested classes & generics** -- `#primitive class Box<T>` has no check for generic substitution in `VexEmit_emitStructAndAccessors` when `T` is a class handle vs primitive.
32. **[FIXED] Constructor modifiers in `vex_parse.c`** -- Invalid modifiers/annotations on `construct` (`abstract`, `#override`, `#final`, `atomic`, `#intrinsic`, `#getter`, `#setter`, `#notnull`, `#primitive`) are now rejected with `[CTOR]`.
33. **`construct` with generic parameters on constructor itself (`construct<T>(...)`)** -- Not rejected cleanly with a clear `[CTOR]` diagnostic.
34. **[FIXED] Multiple `struct {}` blocks in one class** -- Duplicate `struct {}` blocks are now rejected with `[STRUCT]`.
35. **Duplicate `extern "h.h"` blocks** -- Allowed silently without deduplicating `#include` emission.
36. **Annotations with arguments (`#intention("reason")`)** -- `VexParser_parseAnnotationUse` skips balanced `(...)` without validating argument count/types against `Annotation` declarations (`ANNOT-001` is unimplemented for args!).
37. **Trailing comma in parameter lists / argument lists / struct fields** -- Struct fields allow `;` or `,` inconsistently; trailing comma in `foo(a,)` fails without recovery.
38. **Empty `enum` or empty `Annotation` or empty `struct {}`** -- `struct {}` with 0 fields is accepted on regular classes (emitting empty `struct NameData {}`, which is a GCC/Clang extension and non-standard C23!).
39. **[FIXED] Method `hasSelf` when `self` is not the first parameter (`fn foo(u32 x, self)`)** -- `VexParser_paramList` now rejects `self` at parameter index `> 0` with `[PARAM]`.
40. **Lambda with explicit return type (`u32(u32 x) { return x; }` as an expression argument)** -- Only works in `varDecl` initializer, not when passed directly as a call argument `apply(u32(u32 x) { ... })`.

---

## 3. Control Flow: `if` / `else` / `else if`

41. **[FIXED] Non-boolean `if` condition accepted (`if (42)`, `if ("hello")`, `if (3.14)`)** -- `vex_check.c:3852`: `ifStmt.cond` is never checked to be `bool` or a class handle (`if (obj)`).
42. **[FIXED] Broken `isNullKnown` join after `if`/`else`** -- `VEX_STMT_IF` in `vex_check.c` now snapshots `beforeNull`/`afterThenNull` and joins `isNullKnown` across branches.
43. **[FIXED] No `isNullKnown = false` narrowing in `else` of `if (x == null)`** -- `VEX_STMT_IF` narrows `isNullKnown = false` inside `else` for `x == null` / `null == x`.
44. **[FIXED] No `isNullKnown = true` narrowing inside `else` of `if (x != null)`** -- `VEX_STMT_IF` narrows `isNullKnown = true` inside `else` for `x != null` / `null != x`.
45. **Compound null-check narrowing missing (`if (x != null && x.len > 0)`)** -- `x.len` or `x.field` on the RHS of `&&` fails or doesn't narrow, and `if (x == null || x.len == 0)` is not narrowed.
46. **Negated null-check narrowing missing (`if (!(x == null))`)** -- Only literal `x != null` is recognized.
47. **`else if` chain liveness/nullability loss** -- Because `else if` is lowered as `else { if (...) }`, a return in `else if` combined with `else` doesn't propagate narrowing cleanly to post-chain statements.
48. **Re-allocation / reconstruction inside `if` branch** -- `if (cond) { deconstruct(x); x = Foo(); }` sets `afterThen = ALIVE`, which is fine, **unless** `deconstruct(x)` happened in `then` and `else` did NOT reconstruct: `else` restores `before` (`ALIVE`), then line 3895 marks `VEX_LIVE_DECONSTRUCTED` (right), **but** if `then` reconstructed a previously-deconstructed `x` and `else` did not, line 3895 leaves it `ALIVE` instead of `MAYBE_DEAD` -> missed `[UAF]`/`[DOUBLE-FREE]`!
49. **Empty `if (cond) ;` / `else ;` bodies** -- Accepted silently by `VexParser_bodyStmts` without `[EMPTY]` or warning.
50. **Single-statement `if (cond) Obj x = Obj();` scope leak** -- `VexCheck_stmts` pops scope at end of `thenStmts`, which is right, **except** if `VexScope` isn't pushed for a single-stmt `then` in `vex_emit_c.c` (Wait: `vex_emit_c.c` always wraps `if` in `{ ... }`, good, but `if (cond) return;` vs `if (cond) Obj x = Obj();` leaks arena allocation if un-deconstructed).
51. **Constant-false / constant-true `if (false)` / `if (true)` dead-branch checks** -- `if (false) { ... }` is never flagged as unreachable dead code, yet its declarations/errors still run (good) while `stmtsAlwaysExit` ignores constant `if (true)`.
52. **`if (obj)` on `#primitive` class** -- Since `VexCheck_isClassTypeName` now returns `false` for `#primitive`, `if (primObj)` must be explicitly rejected as non-boolean/non-handle (`[COND]` / `[TYPE]`).
53. **`if (x = 1)` assignment-in-condition** -- Rejected by parser (good), but produces a confusing `expected ')'` parse error instead of a clear semantic error.
54. **`else` dangling after single-statement `if` inside nested `if`** -- Standard C rule applies, but `vex_check.c` has no warning on ambiguous unbraced nested `if`/`else`.

---

## 4. Control Flow: `while()`

55. **[FIXED] Non-boolean `while()` condition accepted (`while (1)`, `while ("abc")`)** -- `vex_check.c:3913`: `whileStmt.cond` is never type-checked as `bool` or class handle.
56. **[FIXED] `switch break` miscounted as `while` exit** -- `VexCheck_loopHasReachableExit` now passes `allowBreak = false` into `VEX_STMT_SWITCH` so only `return`/`System.crash` inside a `switch` exits the enclosing loop.
57. **Back-edge UAF not caught when `deconstruct(x)` happens after `while (cond)` uses `x`** -- `while (x.alive) { deconstruct(x); }` checks `cond` once *before* the body, never *after* the body on the loop back-edge!
58. **`break` inside `while` wipes `VEX_LIVE_DECONSTRUCTED`** -- `VexCheck_checkLoopBody` snapshots/restores or fails to join `break` edges separately from loop-exit edges (`A-1` in `ARCHITECTURE_AND_AUDIT.md`).
59. **`continue` inside `while` skips back-edge liveness check** -- `if (c) { deconstruct(x); continue; }` leaves `x` deconstructed on the next iteration, which is only caught if `deconstruct(x)` wasn't inside an exiting `if`.
60. **`while (false)` dead loop** -- Silently accepted without unreachable-code warning/error.
61. **`while (x != null)` inside `while` body** -- `x` is not narrowed to non-null inside the `while` body!
62. **`while (a || true)` / `while (1 == 1)`** -- `VexCheck_evalConstBoolWithInits` does not fold all constant boolean expressions (e.g. `1 == 1`, `true || flag`), bypassing `[INFINITE-LOOP]`.
63. **Loop-condition mutation via method call (`while (list.hasNext())`)** -- `VexCheck_condDependsOnlyOnFinal` only checks direct variable writes, which can false-positive or false-negative depending on whether `hasNext` mutates `self` vs global state.
64. **Empty `while (cond) ;`** -- Allowed by parser; if `cond` is a pure variable (`while (flag) ;`), `INFINITE-LOOP` catches it, but `while (check()) ;` is silently allowed without `[EMPTY]`.
65. **Single-line `while (cond) break;`** -- Allowed; needs consistent `CTRL-002` documentation on whether `while (true) break;` is valid or flagged.
66. **Loop nesting limit (`32`) mismatch** -- `vex_emit_c.c:2776` hard-fails at depth `32`, while `vex_check.c` has no depth check for loops.

---

## 5. Control Flow: `for` (All 4 Forms + `for-in`)

67. **[FIXED] Unchecked `for` init types (`for (u32 i = "bad"; ...)` passes!)** -- `vex_check.c:3942-3949`: `VexCheck_typesCompatible` is **never called** on `forC.inits[k].init`!
68. **[FIXED] Unchecked `for` init shadowing & primitive names (`for (u32 u8 = 0; ...)`)** -- `VexCheck_isReservedPrimitive` and `VexScope_findInCurrentScope` are **never called** for `for` init variables!
69. **[FIXED] Duplicate init names (`for (u32 i = 0, i = 1; ...)`)** -- Accepted by checker and fails in Clang!
70. **[FIXED] Multi-init type mismatch in C emitter (`for (u32 a = 0, i64 b = 0; ...)`)** -- `vex_parse.c` now parses per-variable types across comma-separated `for` inits and `vex_emit_c.c` emits a scoped `{ ... for (; cond; step) { ... } }` block when init types differ.
71. **[PARTIAL] Untyped `for (i = 0; i < 10; i++)` defaults to `i64` instead of `u32`** -- Fixed the empty `typeName` bypass in `vex_check.c` (now binds as `i64` matching C emission and enforces `[CAST]`/`[TYPE]` checks inside the loop body); switching the untyped default from `i64` to `u32` remains deferred.
72. **[FIXED] `for` condition not checked to be `bool`** -- `for (u32 i = 0; 42; i++)` passes `vexc check`!
73. **`for (u32 i = 10; i >= 0; i--)` unsigned wraparound infinite loop** -- `i >= 0` on `u32` is always true; `[INFINITE-LOOP]` does not detect unsigned `>= 0` tautologies (`A-7`).
74. **`for (u8 i = 0; i < 300; i++)` narrow integer wraparound infinite loop** -- `u8` wraps at `255`, so `i < 300` is always true (`[INFINITE-LOOP]` misses this).
75. **[FIXED] `for` step mutation not reflected in `condDependsOnlyOnFinal` / `evalConstBoolWithInits`** -- `for (u32 i = 0; i < 10; i += 2)` or `i = i + 2`: `i += 2` is a `VEX_EXPR_BINARY`? Wait: `+=` is a statement op in `VEX_STMT_ASSIGN`, NOT an expression! So `for (u32 i = 0; i < 10; i += 2)` is a **syntax/parse error** because `forC.step` only parses `VexParser_expr(p)`! **Major `for`-loop bug!**
76. **[FIXED] Same `for` step bug for `i = i + 2` (`for (u32 i = 0; i < 10; i = i + 2)`)** -- `VEX_TOK_ASSIGN` is not an expression operator in Vex, so `for (u32 i = 0; i < 10; i = i + 2)` fails to parse! Only `i++` / `i--` / `fnCall()` work as `for` steps!
77. **`for` step side-effect check (`[FOR-STEP]`) misses comma/nested pure subexpressions** -- `(i + 1)` is caught, but `((i))` or ternary `cond ? a : b` where neither branch mutates needs full purity check.
78. **[FIXED] `for (;;)` with `switch` `break` bypasses `[INFINITE-LOOP]`** -- Fixed via `allowBreak = false` in `VexCheck_loopHasReachableExit` for `VEX_STMT_SWITCH`.
79. **[FIXED] `for-in` (`for (T x : iterable)`) never checks `iterable` type** -- `vex_check.c:3988-3996`: `for (u32 x : 123)` or `for (u32 x : "hello")` passes `vexc check`!
80. **[FIXED] `for-in` never checks element type compatibility** -- `VEX_STMT_FOR_IN` in `vex_check.c` now checks slice element and `Range` integer compatibility with `[CAST]`.
81. **[FIXED] `for-in` never checks `VexCheck_isReservedPrimitive(varName)`** -- `for (u32 u8 : arr)` passes `vexc check`.
82. **[FIXED] `for-in` with slice element type emits broken C (`for (u32[] row : matrix)`)** -- `vex_emit_c.c` and `vex_doctor.c` now propagate `forIn.isSlice` when emitting and registering the loop variable.
83. **[PARTIAL] `for-in` untyped (`for (x : Range.of(0, 10))`) defaults to `i64` in C** -- Fixed the empty `typeName` bypass in `vex_check.c` (infers slice element type for slices and binds `i64` for `Range`, enforcing type checks inside the body); switching the `Range` untyped default from `i64` to `u32` remains deferred.
84. **`for-in` over `Range` with `min > max` or `u32` vs `i64`** -- `VexRange` in `vex_runtime.h` uses `i64 min, max`; `for (u32 x : Range.of(0, 10))` emits `for (u32 x = _vex_r.min; ...)` without checking if `min < 0`!

---

## 6. Control Flow: `switch`

85. **[FIXED] `switch (expr)` never type-checked** -- `vex_check.c:3998`: `switch ("hello")`, `switch (3.14)`, `switch (obj)` all pass `vexc check` and crash in Clang (`switch quantity not an integer`).
86. **[FIXED] `case val:` type never checked against `switch (expr)`** -- `VexCheck_switchExhaustive` now checks `case` label type compatibility against `switch (expr)` (`[SWITCH]`/`[ENUM]`).
87. **[FIXED] `case` expression not required to be compile-time constant** -- `VexCheck_isConstCaseExpr` now enforces compile-time constant `case` labels (`[SWITCH]`).
88. **[FIXED] Duplicate `case` values across different expressions (`case 1 + 1:` and `case 2:`)** -- `VexCheck_evalConstInt` now folds unary/binary integer constant expressions so `[DUP-CASE]` catches folded duplicates.
89. **[FIXED] Multiple `default:` arms** -- Not explicitly rejected in `vex_check.c` (Clang rejects `multiple default labels`, `vexc` should catch it cleanly with `[SWITCH]`).
90. **[FIXED] Empty `switch (x) {}` (0 cases)** -- Accepted silently instead of `[SWITCH]` / `[EMPTY]`.
91. **Empty `case` arm (`case 1: ;` or `case 1: {}`)** -- Bypassed `[EMPTY]` check.
92. **[FIXED] `break;` inside `switch` when `loopDepth == 0` is rejected (`[CTRL]`)** -- `vex_check.c:4036`: `switch (x) { case 1: break; }` outside a loop errors with `'break' is only valid inside a loop`!
93. **[FIXED] `break;` inside `switch` when `loopDepth > 0` has split semantics** -- `VexCheck_loopHasReachableExit` and `VEX_STMT_SWITCH` liveness now treat `switch` `break` strictly as exiting the `switch`, not the enclosing loop.
94. **[FIXED] `switch` exhaustiveness (`VexCheck_switchCoversAll`) fails on `self.enumField` or `getEnum()`** -- Both `VexCheck_switchExhaustive` and `VexCheck_switchCoversAll` now resolve the switched enum via `VexCheck_inferType`.
95. **[FIXED] `switch` exhaustiveness ignores enum owner class** -- `VexCheck_caseMatchesEnumVariant` now verifies both the enum owner name and variant name.
96. **[FIXED] `switch` liveness skips `caseExits` arms** -- `VEX_STMT_SWITCH` now passes `allowLoopCtrl = false` to `VexCheck_stmtsAlwaysExit` so `break;` arms merge liveness/nullability into post-switch state.
97. **[FIXED] `switch` never snapshots/joins `isNullKnown`** -- `VEX_STMT_SWITCH` snapshots `beforeNull` and joins `mergedNull` across non-exiting arms.
98. **`switch` on `string` (design decision needed for v1)** -- Currently unsupported; either explicitly forbid `switch (string)` with `[SWITCH]` or lower `string` switch cleanly.
99. **`switch` single-statement arm variable declaration (`case 1: u32 y = 1;`)** -- Allowed in Vex (`{ ... }` wrapped in C), but needs clear `CTRL-001` ruling.
100. **`default:` not last in `switch`** -- Allowed, but `[SWITCH]` should verify `default` uniqueness and placement.

---

## 7. Slicing `[first, last]` & Indexing `T[N]` / `arr[i]`

101. **[FIXED] Double-evaluation UB in `arr[start, end]`** -- `vex_emit_c.c:1287-1312`: `obj`, `start`, and `end` are emitted **twice** in `((obj).ptr + (start), vex_checked_slice_len((i64)(start), (i64)(end), obj.len, ...))`. Any side effect (`arr[i++, j++]` or `getSlice()[0, 2]`) executes twice!
102. **[FIXED] Pre-validation pointer-arithmetic UB (`obj.ptr + start`)** -- `vex_emit_c.c:1289-1295`: `obj.ptr + (start)` is evaluated *before* `vex_checked_slice_len` traps! If `start < 0` or `start > obj.len`, computing the OOB pointer is C23 UB before the trap runs (`B-8`).
103. **[FIXED] Double-evaluation UB in `arr[idx]`** -- `vex_emit_c.c:1229-1234`: `obj` is evaluated twice (`obj.ptr[vex_checked_idx(idx, obj.len, ...)]`), so `getArr()[0]` calls `getArr()` twice!
104. **[FIXED] Double-evaluation UB in `T[lenExpr]` allocation** -- `vex_emit_c.c:1214-1220`: `lenExpr` is evaluated twice (once in `vex_slice_alloc_raw`, once as `.len`), so `u32[nextLen()]` allocates one size and stores a different `.len` -> instant heap buffer overflow!
105. **[FIXED] Signed variable in `T[signedLen]`** -- `vex_emit_c.c` now routes signed slice allocation lengths through `vex_checked_alloc_len(i64 n, string file, u32 line)` in `vex_runtime.h`, trapping negative lengths with `FATAL MEMORY FAULT [INDEX_FAULT]` instead of wrapping to `SIZE_MAX`.
106. **`[first, last]` spec vs half-open `[start, end)` implementation** -- `vex_parse.c` & `SPEC.md` call it `[first, last]`, while `vex_checked_slice_len` computes `end - start` (exclusive `end`). Needs one locked v1 ruling and matching docs/error messages.
107. **`arr[,]` (both `start` and `end` omitted)** -- Parsed as valid `VEX_EXPR_SLICE` with `start == nullptr && end == nullptr`; needs explicit ruling (identity slice vs `[INDEX]` error).
108. **Slicing a non-sliceable literal (`"abc"[0, 2]` vs `123[0, 1]`)** -- `"abc"[0, 2]` works, but `null[0, 1]` or `(null)[0]` crashes at runtime instead of static `[NULL]`/`[INDEX]`.
109. **[FIXED] `arr[i]` lvalue vs rvalue on `string`** -- `string` is immutable, yet `s[0] = 'a';` is not rejected by `vex_check.c` (`VEX_STMT_ASSIGN` doesn't check if LHS `VEX_EXPR_INDEX` targets a `string`!) and fails in Clang or mutates a `const char*`! **Critical missing semantic rule!**
110. **[FIXED] Slice assignment `arr[0, 2] = other;` not rejected** -- `VEX_STMT_ASSIGN` only checks `IDENT`, `MEMBER` on `self`, etc.; assigning to `arr[0, 2]` or `getVal() = 1` passes `vexc check` and fails in Clang!
111. **Bounds check on `#final` / constant `T[N]`** -- `u32[] a = u32[3]; u32 x = a[5];` is only caught at runtime, not statically when `N` and `5` are both known constants.
112. **Fixed-size field/module array indexing (`arr[i]` where `arrayLen.len > 0`)** -- `B-13`: `vex_emit_c.c` checks local `arrayLen`, not struct/module arrays.
113. **Slice `for-in` (`for (u32 x : arr[1, 3])`)** -- Evaluates `arr[1, 3]` cleanly into `_vex_it`, except if `arr` is `null` (`.ptr == nullptr, .len == 0` is safe, `.len > 0` with `nullptr` is not checked).
114. **`utf8` char as index (`arr['a']`)** -- `vex_check.c:1802` explicitly allows `utf8` as an array index; confirm if intended or should require explicit `(u32) c`.
115. **`[first, last]` on `T[]` with `first == len` and `last == len`** -- `vex_checked_slice_len(len, len, len)` returns `0`, which is valid for empty tail slice, but `obj.ptr + len` is one-past-the-end; if `obj.ptr == nullptr && len == 0`, `nullptr + 0` in C23 is UB!
116. **Negative index on `string` in `vex_str_slice`** -- Runtime traps, but `s[-1]` as a non-constant signed `i32` is not statically warned/guarded.

---

## 8. Functions, Lambdas, `construct`, & Empty-Body Rules

117. **Empty `;` bodies in `if`, `else`, `while`, `for`, `switch` arms** -- `VexParser_bodyStmts` accepts `;` as `0` statements; `vex_check.c` does not enforce `[EMPTY]` or `#intention` on empty control-flow arms.
118. **Empty `private construct();` vs `private construct() {}` vs public `construct() {}`** -- `private construct();` is now allowed, while public `construct() {}` triggers `[EMPTY]`; should `construct() {}` with `#intention` be allowed or forbidden? Needs explicit v1 ruling.
119. **Empty `class Foo {}`** -- A class with no `struct`, no `methods`, no `enums`, no `annotations` is silently accepted.
120. **Unused local variables / parameters** -- Never flagged (no `[UNUSED]` warning or `#intention` rule).
121. **Unreachable statements after `return`, `break`, `continue`, `System.crash`** -- Never flagged by `vex_check.c` (`A-7`).
122. **[FIXED] Anonymous function variable re-assignment & `null` check** -- Calling a `fn()` variable that was initialized to `null` or `= {}` (with `#intention`) is not tracked by the `#notnull` lattice (`fn() f = null; f();` passes `vexc check` and segfaults at runtime!). **Critical safety bug!**
123. **[FIXED] Anonymous function parameter count/type check at call site** -- Calling `fn(u32, string) cb = ...; cb("wrong");` is not fully type-checked in `VEX_EXPR_CALL` (`vex_check.c` skips full arg-type checking on `isFnVar` calls!).
124. **Passing `Class::method` to `fn(...)` parameter** -- `foo(Console::print)` vs assigning `fn(...) x = Console::print` — `VEX_EXPR_FN_REF` type-inference & variadic `Console::print` forwarding inside function parameters is incomplete.
125. **Lambda return type inference when passed to `fn` param** -- `(u32 x) { return x + 1; }` passed directly to a method expecting `u32(u32)` lacks `returnType` propagation from the target parameter!
126. **Lambda capturing locals** -- Captureless only (`LAMBDA-001`), but `vex_check.c` doesn't always give a dedicated `[LAMBDA]` diagnostic explaining captures are forbidden (instead gives generic `undeclared identifier`).
127. **Calling `construct(...)` inside a non-constructor** -- `err_construct_outside_ctor.vex` catches `construct()`, but `self.construct()` or `construct` as an identifier in expressions needs strict `[CTOR]` coverage.
128. **Recursive `construct()` delegation (`construct(u32 a) { construct(a); }`)** -- Infinite constructor recursion is not caught by `[RECURSION]`.
129. **[FIXED] Multiple constructors with ambiguous arity** -- Rejected duplicate `construct(...)` arity in `vex_check.c` with `[CTOR]` (alongside `vex_overseer.c`), preventing C `ClassName_<arity>` collisions.
130. **Overloaded methods with same arity and same-family types** -- `VexEmit_emitMethodCName` mangles types, but `VexCheck_findMethodOverload` can fail to disambiguate `int_lit` (`foo(1)` when `foo(u32)` and `foo(i32)` both exist).
131. **Static method called on an instance (`obj.staticMethod()`) vs instance method called statically (`Class.instMethod(obj)`)** -- Both patterns exist in `core/`, causing ambiguity when a class has both static and instance overloads of the same name.
132. **Method called without `Class.` inside same class (`helper()`)** -- `vex_check.c` checks `currentFile`, but `VEX_EXPR_CALL` static-vs-instance `hasSelf` mismatch on unqualified calls inside instance methods is incomplete.
133. **`close(self)` signature enforcement** -- `close(self)` with extra parameters or non-`fn` return type is not rejected when `deconstruct` looks for `close(self)`.
134. **`main` signature enforcement** -- `i32 main(string... args)` is expected, but `fn main()`, `u32 main()`, or `main` in non-entry classes is not consistently validated.

---

## 9. Types, Primitives, `#primitive`, Casts, & Operators

135. **[FIXED] `u32 x = -1;` silently accepted** -- `int_lit` ignores negative sign / unsigned range (`A-5`).
136. **[FIXED] `u8 x = 999999;` silently accepted** -- `int_lit` range check against target integer width (`u8`, `i8`, `u16`, `i16`, `u32`, `i32`, `u64`, `i64`) is missing (`A-5`).
137. **`u32 x = myI32;` (signed-to-unsigned / narrowing)** -- `VexCheck_typesCompatible` checks exact type match (good), but `int_lit` bypasses range checks everywhere (assignments, returns, call arguments).
138. **[PARTIAL: runtime fixed in vex_runtime.h] `INT_MIN / -1` and `INT_MIN % -1` UB** -- `vex_runtime.h` (`vex_checked_div_i64`/`mod_i64`) now guards `INT64_MIN / -1`; static check in `vex_doctor.c` still pending (`A-8`, `B-12`).
139. **[FIXED] Compound-assign `[DIV-ZERO]`, `[SHIFT]`, `[OP]` bypass** -- `x /= 0;`, `x <<= 99;`, `b += 1;` (on `bool`) bypass `VEX_EXPR_BINARY` checks because `VEX_STMT_ASSIGN` doesn't run binary-op validation (`A-8`)!
140. **[FIXED] Folded-constant `[DIV-ZERO]` & `[SHIFT]` bypass** -- `VexCheck_evalConstInt` now folds unary `+`/`-`/`~` and binary `+`/`-`/`*`/`/`/`%`/`&`/`|`/`^`/`<<`/`>>` expressions.
141. **`int_lit` shift width** -- `1 << 33` on `u32 x = 1 << 33;` is undefined in C if `1` is 32-bit `int` (`A-8`).
142. **[FIXED] Release-mode shift UB (`x << n` where `n >= width` or `n < 0`)** -- `vex_emit_c.c` now emits `VEX_DBG_SHL`/`VEX_DBG_SHR` in both debug and `-O2` release builds (guarded by `!(*ctx).inConstInit` for static initializers) (`B-12`).
143. **Signed integer overflow in `+`, `-`, `*`, unary `-`** -- No runtime or static trap on signed overflow in `i8`/`i16`/`i32`/`i64` (`B-12`).
144. **[FIXED] Float-to-int cast UB (`(i32) NaN`, `(u32) -1.5`, `(u32) 1e20`)** -- `vex_emit_c.c` now emits `vex_checked_f64_to_*` in both debug and `-O2` release builds (guarded by `!(*ctx).inConstInit` for static initializers) (`B-12`).
145. **[FIXED] Non-local assignment type checks (`self.x = "bad";`, `obj.x = 1;`, `arr[0] = "bad";`)** -- `VEX_STMT_ASSIGN` in `vex_check.c` now runs `VexCheck_checkIntLitRange`, `VexCheck_typesCompatible`, and compound `[DIV-ZERO]`/`[SHIFT]` checks on `modVar`, `self.field`, non-`self` `obj.field`, and `arr[i]` targets.
146. **Arbitrary slice casts (`(u8[]) someOtherSlice`)** -- `VexCheck_checkCast` allows or mishandles slice-to-slice casts without element-size/type safety (`A-10`).
147. **Universal `null` assignment to primitives (`u32 x = null;`?)** -- Needs verification across `varDecl`, `assign`, `return`, and call args (`A-10`).
148. **Fail-open `!src.isKnown` in `VexCheck_typesCompatible`** -- When `VexCheck_inferType` returns `isKnown = false`, `typesCompatible` silently returns `true` (`A-10`), masking real type errors!
149. **`#primitive` generic classes (`#primitive class Optional<T>`)** -- Generic monomorphization + `#primitive` value struct emission needs end-to-end verification when `T` is a class handle vs primitive vs slice.
150. **`#primitive` equality (`a == b`)** -- Since `#primitive` is a value type (not an arena handle), decide whether `a == b` is forbidden (`[EQ]` like classes) or allowed field-wise.
151. **`#primitive` containing arena handles (`#primitive class Wrapper { struct { List<u32> items; } }`)** -- If a `#primitive` value struct holds an arena handle, `deconstruct(wrapper.items)` and UAF tracking on struct fields need explicit `doctor` rules.
152. **`#primitive` copy-by-value aliasing** -- Assigning `Prim a = b;` copies fields by value; if `b` holds a handle, `a` aliases it!
153. **`void*` / `any` unboxing (`(Class) anyVar`)** -- Non-`IDENT` `(Class) expr` emitter fallback (`B-4`) still reads/unboxes without full validation in all expression shapes.
154. **SIMD/Vector (`vec2i`, `vec3f`, `mat4f`, etc.) member swizzles & bounds** -- Field access on vector/matrix types needs strict component checking in `vex_check.c`.
155. **`Enum` bitwise/comparison operators** -- `e1 < e2` or `e1 + 1` on `Enum` types should be explicitly rejected (`[ENUM]`).
156. **`string` concatenation (`+`) vs `StringBuilder`** -- `a + b` on `string` is not supported; ensure clear `[OP]` diagnostic rather than C compile error.

---

## 10. Memory Safety, `doctor` CFG, `#notnull`, `#final`, `atomic`, `#hotcode`

157. **Loop `break`/`continue` & `switch break` wipe `VEX_LIVE_DECONSTRUCTED`** -- `A-1`: `vex_check.c:3545-3692` does not model separate `fallthrough`, `continue`, `loop-break`, `switch-break`, and `return-crash` CFG edges.
158. **Alias groups drop on reassignment/slices/branches** -- `A-2`: `a = b;` creates an alias group, but `a = c;`, `arr[0] = a;`, or `if` merges drop alias tracking.
159. **[FIXED] Untracked `deconstruct(self.field)`** -- `A-3`: `vex_check.c:3822-3842` validates that `self.field` is a handle/slice, but **never marks `self.field` as deconstructed**! Calling `deconstruct(self.buf); deconstruct(self.buf);` or using `self.buf` after `deconstruct(self.buf)` passes `vexc check`!
160. **Missing inter-procedural & duplicate-arg aliasing (`foo(x, x)` where `foo` deconstructs param 1)** -- `A-3`: `doctor` has no function summary / parameter-consumption effects! Calling `helper(x)` where `helper` calls `deconstruct(p)` leaves `x` marked `ALIVE` in the caller (`[UAF]` / `[DOUBLE-FREE]` miss!).
161. **Passing `x` into `List.add(x)` / struct field (escaping ownership)** -- Ownership escape is untracked.
162. **`self.method()` and `Owner::fn` bypass call/visibility/effect checks** -- `A-4`: `vex_check.c` skips full method-call validation on `self.method()` and `Owner::fn`.
163. **`#notnull` 3-state lattice gaps** -- `A-6`: `isNullKnown` is boolean (`unknown/maybe` vs `definitelyNull`), missing `NON_NULL` / `MAYBE_NULL` / `DEFINITELY_NULL` 3-state tracking; nullable returns from methods aren't tracked.
164. **`[HOT]` fails open past `depth > 8`** -- `A-9`: `VexCheck_exprAllocates` (`vex_check.c:1377`) returns `false` when `depth > 8`, letting `#hotcode` functions allocate if call depth exceeds 8!
165. **`[HOT]` skips loop headers, slice bounds, and member calls** -- `A-9`: `VexCheck_stmtsAllocate` doesn't scan `for` init/cond/step, `while` cond, or `obj.method()` receivers.
166. **`[HOT]` resolves wrong overload** -- `A-9`: `VexCheck_findMethod` picks the first method by name instead of `VexCheck_findMethodOverload`, checking the wrong overload for allocations!
167. **[FIXED] `[FINAL]` bypass via non-`self` receivers (`other.finalField = 1;`)** -- `VexCheck_checkFinalMemberMutation` enforces `[FINAL]` across `VEX_STMT_ASSIGN`, `VEX_EXPR_POSTFIX`, and `VEX_EXPR_UNARY` on all receivers.
168. **[PARTIAL] `[FINAL]` bypass via inherited fields, `deconstruct(finalObj)`, and unannotated overrides** -- Inherited `#final` fields are now enforced on `self` and non-`self` receivers; `deconstruct(finalObj)` and unannotated overrides remain open.
169. **[FIXED] `[ATOMIC]` bypass on compound assigns (`*=`, `/=`, `&=`, `|=`, `^=`, `<<=`, `>>=`)** -- `vex_emit_c.c` now emits `atomic_store_explicit`, `atomic_fetch_*_explicit`, and C23 CAS loops across all atomic targets (locals, `modVar`s, `self.field`, `obj.field`, inherited fields).
170. **[PARTIAL] `[ATOMIC]` bypass on inherited fields, chained members (`a.b.atomicFld`), and `modVar` initializers** -- Inherited atomic fields and chained members are now resolved in `vex_check.c` and emitted atomically in `vex_emit_c.c`; `modVar` non-`(atomic)` initializer check remains open.
171. **`[VIS]` bypass on non-`IDENT` receivers (`getObj().privField`), inherited fields, and `packageMatchesPath` suffix check** -- `A-13`.
172. **`[GETTER]` ignores callees, `self` aliases, `self.arr[0] = v`, and loop headers** -- `A-14`.
173. **`[RETURN]` & `[RECURSION]` gaps** -- `A-15`: Mutual recursion (`A -> B -> A` without base case) is not caught; `if (cond)` constant folding in `stmtsAlwaysExit` is incomplete.
174. **`buf[128]` truncation in `vex_check.c`** -- `A-16`: Fixed 128-byte buffers in `vex_check.c` silently truncate long mangled/qualified names.
175. **Static `[UAF]` when `fn` var captures a deconstructed handle?** -- Safe today only because captures are forbidden, must be ruled before closures ever land.
176. **`#intention` vs safety boundary enforcement in `vex_check.c`** -- Ensure `#intention` is never checked anywhere near `[UAF]`, `[DOUBLE-FREE]`, `[NULL]`, `[INDEX]`, `[DIV-ZERO]`, `[SHIFT]`, `[ATOMIC]`, `[FFI-001]`, `[FMT]`, `[VIS]`, `[PRIMITIVE]`, `[CTOR]`.
177. **Lean 4 formalization open goals (`DOC-004` .. `DOC-007`)** -- `VexDoctor/SafetyLedger.lean`: `AliasGraph`, `CfgFixpoint`, `HotcodeEscape`, and `PrimitiveLayout` are `.planned` and need proofs once `doctor` is extracted from `vex_check.c`.
178. **Rename `tools/doctor.py` -> `tools/health.py`** -- Resolve naming collision with `vex_doctor.c` (`ARCHITECTURE_AND_AUDIT.md`).
179. **[FIXED] Extract `overseer` (`vex_overseer.c/.h`)** -- Eliminate duplicated symbol/type/overload resolution between `vex_check.c` and `vex_emit_c.c`.
180. **[FIXED] Extract `doctor` (`vex_doctor.c/.h`)** -- Replace AST-walking `vex_check.c` with explicit CFG + finite lattice (`VexEdgeKind`).
181. **Constructor `[CTOR]` visibility on `internal construct` within nested classes** -- Verify `outerClassName` package inheritance for nested classes.
182. **`#notnull` on `construct(...)` return value** -- Constructors never return `null`, so `obj` initialized from `ClassName(...)` should start in `NON_NULL` state.

---

## 11. `extern` FFI & Multi-Language Targets (`.h`, `.class`, `.py`, etc.)

183. **`extern "missing.h"` file-not-found not checked by `vexc`** -- `vexc check` and `vex_parse.c` never verify that a local `extern "header.h"` file exists in `-I` / `-L` / system include paths; it passes `vexc check` and fails later inside `clang`!
184. **`extern "header.h"` ignores parameter types & counts (`hasParams` only)** -- `VexExternFn` (`vex_ast.h:348`) discards all parameter types and only stores `bool hasParams`, so `vexc` cannot type-check calls to `extern` C functions!
185. **Variadic `extern` functions (`printf`, `open`, `fcntl`)** -- `extern` signatures don't track `...`, risking ARM64 macOS ABI mismatch (stack vs register varargs).
186. **No `.class` (JVM bytecode) `extern` / FFI target** -- `extern "Foo.class" { ... }` is not supported; needs a JNI / bytecode-bridge design or explicit `[FFI]` routing.
187. **No `.py` (Python module) `extern` / FFI target** -- `extern "mod.py" { ... }` is not supported; needs CPython C-API / IPC bridge design or explicit `[FFI]` routing.
188. **No `.dylib` / `.so` / `.a` direct library `extern` annotation or manifest binding** -- Currently requires `-l` flags via CLI or `vex.toml` rather than declarative `#native` / `extern` metadata.
189. **`extern` struct/opaque-handle marshaling** -- No standardized `#opaque` / `extern` handle wrapper rule for passing C pointers safely without raw `u64` casts (`B-9`).
190. **`extern` header path traversal edge cases** -- `VexParser_isSafeExternHeader` blocks `..` and leading `/`, but needs testing for `\` on cross-platform paths and empty extensions.
191. **Duplicate `extern` function names across two headers** -- Not diagnosed by `vexc`.
192. **`extern` function shadowing a Vex method in the same class** -- Silent ambiguity in `vex_emit_c.c` vs `vex_check.c`.
193. **`#intrinsic` without matching `vex_runtime` or `extern` implementation** -- Accepted silently by `vexc check` and fails at link time with `Undefined symbols`.
194. **`extern` return type `string` vs `utf8[]` vs `const char*`** -- C `char*` returns are not auto-wrapped or rejected cleanly without an explicit marshaling rule.
195. **No `extern` symbol existence check when linking `.o` / `.a` / `.dylib`** -- `vexc check` cannot catch missing C symbols before `clang` link.
196. **Conditional `extern` per OS (`#native` / Apple vs Linux)** -- `core/graphics/GpuDevice.vex` includes both `shim/metal.h` and `shim/vulkan.h` unconditionally, relying on C preprocessor stubs inside those headers.

---

## 12. C23 Emitter (`vex_emit_c.c`, `vex_emit_c.h`)

197. **Duplicated type/overload resolution** -- `vex_emit_c.c` re-implements `findClass`, `resolveMethodOverload`, `findLocalType`, `substType` independently of `vex_check.c`, causing silent drift.
198. **Unmangled user identifiers vs C23 keywords & `_vex_*` runtime names (`B-15`)** -- Naming a Vex local `_vex_it`, `restrict`, `volatile`, `register`, `sizeof`, `typeof` collides with emitted C code!
199. **Constructor name collision for same-arity constructors (`construct(u32 a)` vs `construct(string s)`)** -- Both emit `ClassName_1(...)` in C!
200. **Non-`IDENT` `(Class) expr` unboxing fallback (`B-4`)** -- `(MyClass) getAny()` still needs unified `vex_checked_handle_live` validation without double-evaluating `getAny()`.
201. **[FIXED] `for (u32 a = 0, i64 b = 0; ...)` emits wrong C type for `b`** -- Fixed in `vex_parse.c` and `vex_emit_c.c`.
202. **[FIXED] `for (u32[] row : matrix)` emits `u32 row` instead of `VexSlice_u32 row`** -- Fixed in `vex_emit_c.c` and `vex_doctor.c`.
203. **[FIXED] Double evaluation in `T[lenExpr]`, `arr[idx]`, `arr[start, end]` (`B-8`)** -- Side-effecting expressions run twice.
204. **[FIXED] Pre-validation pointer arithmetic `obj.ptr + start` (`B-8`)** -- Evaluates OOB pointer before `vex_checked_slice_len`.
205. **[FIXED] Release-mode shift UB (`B-12`)** -- `VEX_DBG_SHL` / `VEX_DBG_SHR` now always-on in both debug and `-O2` release builds.
206. **Missing signed overflow & `INT_MIN / -1` traps (`B-12`)**.
207. **[FIXED] Missing float-to-int cast range/NaN traps (`B-12`)** -- `vex_checked_f64_to_*` now always-on in both debug and `-O2` release builds.
208. **`deconstruct(obj)` `close(self)` call order & vtable null checks (`B-13`)** -- Abstract handles with `vt == nullptr` or uninitialized vtable slots need safe traps.
209. **Fixed-size field/module array bounds (`B-13`)** -- Missing runtime bounds check when indexing struct/module array fields.
210. **[FIXED] Compound-assign on `atomic` fields/locals (`*=`, `/=`, `&=`, `|=`, `^=`, `<<=`, `>>=`)** -- Now emits `atomic_fetch_*_explicit` and C23 CAS loops across all atomic targets.
211. **Non-`#line`-escaped filenames in generated C (`B-1` partial check)** -- Ensure all `#line` directives escape `"` and `\`.
212. **`Console.print` `bytes` `_Generic` & `flockfile` portability (`B-15`)** -- `bytes` (`size_t`) vs `u64` on 64-bit platforms can trigger `_Generic` type ambiguity if `size_t` != `uint64_t` on non-LP64 targets.
213. **Generics with `#primitive` nested classes (`Outer_Prim_T`)** -- Tree-shaker (`VexReachTable`) and generic instantiation need coverage for `#primitive` generic specializations.
214. **Empty `struct {}` in non-`#primitive` class** -- Emits `struct NameData {};` (zero-sized struct is a GNU C extension, non-standard C23).
215. **Method `self` parameter not at index 0** -- Emitter assumes `self` is first if `hasSelf` is set.
216. **`fn` variable holding `null` called at runtime** -- Emits raw `fnVar(...)` call without `vex_checked_notnull` trap (`SAFE-001`).
217. **Lambda function pointer emission inside generic classes** -- Lambda naming (`_vex_lam_N`) inside generic monomorphizations can collide or fail forward-declaration order.
218. **`#inline` method emission inside `.h` vs `.c`** -- `#inline` methods referencing `private` helpers or `modVars` in `.c` fail to link when inlined into other translation units.

---

## 13. Runtime & OS Shim (`vex_runtime.c`, `vex_runtime.h`, `vex_os_shim.c`)

219. **[FIXED] Cross-thread data races & use-after-unmap TOCTOU in `VexArena` (`B-7`)** -- `vex_runtime.c` now synchronizes `VexArena` chunk lists/offsets via per-arena `atomic_flag lock` (strict `arena.lock -> s_chunk_lock` order), atomic `totalAllocated`/`activeBytes`, and CAS-based active-byte decrements.
220. **Stale-handle UAF in `vex_arena_reset` / `leave` (`B-6`)** -- Resetting an arena does not invalidate all outstanding handle generations if slabs are reused immediately.
221. **`vex_os_temp_leave` outer-scope wipe (`B-6`)** -- `vex_os_shim.c:72-88`: Nested temp arena scopes can wipe outer temp allocations.
222. **[FIXED] `VEX_MAX_CHUNK_SPANS = 4096` silent drop (`B-14`)** -- `vex_runtime.c` now dynamically grows the OS-mapped span table via `vex_os_map_pages`/`vex_os_unmap_pages` and fails fast with `SPAN_TABLE_OOM` on allocation failure.
223. **`lo` offset bug & keyless hash in chunk span lookup (`B-14`)** -- `vex_runtime.c:57-196`.
224. **32-bit generation counter wraparound (`B-14`)** -- After $2^{32}$ allocations/frees on a slot, generation wraps and can collide with a stale handle.
225. **[FIXED] Async-signal-unsafe `backtrace()` & missing `sigaltstack` in `vex_sig_handler` (`B-11`, `CWE-479`)** -- Removed `backtrace()`/`backtrace_symbols_fd()` from `vex_sig_handler` (kept in synchronous `vex_crash_dump`) and installed a 64 KiB static `sigaltstack` with `SA_RESETHAND | SA_ONSTACK`.
226. **Raw `u64` atomic/arena casts & OOB `write_str` in `vex_os_shim.c` (`B-9`)**.
227. **Hardcoded fallback PRNG in `vex_os_shim.c` (`B-9`)** -- Needs `getentropy()`/`getrandom()` without weak fallback.
228. **Null-pointer check in `vex_str_len` / `vex_str_eq`** -- Consistent handling when `string` has `{ nullptr, 0 }` vs `{ nullptr, >0 }`.
229. **`vex_checked_slice_len` when `ptr == nullptr && start == 0 && end == 0`** -- Returns `0` safely, but `ptr + start` in emitter must not add `0` to `nullptr` in C23.
230. **Arena leak on thread exit** -- Thread-local arenas in `VexThread` / `ReactiveThread` must cleanly tear down slabs on thread join/exit.
231. **[FIXED] `vex_dbg_div` / `vex_dbg_mod` missing `INT64_MIN / -1` check (`B-12`)** -- `vex_runtime.h` (`vex_checked_div_i64`/`mod_i64`) guards `INT64_MIN / -1`.
232. **[FIXED] `vex_dbg_shl` / `vex_dbg_shr` missing in release (`-O2`) builds (`B-12`)** -- Now always-on in both debug and `-O2` release builds.
233. **No runtime null-trap on `fn` variable invocation (`SAFE-001`)**.
234. **Memory pressure / OOM trap formatting** -- `vex_runtime.c` OOM messages should use async-signal-safe `write(2, ...)` when inside critical paths.
235. **Header-only `vex_runtime.h` `_Static_assert`s** -- Verify 32-byte alignment floor and header size on all supported targets (arm64 macOS, x86_64 Linux).
236. **Sanitizer suppression / ASan poisoning** -- Slab poisoning (`ASAN_POISON_MEMORY_REGION`) is not yet wired into `vex_arena_deconstruct` for `--sanitize` builds.

---

## 14. Driver & CLI (`main.c`, `tools/vexlang`)

237. **Sequential `VexCli_compileObj` loop (`main.c:626-669`)** -- Compiles every `.c` unit sequentially instead of parallelizing across CPU cores (major compile-speed bottleneck).
238. **Ordinal `ext_%zu.o` & mtime-only caching (`main.c`)** -- Changing unit order or `-L` paths can reuse stale `.o` files; needs content-hash caching.
239. **Unchecked `snprintf` & `relPath[512]` silent truncation (`C-8`, `main.c:144-622`)** -- Long paths silently truncate instead of failing cleanly.
240. **`VexCli_readFile` on non-regular files (directories/FIFOs/devices) (`C-11`, `main.c:40-65`)** -- Missing `S_ISREG` check.
241. **CWD shadowing & symlink containment in `tools/vexlang` (`C-12`, `tools/vexlang:335`)**.
242. **`ValueError` crash on `#import .` in `tools/vexlang` (`C-12`)**.
243. **No `--unity` single-TU C compilation flag** -- Clang re-parses headers for every `.c` unit.
244. **Duplicate `.vex` input file on CLI (`vexc build A.vex A.vex`)** -- Can register the same `VexFile` twice.
245. **Missing `extern` header search-path plumbing in `vexc check`** -- `vexc check` doesn't pass `-I` paths into `vex_check_program` to validate `extern "..."` file existence.
246. **Error exit codes & JSON diagnostic mode (`--json`)** -- `vex_lsp.py` and CI tools would benefit from structured diagnostics instead of stderr regexes.
247. **Debug vs Release incremental object dir separation** -- Verified for `rel`/`dbg`/`san`, but custom `-o` targets sharing `--obj-dir` without profile tags can mix `-O0` and `-O2` `.o` files.
248. **Windows / Linux target flags in `tools/vexlang`** -- macOS Apple Silicon flags (`-framework Security`, etc.) are hardcoded in some `core/io` / `core/graphics` paths without OS gating.

---

## 15. `core/` Internal Library Rewrites & `core/shim/`

### `core/re/` & `core/io/` Constructor & Handle Hygiene
249. **`core/re/File.vex` still uses public `construct(...)` instead of `private construct` + `File.create(...)` / `File.open(...)`** -- Javadoc (`File.vex:36`) and `core/io/VexHome.vex:336` still instantiate `File(...)` directly instead of `File.create(...)` / `File.open(...)` / `File.lock()` / `File.close()`.
250. **`core/main/Main.vex:13`** -- Scratch file references `File()` directly.
251. **`core/io/VexHome.vex:336`** -- Calls `File(indexPath, File.OpenMode.writeTruncate)` directly; must be updated once `File` constructor becomes `private`.
252. **`core/io/Download.vex`, `Http.vex`, `Tls.vex`, `WebSocket.vex`, `FrameInbox.vex`** -- Need end-to-end audit for `close(self)` on all OS socket/TLS handles and `deconstruct(...)` error paths.

### `core/` `TYPE-001` (`u32` Default) Violations
253. **`core/structures/Bvh.vex`** -- Uses `i32` for `axis`, `left`, `right`, `leftChild`, `rightChild`, `stackPtr`, `nodeIdx` (non-negative indices/counts/axes should use `u32`, with explicit sentinel enum or `#primitive optional` for null-child!).
254. **`core/structures/Spotlight.vex`** -- Uses `i32` for `calculateScore`, `keyScore`, `score`.
255. **`core/structures/SparseSet.vex`** -- Uses `i32` for `entityId` and `denseIndex` (non-negative IDs/indices should be `u32` + `#primitive` optional/sentinel).
256. **`core/structures/Sort.vex`** -- Comparator `i32 fn(bytes, bytes)` uses `i32` (justified for `< 0 / 0 / > 0`), while `partitionInt32` is specifically typed for `i32[]`; needs `u32[]` / `f64[]` / generic parity.
257. **`core/structures/Reactive.vex` & `core/lang/Probable.vex`** -- Still use boxed/regular class or `i32` examples in Javadocs instead of `#primitive` + `u32`.

### `#primitive` Candidates in `core/` (Value Wrappers)
258. **`core/lang/Probable.vex`** -- Should be `#primitive` (zero-alloc inline value wrapper).
259. **`core/structures/ReactivePrimitive.vex`** -- Should be `#primitive` (inline reactive value wrapper).
260. **`core/structures/ReactiveProbable.vex`** -- Should be `#primitive`.
261. **`core/lang/Optional.vex` (missing)** -- Add `#primitive class Optional<T>` once generic `#primitive` monomorphization is verified.
262. **`core/lang/Point.vex`, `Rectangle.vex`, `Range.vex`, `io/Span.vex`** -- Audit which small value types should become `#primitive` structs vs heap handles.

### `core/test/` & Compiler Warnings
263. **`core/test/Main.vex:211-212`** -- Emits Clang `-Wvoid-pointer-to-int-cast` (`((u32)(List_any_get(anyList, 0).ptr))`) in all 3 build profiles (`rel`, `dbg`, `san`)! Needs clean unboxing/integer wrapper or `i64`/`bytes` cast.
264. **Missing negative/edge coverage in `core/test/`** -- `core/graphics/`, `core/security/`, and `core/terminal/` are not exercised by `core/build_test.sh`.

### `core/shim/` C-Layer Security & Correctness (`B-10`)
265. **`core/shim/net_posix.c`** -- `offset + len` integer wraparound checks, URL/CLI option injection in download helpers, missing `EINTR` retry loops.
266. **`core/shim/tls_apple.c` / `tls_apple.h`** -- Certificate/hostname validation & error propagation audit.
267. **`core/shim/thread_os.c` / `thread_os.h`** -- Potential UAF / arena leaks across spawned `VexThread` / `ReactiveThread` lifecycles.
268. **`core/shim/system_mac.c`** -- `proc_listpids` OOB buffer sizing / retry loop audit.
269. **Texture/image multiplication overflows** -- Width * height * bpp overflow checks in `core/graphics/` shims (`B-10`).
270. **`core/shim/` C23 style compliance** -- Audit all `core/shim/*.c` and `*.h` files for strict `(*ptr).field` (zero `->`), zero `//`, and `-Wall -Wextra -Wpedantic` cleanliness.

### Remaining `core/` Semantics & Completeness
271. **`core/lang/Object.vex`** -- `Object()` is now blocked with `[CTOR]`; audit `Object.size`, `Object.align`, `Object.equals`, `Object.type` against `#primitive` and `abstract` classes.
272. **`core/lang/String.vex`** -- Now has `splitLine(string text)`; still needs `trim`, `startsWith`, `endsWith`, `contains`, `replace`, `split(string sep)` audited for `#hotcode` / allocation safety.
273. **`core/io/Regex.vex`, `RegexParser.vex`, `RegexProgram.vex`, `RegexVm.vex`** -- Audit for ReDoS / step-limit bounds and `u32` indexing.
274. **`core/security/DarkVault.vex`, `SecureThread.vex`** -- Audit memory zeroing on `close(self)` / `deconstruct` and CSPRNG backing (`B-9`).
275. **Error-handling model (`Try<T>` / `Probable<T>` / `#primitive`)** -- `SPEC.md` still has no recoverable error model for fallible `core.io` APIs (`Http`, `File`, `Json`, `Tls`) other than `null`, sentinel ints, or `System.crash`.
276. **`SPEC.md#L3` premature syntax freeze** -- `SPEC.md` locks "never goes to v2" while still at v0 with open recoverable-error, closure, and `#primitive` generic questions.

---

## Recommended Execution Order Toward v1.0

1. **Stage A -- Close Immediate Semantic & Control-Flow Holes (`vex_parse.c`, `vex_check.c`, `vex_emit_c.c`):**
   - Fix `(x) - 1` cast misparse, `for` step assignments (`i += 2`, `i = i + 2`), `for` init type/shadowing checks, `for-in` iterable/element checks, `if`/`while` boolean conditions, `switch` expr/case type checks + `break` disambiguation, non-local assignment type checks, `[EMPTY]` on `;` control-flow arms, `deconstruct(self.field)` tracking, `fn` null-call check, `u32 x = -1` / `u8 x = 999999` range checks, and `extern "missing.h"` file-existence checks.
2. **Stage B -- Extract `overseer` & `doctor` (`ARCHITECTURE_AND_AUDIT.md` Phases 2-3):**
   - Move symbol/type/overload/fold/callgraph into `vex_overseer.c/.h`, build per-method CFG with 5 edge kinds in `vex_doctor.c/.h`, close all `A-1`..`A-16` soundness holes, and prove `DOC-004`..`DOC-007` in `language/compiler/lean/`.
3. **Stage C -- Emitter & Runtime Hardening (`B-6`..`B-15`):**
   - Fix double evaluation in `T[n]` / `arr[i]` / `arr[first, last]` and pre-check pointer arithmetic, add release-mode shift/overflow/float-cast traps, fix `VexArena` thread safety and `VEX_MAX_CHUNK_SPANS`, and rewrite `core/` (`File.create()`, `#primitive` wrappers, `u32` default, `core/shim/`).
4. **Stage D -- `extern` Multi-Language FFI & Native/Fast Backend (`C-8`..`C-12` + `vex -> asm` / parallel driver):**
   - Parallelize `vexc` C compilation + content-hash `.o` cache, design `.class` / `.py` FFI bridges cleanly behind `extern`, and build the direct ARM64 Mach-O backend once `overseer` + `doctor` own all semantics.

### Queued Functional-Value & Deep `doctor` Rules
277. **No local variable capture in anonymous functions (`{ ... }`) [ENFORCED]:** Outside local variables or objects cannot be referenced inside a local anonymous function body unless they are class/module-level globals or passed explicitly as parameters (e.g., `i32 main(string... args) { fn() x = Console::flush; fn() y = { Console.print("hello world") x(); }; }` is invalid; must be written `fn(fn() x) y = { Console.print("hello world") x(); };`).
278. **Per-variable interval & overflow abstract interpretation (`vex_doctor.c`):** Track `[min, max]` intervals per local/loop variable across CFG blocks (popping slots on scope/method exit) to catch integer overflow, underflow, `INT_MIN / -1`, and loop-counter wraparound at compile time.
279. **Symbolic bounds proof for indexing (`arr[i]` / `arr[first, last]`):** Track symbolic relations (e.g. `0 <= i < arr.len`, `length <= arr.len`) so unverified bounds like `for (i32 i = 1; i < length; i++) u32 x = arr[i];` are rejected when `length` is not proven `<= arr.len` (hard error on proven OOB or unproved `#hotcode` index; elide runtime check when proven safe).
280. **Compile-time recursion & termination analysis (`vex_doctor.c`):** Extend `[RECURSION]` from direct unconditional self-recursion to mutual recursion SCCs and variant-decreasing checks (reject provably non-terminating recursion at compile time instead of waiting for a runtime stack overflow).
281. **Primitive class `parallel<T>` for general-purpose GPU compute (graphics, physics, ML/LLM, data):** `parallel<T>` is a lowercase `#primitive` generic type constrained to primitive or `#primitive` `T`. Any function returning `parallel<T>` (e.g. `parallel<u32> noise(u32 seed)`) is checked by `doctor` under strict GPU-safe rules (no heap/handles, no local capture, no void/side-effect-only calls, no recursion, only primitive/`#primitive` values) and lowered to Metal (MSL) / CUDA / WGSL / SPIR-V compute kernels (with CPU fallback) executed via `#intrinsic T[] run(self)` dispatch.
282. **`core/primitive/` 9-type primitive wrapper architecture [LOCKED]:** Lowercase generic `#primitive` value types in `core/primitive/` (`atomic<T>`, `parallel<T>`, `probable<T>`, `final<T>`, `future<T>`, `sync<T>`, `maybe<T>`, `reactive<T>`, `lazy<T>`). Because they are primitives, variables of these types behave transparently as their underlying primitive values in expressions/mutations (e.g. `reactive<u32> x = 99; Reactive.setOnChanged(x, fn); x++;` automatically triggers the reactive callback; `final<u32> limit = 10; u32 n = limit + 1;` reads directly while blocking writes), while companion operations live on static helper classes (`Reactive.*`, `Maybe.*`, `Probable.*`, etc.) keeping each `.vex` file small. `probable<T>` sampling returns `maybe<T>` so primitives/enums work without `null`.
283. **Replace `#final` annotation with `#sealed` and retire `final` / `atomic` keywords [LOCKED]:** Drop `#final` on classes/methods in favor of `#sealed` (`abstract -> abstract -> ... -> #sealed` for class hierarchies, and `#sealed` on methods to prevent `#override`). Retire `final` and `atomic` as reserved keywords once `final<T>` and `atomic<T>` in `core/primitive/` replace them (bringing the keyword surface down from 22 to 20).
284. **Operator overloading strictly for `#primitive` value types:** Built-in `vec*`/`mat*` already support `+`, `-`, `*`, `/` via Clang `ext_vector_type`. Custom operator overloading, if added, is restricted strictly to `#primitive` value types (banned on heap classes to guarantee zero hidden allocations).
