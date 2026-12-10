#!/usr/bin/env python3
"""Zero-dependency LSP server for vex lang (.vex) backed by vexc and Javadoc indexing."""

import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple
from urllib.parse import unquote, urlparse


SCRIPT_DIR = Path(__file__).resolve().parent
DEFAULT_WORKSPACE = SCRIPT_DIR.parent.parent.parent
DEFAULT_VEXC_CANDIDATES = [
    SCRIPT_DIR.parent.parent / "build" / "vexc",
    DEFAULT_WORKSPACE / "language" / "build" / "vexc",
    DEFAULT_WORKSPACE / "build" / "vexc",
]

DIAG_RE = re.compile(r"^(.+?):(\d+):(\d+):\s*(.+)$")
DIAG_LINE_RE = re.compile(r"^(.+?):(\d+):\s*(.+)$")
IMPORT_RE = re.compile(r"^\s*#import\s+([a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*)*\.[A-Za-z][A-Za-z0-9_]*)\b", re.M)
CLASS_RE = re.compile(r"^\s*(?:abstract\s+)?class\s+([A-Z][A-Za-z0-9_]*)\b")
METHOD_RE = re.compile(
    r"^\s*(?:(?:internal|private|extern)\s+)*([A-Za-z_][A-Za-z0-9_<>\[\]]*(?:\s*\.\.\.)?)\s+([a-z][A-Za-z0-9_]*)\s*\(([^)]*)\)"
)
CONST_RE = re.compile(r"^\s*(?:#final\s+)?([A-Za-z_][A-Za-z0-9_<>\[\]]*)\s+([A-Z][A-Z0-9_]*)\s*=")
ENUM_RE = re.compile(r"^\s*(?:internal\s+|private\s+)?enum\s+([A-Z][A-Za-z0-9_]*)\b")
ANNOT_DECL_RE = re.compile(r"^\s*([a-z][A-Za-z0-9_]*)\s*\(([^)]*)\)")

KEYWORDS = [
    "class", "abstract", "struct", "internal", "private", "atomic",
    "construct", "deconstruct", "extern", "fn", "self",
    "if", "else", "while", "for", "switch", "case", "default", "break",
    "continue", "return", "true", "false", "null",
]

PRIMITIVE_TYPES = [
    "i8", "i16", "i32", "i64", "i128",
    "u8", "u16", "u32", "u64", "u128",
    "bytes", "b16", "f16", "f32", "f64",
    "bool", "utf8", "string", "any", "enum",
    "array", "atomic", "final", "maybe", "probable", "future",
    "sync", "reactive", "lazy", "parallel", "virtual",
    "vec2", "vec3", "vec4", "ivec2", "ivec3", "ivec4",
    "uvec2", "uvec3", "uvec4", "bvec2", "bvec3", "bvec4",
    "dvec2", "dvec3", "dvec4",
    "mat2", "mat3", "mat4", "dmat2", "dmat3", "dmat4",
]


def uri_to_path(uri: str) -> Path:
    parsed = urlparse(uri)
    return Path(unquote(parsed.path)).resolve()


def path_to_uri(path: Path) -> str:
    return path.resolve().as_uri()


def format_javadoc(raw: str) -> str:
    lines = []
    for line in raw.splitlines():
        s = line.strip()
        if s.startswith("/**"):
            s = s[3:].strip()
        if s.endswith("*/"):
            s = s[:-2].strip()
        if s.startswith("*"):
            s = s[1:].lstrip()
        if s.startswith("@param "):
            parts = s[7:].strip().split(None, 1)
            if len(parts) == 2:
                s = f"**@param** `{parts[0]}` -- {parts[1]}"
            else:
                s = f"**@param** `{parts[0]}`"
        elif s.startswith("@return "):
            s = f"**@return** -- {s[8:].strip()}"
        elif s.startswith("@field "):
            parts = s[7:].strip().split(None, 1)
            if len(parts) == 2:
                s = f"**@field** `{parts[0]}` -- {parts[1]}"
            else:
                s = f"**@field** `{parts[0]}`"
        lines.append(s)
    while lines and not lines[0]:
        lines.pop(0)
    while lines and not lines[-1]:
        lines.pop()
    return "\n".join(lines)


