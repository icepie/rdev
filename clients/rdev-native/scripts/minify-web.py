#!/usr/bin/env python3
"""Zero-dependency lossless build-time minifier for Web/ assets (JS, CSS, HTML, JSON).

Preserves source files untouched; operates in-place on the staged bundle directory.
For JS, strips comments and redundant horizontal whitespace while preserving
newlines so Automatic Semicolon Insertion (ASI) semantics are never altered.
For CSS, strips comments and redundant whitespace strictly outside quoted strings,
preserving descendant-combinator whitespace before ':'.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

_SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if _SCRIPT_DIR not in sys.path:
    sys.path.insert(0, _SCRIPT_DIR)

from minify_web_assets import minify_css, minify_html as _minify_html

# Keywords after which a '/' starts a regex literal rather than division.
_REGEX_PREV_KEYWORDS = {
    "return", "case", "throw", "in", "of", "typeof", "void", "delete",
    "new", "else", "do", "yield", "await", "default",
}
_CONTROL_PAREN_KEYWORDS = {"if", "while", "for", "with"}
_REGEX_PREV_PUNCT = set("(=,[!&|?:;{}~+-*%^<>")


def _is_ident(ch: str) -> bool:
    return ch.isalnum() or ch in "_$"


def _needs_space_between(prev_tok_kind: str, prev_ch: str, next_ch: str) -> bool:
    if not prev_ch or not next_ch:
        return False
    # Never merge adjacent identifiers/numbers
    if _is_ident(prev_ch) and _is_ident(next_ch):
        return True
    # Keep space after flagless regex closing '/' before identifier/keyword (/x/ instanceof RegExp)
    if prev_tok_kind == "regex" and _is_ident(next_ch):
        return True
    # Keep space between integer literal digit and '.' (1 .toString())
    if prev_ch.isdigit() and next_ch == ".":
        return True
    # Never merge '+' + '+' -> '++', '-' + '-' -> '--', '/' + '/' -> '//', '/' + '*' -> '/*'
    if prev_ch == "+" and next_ch == "+":
        return True
    if prev_ch == "-" and next_ch == "-":
        return True
    if prev_ch == "/" and next_ch in ("/", "*"):
        return True
    return False


def minify_js(src: str) -> str:
    n = len(src)
    i = 0
    out = []
    # Track template literal nesting: stack of brace depths inside ${...}
    tpl_brace_stack = []
    # Track whether each open '(' belongs to an if/while/for/with condition
    paren_is_control = []
    # Track last non-whitespace token: (kind, text)
    # kind in {"start", "word", "punct", "incdec", "regex", "close_ctrl_paren", "close_paren", "str"}
    last_kind = "start"
    last_text = ""

    def emit_char(c: str, kind: str, text: str) -> None:
        nonlocal last_kind, last_text
        out.append(c)
        last_kind = kind
        last_text = text

    def emit_str(s: str, kind: str) -> None:
        nonlocal last_kind, last_text
        out.append(s)
        last_kind = kind
        last_text = s[-1] if s else ""

    while i < n:
        ch = src[i]
        nxt = src[i + 1] if i + 1 < n else ""

        # Horizontal whitespace outside strings/templates/regexes
        if ch in (" ", "\t", "\r"):
            j = i
            while j < n and src[j] in (" ", "\t", "\r"):
                j += 1
            # Peek next non-horizontal char
            if j < n and src[j] != "\n":
                # Skip if followed by a comment (comment handler will decide)
                if not (src[j] == "/" and j + 1 < n and src[j + 1] in ("/", "*")):
                    prev_ch = out[-1][-1] if out and out[-1] else ""
                    if prev_ch and prev_ch != "\n" and _needs_space_between(last_kind, prev_ch, src[j]):
                        out.append(" ")
            i = j
            continue

        # Newlines: collapse blank lines, keep single '\n' for ASI safety
        if ch == "\n":
            prev_ch = out[-1][-1] if out and out[-1] else ""
            if prev_ch and prev_ch != "\n":
                out.append("\n")
            i += 1
            continue

        # Inside template expression ${...}
        if tpl_brace_stack and ch == "{":
            tpl_brace_stack[-1] += 1
            emit_char(ch, "punct", "{")
            i += 1
            continue
        if tpl_brace_stack and ch == "}":
            tpl_brace_stack[-1] -= 1
            emit_char(ch, "punct", "}")
            i += 1
            if tpl_brace_stack[-1] == 0:
                tpl_brace_stack.pop()
                buf = []
                while i < n:
                    c = src[i]
                    buf.append(c)
                    i += 1
                    if c == "\\" and i < n:
                        buf.append(src[i])
                        i += 1
                    elif c == "`":
                        break
                    elif c == "$" and i < n and src[i] == "{":
                        buf.append("{")
                        i += 1
                        tpl_brace_stack.append(1)
                        break
                emit_str("".join(buf), "punct" if tpl_brace_stack else "str")
            continue

        # Single / double quoted string
        if ch in ("'", '"'):
            quote = ch
            buf = [ch]
            i += 1
            while i < n:
                c = src[i]
                buf.append(c)
                i += 1
                if c == "\\" and i < n:
                    buf.append(src[i])
                    i += 1
                elif c == quote:
                    break
            emit_str("".join(buf), "str")
            continue

        # Template literal
        if ch == "`":
            buf = [ch]
            i += 1
            while i < n:
                c = src[i]
                buf.append(c)
                i += 1
                if c == "\\" and i < n:
                    buf.append(src[i])
                    i += 1
                elif c == "`":
                    break
                elif c == "$" and i < n and src[i] == "{":
                    buf.append("{")
                    i += 1
                    tpl_brace_stack.append(1)
                    break
            emit_str("".join(buf), "punct" if tpl_brace_stack else "str")
            continue

        # Line comment
        if ch == "/" and nxt == "/":
            i += 2
            while i < n and src[i] != "\n":
                i += 1
            continue

        # Block comment
        if ch == "/" and nxt == "*":
            i += 2
            has_nl = False
            while i + 1 < n and not (src[i] == "*" and src[i + 1] == "/"):
                if src[i] == "\n":
                    has_nl = True
                i += 1
            i = min(n, i + 2)
            prev_ch = out[-1][-1] if out and out[-1] else ""
            if has_nl:
                if prev_ch and prev_ch != "\n":
                    out.append("\n")
            else:
                j = i
                while j < n and src[j] in (" ", "\t", "\r"):
                    j += 1
                if j < n and prev_ch and prev_ch != "\n" and _needs_space_between(last_kind, prev_ch, src[j]):
                    out.append(" ")
            continue

        # Regex literal check
        if ch == "/":
            is_regex = (
                last_kind == "start"
                or last_kind == "close_ctrl_paren"
                or (last_kind == "word" and last_text in _REGEX_PREV_KEYWORDS)
                or (last_kind == "punct" and last_text in _REGEX_PREV_PUNCT)
            )
            if is_regex:
                buf = [ch]
                i += 1
                in_class = False
                while i < n:
                    c = src[i]
                    buf.append(c)
                    i += 1
                    if c == "\\" and i < n:
                        buf.append(src[i])
                        i += 1
                    elif c == "[":
                        in_class = True
                    elif c == "]":
                        in_class = False
                    elif c == "/" and not in_class:
                        break
                    elif c == "\n":
                        break
                # Consume regex flags (e.g. gi)
                while i < n and src[i].isalpha():
                    buf.append(src[i])
                    i += 1
                emit_str("".join(buf), "regex")
                continue

        # Identifier / keyword / number
        if _is_ident(ch):
            j = i + 1
            while j < n and _is_ident(src[j]):
                j += 1
            tok = src[i:j]
            out.append(tok)
            last_kind = "prop" if (last_kind == "punct" and last_text == ".") else "word"
            last_text = tok
            i = j
            continue

        # '++' and '--' operators (distinguish from binary '+'/'-' so a++ / 2 is division, not regex)
        if (ch == "+" and nxt == "+") or (ch == "-" and nxt == "-"):
            out.append(ch + nxt)
            last_kind = "incdec"
            last_text = ch + nxt
            i += 2
            continue

        # Parentheses tracking for if/while/for/with (...) /regex/
        if ch == "(":
            is_ctrl = last_kind == "word" and last_text in _CONTROL_PAREN_KEYWORDS
            paren_is_control.append(is_ctrl)
            emit_char(ch, "punct", "(")
            i += 1
            continue
        if ch == ")":
            is_ctrl = paren_is_control.pop() if paren_is_control else False
            emit_char(ch, "close_ctrl_paren" if is_ctrl else "close_paren", ")")
            i += 1
            continue

        emit_char(ch, "punct", ch)
        i += 1

    res = "".join(out).strip("\n")
    return (res + "\n") if res else ""


def minify_html(src: str) -> str:
    return _minify_html(src, minify_js)


def _self_test() -> int:
    # CSS descendant combinator & quoted strings
    c1 = minify_css('#connection :is(#reconnect, #switchDirection) { content: "a  b /* keep */"; color: red; }\n')
    assert c1 == '#connection :is(#reconnect,#switchDirection){content:"a  b /* keep */";color:red}\n', f"CSS fail: {c1!r}"
    # CSS calc/min/max/clamp operator spacing
    c2 = minify_css(".box { width: calc(100% - 10px); height: clamp(12px, 2vw + 4px, max(24px, 10% + 2px)); }\n")
    assert "calc(100% - 10px)" in c2, f"CSS calc fail: {c2!r}"
    assert "2vw + 4px" in c2 and "10% + 2px" in c2, f"CSS clamp/max fail: {c2!r}"
    # CSS url(...) quoted, unquoted, after whitespace-separated ident, and trailing escaped space
    c3 = minify_css('.a { background: red url( https://example.com/a/*b*/c.png ); }\n.b { background: url("data:image/svg+xml;utf8,<svg a=\'1  2\'/>"); }\n.c { background: url(foo\\  ); }\n')
    assert "background:red url(https://example.com/a/*b*/c.png)" in c3, f"CSS unquoted url fail: {c3!r}"
    assert 'url("data:image/svg+xml;utf8,<svg a=\'1  2\'/>")' in c3, f"CSS quoted url fail: {c3!r}"
    assert "url(foo\\ )" in c3, f"CSS escaped-space url fail: {c3!r}"
    # JS URLs inside strings and template literals (never corrupted as // comments)
    j0 = minify_js('const u1 = "https://example.com/a//b"; const u2 = `https://${host}/x`; // strip me\n')
    assert '"https://example.com/a//b"' in j0, f"JS URL string fail: {j0!r}"
    assert "`https://${host}/x`" in j0 and "strip me" not in j0, f"JS URL template fail: {j0!r}"
    # JS nested template literals with braces, division, and regex
    j_tpl = minify_js("const t = `outer ${`inner ${ { a: 4 }.a / 2 } ${/a + b/.test('a + b')}`} end`;\n")
    assert "/a + b/" in j_tpl and "outer " in j_tpl and " end`" in j_tpl, f"JS nested template fail: {j_tpl!r}"
    # JS regex after if (...) and export default, vs division after member property .default
    j1 = minify_js("if (true) /a + b/.test('a + b');\nexport default /foo\\/bar/gi;\nconst x = obj.default / 2 + /a + b/.test('a   b');\n")
    assert "/a + b/" in j1 and "/foo\\/bar/gi" in j1 and "obj.default/2+/a + b/.test" in j1, f"JS regex fail: {j1!r}"
    # JS postfix ++ before division and array/call division
    j2 = minify_js("const r = a++ / 2 + arr[0] / 2 + fn() / 2; // 2\n")
    assert j2 == "const r=a++/2+arr[0]/2+fn()/2;\n", f"JS division fail: {j2!r}"
    # JS flagless regex followed by instanceof
    j3 = minify_js("const ok = /x/ instanceof RegExp;\n")
    assert "/x/ instanceof RegExp" in j3, f"JS regex-instanceof fail: {j3!r}"
    # JS number literal followed by .toString()
    j4 = minify_js("const s = 1 .toString();\n")
    assert "1 .toString()" in j4, f"JS num-dot fail: {j4!r}"
    # JS ASI newline preservation (including multiline block comments)
    j5 = minify_js("function f() {\n  return\n  42\n}\nconst a = 1/*\n*/const b = 2\n")
    assert "return\n42" in j5 and "const a=1\nconst b=2" in j5, f"JS ASI newline fail: {j5!r}"
    # HTML comment stripping + raw block preservation (matched closing tag & whitespace before '>')
    h1 = minify_html('<div><!-- comment -->\n  <TEXTAREA>  keep  \n  indent</TEXTAREA >\n  <script>const a = "</style>"; const b = "<!-- keep -->";</script>\n</div>\n')
    assert "<!-- comment -->" not in h1 and "<TEXTAREA>  keep  \n  indent</TEXTAREA >" in h1 and 'const a="</style>";const b="<!-- keep -->";' in h1, f"HTML fail: {h1!r}"
    print("minify-web.py self-test: PASS")
    return 0


def _extract_preload_target(tag: str) -> str | None:
    hm = re.search(r'\bhref\s*=\s*(?:"([^"]*)"|\'([^\']*)\'|([^\s"\'=<>`]+))', tag, re.I)
    if not hm:
        return None
    href = (hm.group(1) or hm.group(2) or hm.group(3) or "").strip()
    if not href or href.startswith("//") or "://" in href:
        return None
    path_part = href.split("?", 1)[0].split("#", 1)[0]
    norm = os.path.normpath(path_part.lstrip("/"))
    return None if norm in ("", ".") else norm.replace("\\", "/")


def _check_web_dir(web_dir: str) -> int:
    rc = _self_test()
    if rc != 0:
        return rc
    if not os.path.isdir(web_dir):
        print(f"Web directory not found: {web_dir}", file=sys.stderr)
        return 2
    node = shutil.which("node") or ""
    if not node:
        print("Warning: node not found; skipping JS syntax verification", file=sys.stderr)

    # 1. Verify pure-Python minifier on every JS/CSS/HTML/JSON file in web_dir
    with tempfile.TemporaryDirectory(prefix="tailremote-minify-check-") as td:
        pure_dir = os.path.join(td, "pure")
        shutil.copytree(web_dir, pure_dir)
        js_count = 0
        for root, _, files in os.walk(pure_dir):
            for name in sorted(files):
                path = os.path.join(root, name)
                ext = os.path.splitext(name)[1].lower()
                if ext not in (".js", ".css", ".html", ".json", ".webmanifest"):
                    continue
                orig = open(path, "r", encoding="utf-8").read()
                if ext == ".js":
                    mini = minify_js(orig)
                    js_count += 1
                elif ext == ".css":
                    mini = minify_css(orig)
                elif ext == ".html":
                    mini = minify_html(orig)
                else:
                    mini = json.dumps(json.loads(orig), separators=(",", ":"), ensure_ascii=False)
                open(path, "w", encoding="utf-8").write(mini)
                if ext == ".js" and node:
                    res = subprocess.run([node, "--check", path], capture_output=True, text=True)
                    if res.returncode != 0:
                        print(f"Pure-Python JS syntax check failed: {name}\n{res.stderr}", file=sys.stderr)
                        return 1
        # Verify style.css kept calc() spacing if present in original
        orig_css_path = os.path.join(web_dir, "style.css")
        css_path = os.path.join(pure_dir, "style.css")
        if os.path.isfile(orig_css_path) and os.path.isfile(css_path):
            orig_css = open(orig_css_path, "r", encoding="utf-8").read()
            css_mini = open(css_path, "r", encoding="utf-8").read()
            for m in re.finditer(r"calc\([^)]+\)", orig_css):
                expected = re.sub(r"\s+", " ", m.group(0)).replace("( ", "(").replace(" )", ")").replace(", ", ",")
                assert expected in css_mini, f"style.css lost calc() spacing: {expected!r}"

        # 2. Verify external i18n packs & hash match i18n.js
        rc = _check_i18n_packs(web_dir)
        if rc != 0:
            return rc

        # 3. Verify full pipeline (including esbuild bundling & i18n pack stripping)
        full_dir = os.path.join(td, "full")
        export_dir = os.path.join(td, "i18n-out")
        shutil.copytree(web_dir, full_dir)
        rc = _minify_dir(full_dir, export_i18n_dir=export_dir)
        if rc != 0:
            return rc
        if os.path.isdir(os.path.join(web_dir, "i18n")):
            assert not os.path.exists(os.path.join(full_dir, "i18n")), (
                "Staged web bundle must not retain external i18n/ directory"
            )
            for lang in EXTERNAL_I18N_LOCALES:
                assert os.path.isfile(os.path.join(export_dir, f"{lang}.json")), (
                    f"Missing exported i18n pack: {lang}.json"
                )
        full_index = os.path.join(full_dir, "index.html")
        if os.path.isfile(full_index):
            html_out = open(full_index, "r", encoding="utf-8").read()
            for m in re.finditer(r'<link\b[^>]*\brel\s*=\s*["\']?modulepreload["\']?[^>]*>', html_out, re.I):
                rel_target = _extract_preload_target(m.group(0))
                if rel_target:
                    assert os.path.isfile(os.path.join(full_dir, rel_target)), (
                        f"index.html has dangling modulepreload after bundle: {rel_target!r}"
                    )

    print(f"minify-web.py check ({web_dir}): PASS ({js_count} JS files verified)")
    return 0


def _find_esbuild() -> str:
    env_path = os.environ.get("ESBUILD_PATH", "").strip()
    if env_path:
        if not os.path.isfile(env_path):
            raise RuntimeError(f"ESBUILD_PATH does not exist: {env_path}")
        found = env_path
    else:
        found = next((p for c in ("esbuild", "/opt/homebrew/bin/esbuild", "/usr/local/bin/esbuild") if (p := shutil.which(c))), "")
    expected_ver = os.environ.get("ESBUILD_VERSION", "").strip()
    if expected_ver:
        if not found:
            raise RuntimeError(f"ESBUILD_VERSION={expected_ver} required, but esbuild was not found")
        res = subprocess.run([found, "--version"], capture_output=True, text=True)
        actual_ver = res.stdout.strip()
        if res.returncode != 0 or actual_ver != expected_ver:
            raise RuntimeError(f"esbuild version mismatch: expected {expected_ver!r}, got {actual_ver!r} ({found})")
    return found


def _esbuild_minify(esbuild: str, path: str, ext: str) -> bytes | None:
    cmd = [esbuild, path, "--minify", "--charset=utf8"]
    if ext == ".js":
        cmd.append("--target=es2022")
    res = subprocess.run(cmd, capture_output=True)
    if res.returncode != 0 or not res.stdout:
        return None
    return res.stdout


def _esbuild_bundle_app(esbuild: str, app_js: str) -> bytes | None:
    cmd = [
        esbuild,
        app_js,
        "--bundle",
        "--format=esm",
        "--minify",
        "--charset=utf8",
        "--target=es2022",
    ]
    res = subprocess.run(cmd, capture_output=True)
    if res.returncode != 0 or not res.stdout:
        return None
    return res.stdout


EXTERNAL_I18N_LOCALES = ("zh-Hans", "zh-Hant", "ja", "ko", "de", "fr", "es", "pt")


def _compute_i18n_packs(i18n_dir: str) -> tuple[str, dict[str, bytes]]:
    h = hashlib.sha256()
    packs: dict[str, bytes] = {}
    for lang in EXTERNAL_I18N_LOCALES:
        path = os.path.join(i18n_dir, f"{lang}.json")
        if not os.path.isfile(path):
            raise ValueError(f"Missing i18n locale pack: {path}")
        with open(path, "r", encoding="utf-8") as f:
            data = json.load(f)
        if not isinstance(data, dict) or not data:
            raise ValueError(f"Invalid i18n locale pack (expected non-empty object): {path}")
        for k, v in data.items():
            if not isinstance(k, str) or not isinstance(v, str):
                raise ValueError(f"Invalid i18n entry in {path}: {k!r}")
        canonical = json.dumps(data, sort_keys=True, separators=(",", ":"), ensure_ascii=False)
        h.update(lang.encode("utf-8"))
        h.update(b"\0")
        h.update(canonical.encode("utf-8"))
        h.update(b"\0")
        packs[lang] = canonical.encode("utf-8")
    return h.hexdigest()[:12], packs


def _export_i18n_packs(packs: dict[str, bytes], out_dir: str) -> None:
    os.makedirs(out_dir, exist_ok=True)
    for lang, payload in packs.items():
        with open(os.path.join(out_dir, f"{lang}.json"), "wb") as f:
            f.write(payload)


def _check_i18n_packs(web_dir: str) -> int:
    i18n_dir = os.path.join(web_dir, "i18n")
    i18n_js = os.path.join(web_dir, "i18n.js")
    if not os.path.isdir(i18n_dir):
        return 0
    try:
        expected_hash, _ = _compute_i18n_packs(i18n_dir)
    except (ValueError, json.JSONDecodeError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    if os.path.isfile(i18n_js):
        src = open(i18n_js, "r", encoding="utf-8").read()
        m = re.search(r"""export\s+const\s+I18N_VERSION\s*=\s*['"]([0-9a-f]+)['"]""", src)
        if not m:
            print(f"Error: I18N_VERSION constant not found in {i18n_js}", file=sys.stderr)
            return 1
        actual_hash = m.group(1)
        if actual_hash != expected_hash:
            print(
                f"Error: I18N_VERSION mismatch in {i18n_js}: found {actual_hash!r}, expected {expected_hash!r}",
                file=sys.stderr,
            )
            return 1
    return 0


