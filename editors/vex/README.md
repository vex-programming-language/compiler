# vex lang Editor Support (`language/editors/vex`)

TextMate syntax highlighting, bracket/comment rules, and a lightweight LSP server (`vex_lsp.py`) for **vex lang** (`.vex`) v0.1.2.

## Contents

- `package.json`: VS Code extension manifest (`0.1.2`) registering the `vex` language for `.vex` files.
- `language-configuration.json`: bracket pairs (`{}`, `[]`, `()`, `<>`), auto-closing quotes/Javadocs, and comment rules.
- `syntaxes/vex.tmLanguage.json`: TextMate grammar (`source.vex`) highlighting v0.1.2 primitives, SIMD types, postfix `T[]`, `{}`, `nullptr`, `**`, `::`, `...`, `#package`/`#import`/annotations, Javadoc `@param`/`@return`/`@field`, and flagging `->`, `__dunder`, and `..` outside comments/strings (mirrored in `language/compiler/vex.tmLanguage.json`).
- `vex_lsp.py`: zero-dependency Python 3 LSP server providing:
  - Live `vexc check` diagnostics (`[DISCARD]`, `[UAF]`, `[DOUBLE-FREE]`, `[NULL]`, `[HOT]`, `[PKG]`, etc.)
  - Hover Javadocs (`/** ... */`) for classes, methods, constants, and individual entries inside `annotation { ... }`
  - Go-to-definition for `#import`, `ClassName.member`, `ClassName::member`, and `#annotation`
  - Completions for `#` annotations, `ClassName.` / `ClassName::` members, and `.vex` v0.1.2 keywords/types
- `install_clion.sh`: registers this bundle and `vex_lsp.py` in CLion 2026.3 (`textmate.xml` + LSP4IJ `UserDefinedLanguageServerSettings.xml`).

## CLion Setup

Run the installer script (preserving any existing TextMate bundles and LSP4IJ servers):

```zsh
/Users/vexgraph/~vexlang/language/editors/vex/install_clion.sh
```

> **Important:** If CLion 2026.3 was open when `install_clion.sh` ran, CLion may overwrite `options/*.xml` in memory when you quit. Quit CLion, run `install_clion.sh`, and reopen CLion.

### Manual UI Setup (Fallback)

1. **Syntax Highlighting:** `Settings > Editor > TextMate Bundles` -> `+` -> select `/Users/vexgraph/~vexlang/language/editors/vex` -> `Apply`.
2. **LSP4IJ (Diagnostics, Hover, Go-to-Def, Completion):** `Settings > Languages & Frameworks > Language Servers` -> `+`:
   - Name: `vex lang (vexc)`
   - Command: `python3 /Users/vexgraph/~vexlang/language/editors/vex/vex_lsp.py`
   - Mappings -> File name patterns: `*.vex` (Language ID: `vex`)

## VS Code / Cursor Setup

Copy or symlink `/Users/vexgraph/~vexlang/language/editors/vex` into `~/.vscode/extensions/vex-lang` (or `~/.cursor/extensions/vex-lang`), then reload the window.

## GitHub Linguist (`.gitattributes`)

Each repository containing `.vex` files (`language/`, `core/`, and `~vexlang/`) includes a root `.gitattributes` rule:

```gitattributes
*.vex text eol=lf diff=java linguist-detectable=true linguist-language=Vex
```

GitHub Linguist requires a language to be registered in `github-linguist/linguist` (`lib/linguist/languages.yml`) before `Vex` appears in GitHub's repository language bar (`.vex` is currently unclaimed in `languages.yml`). For temporary GitHub syntax highlighting and bar counting before upstream registration, change `linguist-language=Vex` to `linguist-language=Java` or `linguist-language=C`.

When submitting upstream to `github-linguist/linguist`, add `Vex` referencing `source.vex` (`editors/vex/syntaxes/vex.tmLanguage.json`):

```yaml
Vex:
  type: programming
  color: "#4B6BFB"
  extensions:
  - ".vex"
  tm_scope: source.vex
  ace_mode: java
  language_id: ...
```