class SymbolEntry:
    def __init__(self, name: str, kind: str, sig: str, doc: str, path: Path, line: int, col: int = 0):
        self.name = name
        self.kind = kind
        self.sig = sig
        self.doc = doc
        self.path = path
        self.line = line
        self.col = col


class VexFileIndex:
    def __init__(self, path: Path, text: str):
        self.path = path
        self.class_name: Optional[str] = None
        self.class_doc: str = ""
        self.class_line: int = 0
        self.imports: Dict[str, str] = {}
        self.members: Dict[str, SymbolEntry] = {}
        self.annotations: Dict[str, SymbolEntry] = {}
        self._parse(text)

    def _parse(self, text: str) -> None:
        for m in IMPORT_RE.finditer(text):
            fq = m.group(1)
            cls = fq.rsplit(".", 1)[-1]
            self.imports[cls] = fq

        lines = text.splitlines()
        pending_doc_lines: List[str] = []
        in_doc = False
        in_annot_block = False
        annot_depth = 0
        in_extern_block = False
        extern_depth = 0

        for idx, line in enumerate(lines):
            stripped = line.strip()

            if in_doc:
                pending_doc_lines.append(line)
                if "*/" in line:
                    in_doc = False
                continue

            if stripped.startswith("/**"):
                pending_doc_lines = [line]
                if "*/" not in stripped[3:]:
                    in_doc = True
                continue

            if stripped.startswith("/*"):
                if "*/" not in stripped[2:]:
                    in_doc = True
                    pending_doc_lines = []
                else:
                    pending_doc_lines = []
                continue

            if stripped.startswith("//") or not stripped:
                continue

            doc_md = format_javadoc("\n".join(pending_doc_lines)) if pending_doc_lines else ""

            if not in_annot_block and stripped.startswith("annotation") and "{" in stripped:
                in_annot_block = True
                annot_depth = stripped.count("{") - stripped.count("}")
                pending_doc_lines = []
                continue

            if in_annot_block:
                annot_depth += stripped.count("{") - stripped.count("}")
                am = ANNOT_DECL_RE.match(line)
                if am:
                    aname = am.group(1)
                    aparams = am.group(2).strip()
                    sig = f"#{aname}({aparams})"
                    col = line.find(aname)
                    self.annotations[aname] = SymbolEntry(aname, "annotation", sig, doc_md, self.path, idx, max(col, 0))
                    pending_doc_lines = []
                if annot_depth <= 0:
                    in_annot_block = False
                continue

            if not in_extern_block and stripped.startswith("extern ") and "{" in stripped:
                in_extern_block = True
                extern_depth = stripped.count("{") - stripped.count("}")
                pending_doc_lines = []
                continue

            if in_extern_block:
                extern_depth += stripped.count("{") - stripped.count("}")
                if extern_depth <= 0:
                    in_extern_block = False
                pending_doc_lines = []
                continue

            cm = CLASS_RE.match(line)
            if cm and self.class_name is None:
                self.class_name = cm.group(1)
                self.class_doc = doc_md
                self.class_line = idx
                pending_doc_lines = []
                continue

            mm = METHOD_RE.match(line)
            if mm and not stripped.startswith(("if ", "for ", "while ", "switch ", "return ")):
                ret_ty, mname, params = mm.group(1), mm.group(2), mm.group(3).strip()
                sig = f"{ret_ty} {mname}({params})"
                col = line.find(mname)
                self.members[mname] = SymbolEntry(mname, "method", sig, doc_md, self.path, idx, max(col, 0))
                pending_doc_lines = []
                continue

            km = CONST_RE.match(line)
            if km:
                cty, cname = km.group(1), km.group(2)
                sig = f"final {cty} {cname}"
                col = line.find(cname)
                self.members[cname] = SymbolEntry(cname, "constant", sig, doc_md, self.path, idx, max(col, 0))
                pending_doc_lines = []
                continue

            em = ENUM_RE.match(line)
            if em:
                ename = em.group(1)
                col = line.find(ename)
                self.members[ename] = SymbolEntry(ename, "enum", f"enum {ename}", doc_md, self.path, idx, max(col, 0))
                pending_doc_lines = []
                continue

            pending_doc_lines = []