def _minify_dir(web_dir: str, use_esbuild: bool = True, export_i18n_dir: str | None = None) -> int:
    node = shutil.which("node") or ""
    try:
        esbuild = _find_esbuild() if use_esbuild else ""
    except RuntimeError as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1

    i18n_dir = os.path.join(web_dir, "i18n")
    if os.path.isdir(i18n_dir):
        try:
            _, packs = _compute_i18n_packs(i18n_dir)
        except (ValueError, json.JSONDecodeError) as exc:
            print(f"Error: {exc}", file=sys.stderr)
            return 1
        if export_i18n_dir:
            _export_i18n_packs(packs, export_i18n_dir)
        shutil.rmtree(i18n_dir)

    bundled_js = False
    removed_js: set[str] = set()
    app_js = os.path.join(web_dir, "app.js")
    if esbuild and os.path.isfile(app_js):
        bundle_bytes = _esbuild_bundle_app(esbuild, app_js)
        if bundle_bytes is not None:
            with open(app_js, "wb") as f:
                f.write(bundle_bytes)
            if node:
                res = subprocess.run([node, "--check", app_js], capture_output=True, text=True)
                if res.returncode != 0:
                    print(f"JS syntax check failed after bundle: {app_js}\n{res.stderr}", file=sys.stderr)
                    return 1
            for name in os.listdir(web_dir):
                if name.endswith(".js") and name != "app.js":
                    os.remove(os.path.join(web_dir, name))
                    removed_js.add(name)
            bundled_js = True

    for root, _, files in os.walk(web_dir):
        for name in sorted(files):
            path = os.path.join(root, name)
            ext = os.path.splitext(name)[1].lower()
            if ext not in (".js", ".css", ".html", ".json", ".webmanifest"):
                continue
            if bundled_js and ext == ".js":
                continue
            with open(path, "rb") as f:
                orig_bytes = f.read()

            mini_bytes: bytes | None = None
            if esbuild and ext in (".js", ".css"):
                mini_bytes = _esbuild_minify(esbuild, path, ext)

            if mini_bytes is None:
                orig = orig_bytes.decode("utf-8")
                if ext == ".js":
                    mini = minify_js(orig)
                elif ext == ".css":
                    mini = minify_css(orig)
                elif ext == ".html":
                    if removed_js:
                        def _drop_removed_preload(m: re.Match) -> str:
                            rel_target = _extract_preload_target(m.group(0))
                            if rel_target in removed_js:
                                return ""
                            return m.group(0)
                        orig = re.sub(
                            r'<link\b[^>]*\brel\s*=\s*["\']?modulepreload["\']?[^>]*>',
                            _drop_removed_preload,
                            orig,
                            flags=re.I,
                        )
                    mini = minify_html(orig)
                else:
                    mini = json.dumps(json.loads(orig), separators=(",", ":"), ensure_ascii=False)
                mini_bytes = mini.encode("utf-8")

            if len(mini_bytes) < len(orig_bytes):
                with open(path, "wb") as f:
                    f.write(mini_bytes)
            if ext == ".js" and node:
                res = subprocess.run([node, "--check", path], capture_output=True, text=True)
                if res.returncode != 0:
                    print(f"JS syntax check failed after minify: {path}\n{res.stderr}", file=sys.stderr)
                    return 1
    return 0


