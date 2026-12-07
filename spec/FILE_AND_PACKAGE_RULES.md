# vex lang File, Directory, & Package Rules (v1.1)

## 1. One Class Per File (`NAME-001`, `NAME-002`)

- Every `.vex` source file must declare **exactly one** top-level `class`.
- The `.vex` extension must be lowercase (`.vex`, never `.VEX` or `.Vex`).
- The top-level `class` name must match the filename stem **case-sensitively**:
  - Valid: `Annotation.vex` containing `class Annotation`
  - Invalid: `annotation.vex` containing `class Annotation` -> `[NAME]` error
  - Invalid: `BadCase.vex` containing `class badCase` -> `[NAME]` error
- Multiple top-level classes in one file are forbidden. Helper structs/enums/annotations belong inside their owning `class`.

## 2. Directory Collision Ban (`NAME-003`)

- No directory may contain two `.vex` files whose names differ only by case (for example `Counter.vex` and `counter.vex` in the same folder).
- This rule is enforced even on case-sensitive Linux filesystems so every vex lang repository stays 100% portable to macOS APFS and Windows NTFS.
- Generated C files are always emitted as `vex_gen_<ClassName>.h` and `vex_gen_<ClassName>.c` so user classes like `Math.vex` or `String.vex` can never shadow system C headers (`<math.h>`, `<string.h>`).

## 3. `#package` as Source of Truth (`PKG-001`, `PKG-002`)

- `#package` must appear at the top of the file before any `#import` or `class`.
- The `#package` path must match the file's directory path relative to the project root (or stdlib root):
  - `core/annotation/Annotation.vex` -> `#package core.annotation`
  - `core/reactive/Reactive.vex` -> `#package core.reactive`
  - `app/ui/Button.vex` -> `#package app.ui`
- Every `#package` segment must match `^[a-z][a-z0-9_]*$` (lowercase only, no leading digits or hyphens).

## 4. `#import` & Annotation Disambiguation (`PKG-003`)

- `#import a.b.c.ClassName` resolves to `<root>/a/b/c/ClassName.vex` (checking project root first, then `-L` package roots such as `core/`).
- Wildcard imports (`#import a.b.*`) are forbidden -- every imported class must be named explicitly so dependencies stay greppable.
- Duplicate `#import` lines for the same class are rejected.
- Importing a class that contains an `annotation { ... }` block brings its `#annotationName(...)` directives into scope.
- If two imported classes declare an annotation with the same name, unqualified `#name(...)` is a compile error (`[ANNOT]`); callers must qualify it as `#ClassName.name(...)`.