class VexLspServer:
    def __init__(self) -> None:
        self.workspace_root: Path = DEFAULT_WORKSPACE
        self.vexc_path: Optional[Path] = self._find_vexc()
        self.open_docs: Dict[str, str] = {}
        self.index_cache: Dict[Path, VexFileIndex] = {}
        self.shutdown_requested = False

    def _find_vexc(self) -> Optional[Path]:
        for cand in DEFAULT_VEXC_CANDIDATES:
            if cand.is_file() and os.access(cand, os.X_OK):
                return cand
        return None

    def _read_message(self) -> Optional[dict]:
        headers: Dict[str, str] = {}
        while True:
            line_bytes = sys.stdin.buffer.readline()
            if not line_bytes:
                return None
            line = line_bytes.decode("ascii", errors="replace").strip()
            if not line:
                break
            if ":" in line:
                k, v = line.split(":", 1)
                headers[k.strip().lower()] = v.strip()
        length = int(headers.get("content-length", "0"))
        if length <= 0:
            return None
        body = sys.stdin.buffer.read(length)
        if not body:
            return None
        return json.loads(body.decode("utf-8"))

    def _send(self, payload: dict) -> None:
        raw = json.dumps(payload, separators=(",", ":")).encode("utf-8")
        header = f"Content-Length: {len(raw)}\r\n\r\n".encode("ascii")
        sys.stdout.buffer.write(header + raw)
        sys.stdout.buffer.flush()

    def _respond(self, msg_id, result) -> None:
        self._send({"jsonrpc": "2.0", "id": msg_id, "result": result})

    def _notify(self, method: str, params: dict) -> None:
        self._send({"jsonrpc": "2.0", "method": method, "params": params})

    def _get_index(self, path: Path) -> Optional[VexFileIndex]:
        uri = path_to_uri(path)
        if uri in self.open_docs:
            return VexFileIndex(path, self.open_docs[uri])
        if path.is_file():
            if path not in self.index_cache:
                try:
                    self.index_cache[path] = VexFileIndex(path, path.read_text(errors="replace"))
                except OSError:
                    return None
            return self.index_cache[path]
        return None

    def _resolve_import(self, fq_name: str, doc_path: Path) -> Optional[Path]:
        parts = fq_name.split(".")
        rel = Path(*parts).with_suffix(".vex")
        candidates = [
            self.workspace_root / rel,
            self.workspace_root / "core" / Path(*parts[1:]).with_suffix(".vex") if parts[0] == "core" else None,
            doc_path.parent / (parts[-1] + ".vex"),
        ]
        for c in candidates:
            if c is not None and c.is_file():
                return c.resolve()
        return None

    def _annotation_sources(self, idx: VexFileIndex) -> List[VexFileIndex]:
        out: List[VexFileIndex] = [idx]
        seen = {idx.path}
        for fq in idx.imports.values():
            p = self._resolve_import(fq, idx.path)
            if p and p not in seen:
                sub = self._get_index(p)
                if sub:
                    out.append(sub)
                    seen.add(p)
        default_annot = (self.workspace_root / "core" / "primitive" / "Annotation.vex").resolve()
        if default_annot not in seen and default_annot.is_file():
            sub = self._get_index(default_annot)
            if sub:
                out.append(sub)
        return out

    def _run_diagnostics(self, uri: str) -> None:
        path = uri_to_path(uri)
        if not path.is_file() or self.vexc_path is None:
            self._notify("textDocument/publishDiagnostics", {"uri": uri, "diagnostics": []})
            return

        cmd = [
            str(self.vexc_path),
            "check",
            "-L", str(self.workspace_root),
            "-L", str(path.parent),
            str(path),
        ]
        try:
            proc = subprocess.run(cmd, capture_output=True, text=True, timeout=8)
        except (OSError, subprocess.TimeoutExpired):
            self._notify("textDocument/publishDiagnostics", {"uri": uri, "diagnostics": []})
            return

        diags = []
        if proc.returncode != 0:
            doc_lines = self.open_docs.get(uri, path.read_text(errors="replace")).splitlines()
            for raw_line in proc.stderr.splitlines():
                m = DIAG_RE.match(raw_line)
                if m:
                    err_file, lno_s, col_s, msg = m.group(1), m.group(2), m.group(3), m.group(4)
                    if Path(err_file).resolve() != path:
                        continue
                    lno = max(int(lno_s) - 1, 0)
                    col = max(int(col_s) - 1, 0)
                    end_col = len(doc_lines[lno]) if lno < len(doc_lines) else col + 1
                    diags.append({
                        "range": {
                            "start": {"line": lno, "character": col},
                            "end": {"line": lno, "character": max(end_col, col + 1)},
                        },
                        "severity": 1,
                        "source": "vexc",
                        "message": msg,
                    })
                    continue
                m2 = DIAG_LINE_RE.match(raw_line)
                if m2:
                    err_file, lno_s, msg = m2.group(1), m2.group(2), m2.group(3)
                    if Path(err_file).resolve() != path:
                        continue
                    lno = max(int(lno_s) - 1, 0)
                    end_col = len(doc_lines[lno]) if lno < len(doc_lines) else 1
                    diags.append({
                        "range": {
                            "start": {"line": lno, "character": 0},
                            "end": {"line": lno, "character": max(end_col, 1)},
                        },
                        "severity": 1,
                        "source": "vexc",
                        "message": msg,
                    })

        self._notify("textDocument/publishDiagnostics", {"uri": uri, "diagnostics": diags})

    def _token_context_at(self, text: str, line_no: int, char_no: int) -> Tuple[str, str]:
        lines = text.splitlines()
        if line_no < 0 or line_no >= len(lines):
            return ("", "")
        line = lines[line_no]
        if char_no > len(line):
            char_no = len(line)

        imp_m = IMPORT_RE.match(line)
        if imp_m:
            return ("import", imp_m.group(1))

        start = char_no
        while start > 0 and (line[start - 1].isalnum() or line[start - 1] in "_.:#"):
            start -= 1
        end = char_no
        while end < len(line) and (line[end].isalnum() or line[end] in "_.:"):
            end += 1
        expr = line[start:end]
        if expr.startswith("#"):
            return ("annotation", expr[1:])
        if "::" in expr:
            cls_name, mem = expr.split("::", 1)
            return ("member", f"{cls_name}.{mem}")
        if "." in expr:
            cls_name, mem = expr.split(".", 1)
            return ("member", f"{cls_name}.{mem}")
        return ("ident", expr)

    def _handle_hover(self, params: dict) -> Optional[dict]:
        uri = params["textDocument"]["uri"]
        pos = params["position"]
        path = uri_to_path(uri)
        text = self.open_docs.get(uri)
        if text is None and path.is_file():
            text = path.read_text(errors="replace")
        if text is None:
            return None

        idx = VexFileIndex(path, text)
        kind, val = self._token_context_at(text, pos["line"], pos["character"])
        if not val:
            return None

        if kind == "annotation":
            if "." in val:
                cls_name, aname = val.split(".", 1)
                fq = idx.imports.get(cls_name)
                if fq:
                    p = self._resolve_import(fq, path)
                    cidx = self._get_index(p) if p else None
                    if cidx and aname in cidx.annotations:
                        e = cidx.annotations[aname]
                        md = f"```vex\n{e.sig}\n```\n\n{e.doc}" if e.doc else f"```vex\n{e.sig}\n```"
                        return {"contents": {"kind": "markdown", "value": md}}
            for src in self._annotation_sources(idx):
                if val in src.annotations:
                    e = src.annotations[val]
                    md = f"```vex\n{e.sig}\n```\n\n{e.doc}" if e.doc else f"```vex\n{e.sig}\n```"
                    return {"contents": {"kind": "markdown", "value": md}}
            return None

        if kind == "member":
            cls_name, mem = val.split(".", 1)
            target_idx = idx if cls_name == idx.class_name else None
            if target_idx is None and cls_name in idx.imports:
                p = self._resolve_import(idx.imports[cls_name], path)
                target_idx = self._get_index(p) if p else None
            if target_idx and mem in target_idx.members:
                e = target_idx.members[mem]
                md = f"```vex\n{e.sig}\n```\n\n{e.doc}" if e.doc else f"```vex\n{e.sig}\n```"
                return {"contents": {"kind": "markdown", "value": md}}
            return None

        if kind == "ident":
            if val == idx.class_name and idx.class_doc:
                return {"contents": {"kind": "markdown", "value": f"```vex\nclass {val}\n```\n\n{idx.class_doc}"}}
            if val in idx.imports:
                p = self._resolve_import(idx.imports[val], path)
                cidx = self._get_index(p) if p else None
                if cidx:
                    md = f"```vex\nclass {val}\n```\n\n{cidx.class_doc}" if cidx.class_doc else f"```vex\nclass {val}\n```"
                    return {"contents": {"kind": "markdown", "value": md}}
            if val in idx.members:
                e = idx.members[val]
                md = f"```vex\n{e.sig}\n```\n\n{e.doc}" if e.doc else f"```vex\n{e.sig}\n```"
                return {"contents": {"kind": "markdown", "value": md}}
        return None

    def _handle_definition(self, params: dict) -> Optional[dict]:
        uri = params["textDocument"]["uri"]
        pos = params["position"]
        path = uri_to_path(uri)
        text = self.open_docs.get(uri)
        if text is None and path.is_file():
            text = path.read_text(errors="replace")
        if text is None:
            return None

        idx = VexFileIndex(path, text)
        kind, val = self._token_context_at(text, pos["line"], pos["character"])
        if not val:
            return None

        if kind == "import":
            p = self._resolve_import(val, path)
            if p:
                return {
                    "uri": path_to_uri(p),
                    "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 0}},
                }
            return None

        if kind == "annotation":
            if "." in val:
                cls_name, aname = val.split(".", 1)
                fq = idx.imports.get(cls_name)
                p = self._resolve_import(fq, path) if fq else None
                cidx = self._get_index(p) if p else None
                if cidx and aname in cidx.annotations:
                    e = cidx.annotations[aname]
                    return {
                        "uri": path_to_uri(e.path),
                        "range": {"start": {"line": e.line, "character": e.col}, "end": {"line": e.line, "character": e.col + len(e.name)}},
                    }
            for src in self._annotation_sources(idx):
                if val in src.annotations:
                    e = src.annotations[val]
                    return {
                        "uri": path_to_uri(e.path),
                        "range": {"start": {"line": e.line, "character": e.col}, "end": {"line": e.line, "character": e.col + len(e.name)}},
                    }
            return None

        if kind == "member":
            cls_name, mem = val.split(".", 1)
            target_idx = idx if cls_name == idx.class_name else None
            if target_idx is None and cls_name in idx.imports:
                p = self._resolve_import(idx.imports[cls_name], path)
                target_idx = self._get_index(p) if p else None
            if target_idx and mem in target_idx.members:
                e = target_idx.members[mem]
                return {
                    "uri": path_to_uri(e.path),
                    "range": {"start": {"line": e.line, "character": e.col}, "end": {"line": e.line, "character": e.col + len(e.name)}},
                }
            return None

        if kind == "ident":
            if val in idx.imports:
                p = self._resolve_import(idx.imports[val], path)
                cidx = self._get_index(p) if p else None
                if p:
                    lno = cidx.class_line if cidx else 0
                    return {
                        "uri": path_to_uri(p),
                        "range": {"start": {"line": lno, "character": 0}, "end": {"line": lno, "character": 0}},
                    }
            if val in idx.members:
                e = idx.members[val]
                return {
                    "uri": path_to_uri(e.path),
                    "range": {"start": {"line": e.line, "character": e.col}, "end": {"line": e.line, "character": e.col + len(e.name)}},
                }
        return None

    def _handle_completion(self, params: dict) -> List[dict]:
        uri = params["textDocument"]["uri"]
        pos = params["position"]
        path = uri_to_path(uri)
        text = self.open_docs.get(uri)
        if text is None and path.is_file():
            text = path.read_text(errors="replace")
        if text is None:
            return []

        idx = VexFileIndex(path, text)
        lines = text.splitlines()
        line = lines[pos["line"]] if pos["line"] < len(lines) else ""
        prefix = line[: pos["character"]]

        items: List[dict] = []

        if re.search(r"#[A-Za-z0-9_]*$", prefix):
            for kw in ("package", "import", "primitive", "override", "sealed", "hotcode", "intrinsic", "final", "atomic", "readonly"):
                items.append({"label": kw, "kind": 14, "detail": f"#{kw} directive"})
            for src in self._annotation_sources(idx):
                for aname, e in src.annotations.items():
                    items.append({
                        "label": aname,
                        "kind": 15,
                        "detail": e.sig,
                        "documentation": {"kind": "markdown", "value": e.doc} if e.doc else "",
                    })
            return items

        mem_m = re.search(r"([A-Z][A-Za-z0-9_]*)(?:\.|::)[A-Za-z0-9_]*$", prefix)
        if mem_m:
            cls_name = mem_m.group(1)
            target_idx = idx if cls_name == idx.class_name else None
            if target_idx is None and cls_name in idx.imports:
                p = self._resolve_import(idx.imports[cls_name], path)
                target_idx = self._get_index(p) if p else None
            if target_idx:
                for mname, e in target_idx.members.items():
                    lsp_kind = 2 if e.kind == "method" else (13 if e.kind == "enum" else 21)
                    items.append({
                        "label": mname,
                        "kind": lsp_kind,
                        "detail": e.sig,
                        "documentation": {"kind": "markdown", "value": e.doc} if e.doc else "",
                    })
            return items

        for kw in KEYWORDS:
            items.append({"label": kw, "kind": 14})
        for ty in PRIMITIVE_TYPES:
            items.append({"label": ty, "kind": 25})
        for cls_name in idx.imports:
            items.append({"label": cls_name, "kind": 7, "detail": idx.imports[cls_name]})
        if idx.class_name:
            items.append({"label": idx.class_name, "kind": 7})
        return items

    def run(self) -> None:
        while True:
            msg = self._read_message()
            if msg is None:
                break
            method = msg.get("method")
            msg_id = msg.get("id")
            params = msg.get("params") or {}

            if method == "initialize":
                root_uri = params.get("rootUri")
                if root_uri:
                    cand = uri_to_path(root_uri)
                    if cand.is_dir():
                        self.workspace_root = cand
                elif params.get("rootPath"):
                    cand = Path(params["rootPath"]).resolve()
                    if cand.is_dir():
                        self.workspace_root = cand
                self.vexc_path = self._find_vexc()
                self._respond(msg_id, {
                    "capabilities": {
                        "textDocumentSync": {"openClose": True, "change": 1, "save": {"includeText": True}},
                        "hoverProvider": True,
                        "definitionProvider": True,
                        "completionProvider": {"triggerCharacters": [".", ":", "#"]},
                    },
                    "serverInfo": {"name": "vex-lsp", "version": "1.2.0"},
                })
            elif method == "initialized":
                pass
            elif method == "textDocument/didOpen":
                td = params["textDocument"]
                self.open_docs[td["uri"]] = td.get("text", "")
                self._run_diagnostics(td["uri"])
            elif method == "textDocument/didChange":
                td = params["textDocument"]
                changes = params.get("contentChanges") or []
                if changes:
                    self.open_docs[td["uri"]] = changes[-1].get("text", "")
            elif method == "textDocument/didSave":
                td = params["textDocument"]
                if "text" in params:
                    self.open_docs[td["uri"]] = params["text"]
                else:
                    p = uri_to_path(td["uri"])
                    if p.is_file():
                        self.open_docs[td["uri"]] = p.read_text(errors="replace")
                self._run_diagnostics(td["uri"])
            elif method == "textDocument/didClose":
                td = params["textDocument"]
                self.open_docs.pop(td["uri"], None)
            elif method == "textDocument/hover":
                self._respond(msg_id, self._handle_hover(params))
            elif method == "textDocument/definition":
                self._respond(msg_id, self._handle_definition(params))
            elif method == "textDocument/completion":
                self._respond(msg_id, self._handle_completion(params))
            elif method == "shutdown":
                self.shutdown_requested = True
                self._respond(msg_id, None)
            elif method == "exit":
                break
            elif msg_id is not None:
                self._respond(msg_id, None)


if __name__ == "__main__":
    VexLspServer().run()