def main() -> int:
    default_web = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "web")
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        return _self_test()
    if len(sys.argv) in (2, 3) and sys.argv[1] == "--check":
        return _check_web_dir(sys.argv[2] if len(sys.argv) == 3 else default_web)
    if len(sys.argv) in (3, 4) and sys.argv[1] == "--export-i18n":
        out_dir = sys.argv[2]
        web_dir = sys.argv[3] if len(sys.argv) == 4 else default_web
        try:
            version, packs = _compute_i18n_packs(os.path.join(web_dir, "i18n"))
        except (ValueError, json.JSONDecodeError) as exc:
            print(f"Error: {exc}", file=sys.stderr)
            return 1
        _export_i18n_packs(packs, out_dir)
        print(f"Exported {len(packs)} i18n packs (v={version}) to {out_dir}")
        return 0
    args = [a for a in sys.argv[1:] if a != "--no-esbuild"]
    use_esbuild = "--no-esbuild" not in sys.argv[1:]
    if len(args) != 1 or args[0].startswith("-"):
        print(
            f"Usage: {sys.argv[0]} [--no-esbuild] <web-dir> | --self-test | --check [web-dir] | --export-i18n <out-dir> [web-dir]",
            file=sys.stderr,
        )
        return 2
    return _minify_dir(args[0], use_esbuild=use_esbuild)


if __name__ == "__main__":
    sys.exit(main())
