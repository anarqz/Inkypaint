#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
"""The translations of the two launchers (Qt and SwiftUI), one table for both.

Both launchers mark their text the same way, with the English text as the key:

  Qt QML     qsTr("Play")          QT_TR_NOOP("Play") for a table that QML shows through qsTr(value)
  Qt C++     tr("Play")            uiMessage("Play") for a status that stays open across locale changes
                                  QT_TR_NOOP("Play") for a table, QCoreApplication::translate("x", s) to show it
  SwiftUI    L("Play")             LN("Play") for a table that a view shows through L(value)

Arguments are %1 to %9 in both launchers. Each catalog is dist/launcher/i18n/<code>.json, an object from the English
text to its translation. The Qt launcher embeds them, and scripts/package-launcher.sh copies them into the Mac app.

  tools/launcher_i18n.py extract      lists the marked strings (a check that the scan finds what you marked)
  tools/launcher_i18n.py translate    translates the strings that a catalog does not have yet with DeepL, and
                                      removes the strings that no launcher marks any longer
  tools/launcher_i18n.py check        fails when a catalog does not have each marked string

The DeepL key is read from $DEEPL_AUTH_KEY, else from ~/.config/deepl/key. It never goes into the repository.
"""
import argparse
import ast
from collections import Counter
import html
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "dist" / "launcher" / "i18n"
SOURCES = [
    (ROOT / "src" / "launcher-qt", ("*.cpp", "*.h", "qml/*.qml")),
    (ROOT / "src" / "launcher" / "Sources", ("**/*.swift",)),
]

# Catalog code -> DeepL target languages to try, in order. English (US and UK) is the source text and has no
# catalog. A regional variant that DeepL does not have falls back to its base language.
CATALOGS = {
    "ja": ["JA"],
    "fr": ["FR"],
    "fr-CA": ["FR-CA", "FR"],
    "de": ["DE"],
    "it": ["IT"],
    "es": ["ES"],
    "es-419": ["ES-419", "ES"],
    "nl": ["NL"],
    "pt": ["PT-PT"],
    "pt-BR": ["PT-BR"],
    "ru": ["RU"],
    "ko": ["KO"],
    "zh-Hans": ["ZH-HANS", "ZH"],
    "zh-Hant": ["ZH-HANT"],
}

# Names that stay as they are in each language
KEEP = ["inkypaint", "Inkypaint", "LinkSol", "GRID0+", "GRID0", "Splatoon 3", "Splatoon", "Salmon Run", "Nintendo Switch Online",
        "Nintendo", "Switch", "Discord", "DeepL", "Vulkan", "MoltenVK", "KosmicKrisp", "Metal", "Mesa", "LunarG",
        "Homebrew", "Raiders", "Tailscale", "WireGuard", "Liquid Glass", "macOS", "Windows", "Linux", "GitHub",
        "Forgejo", "SDL", "LLVM", "BCAT", "NSP", "XCI", "NCA", "RomFS", "ExeFS", "prod.keys", "title.keys", "F11",
        "Alt+Enter", "Option-Return", "VSync", "FPS", "GPU", "CPU", "RAM", "VRAM", "Wi-Fi", "Ethernet", "Hz", "GB",
        "MB", "/register"]

LITERAL = r'"((?:[^"\\\n]|\\.)*)"'
MARK = re.compile(r'(?<![A-Za-z0-9_.])(qsTr|tr|uiMessage|QT_TR_NOOP|L|LN)\(\s*' + LITERAL)
ARG = re.compile(r"%[1-9]")
GLOB_SUFFIX = re.compile(r" \((\*(?:\.[a-z0-9]+)?(?: \*\.[a-z0-9]+)*)\)$")

# Labels in the Qt Quick file and color pickers. Qt does not ship translations
# for these controls in every launcher locale.
QT_PICKER_STRINGS = ("File name", "Filter", "Color", "Hex", "OK", "Reset")


def unescape(s):
    s = re.sub(r"\\u\{([0-9a-fA-F]+)\}", lambda m: chr(int(m.group(1), 16)), s)  # Swift
    s = re.sub(r"\\u([0-9a-fA-F]{4})", lambda m: chr(int(m.group(1), 16)), s)  # C++, QML
    return re.sub(r"\\(.)", lambda m: {"n": "\n", "t": "\t"}.get(m.group(1), m.group(1)), s)


def extract():
    strings = {}
    for base, globs in SOURCES:
        for g in globs:
            for path in sorted(base.glob(g)):
                text = path.read_text(encoding="utf-8")
                for m in MARK.finditer(text):
                    # Swift interpolation cannot be a key: the text changes at run time
                    if path.suffix == ".swift" and "\\(" in m.group(2):
                        line = text.count("\n", 0, m.start()) + 1
                        sys.exit(f"{path.relative_to(ROOT)}:{line}: interpolation in a marked string, use %1")
                    s = unescape(m.group(2))
                    if s.strip():
                        strings.setdefault(s, f"{path.relative_to(ROOT)}:{text.count(chr(10), 0, m.start()) + 1}")
    # The compiler emits these strings in its JSON progress protocol. The Qt
    # launcher translates the status, while Details keeps the original output.
    script = ROOT / "scripts" / "prepare_pc_title.py"
    for node in ast.walk(ast.parse(script.read_text(encoding="utf-8"))):
        if not (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute)
                and isinstance(node.func.value, ast.Name) and node.func.value.id == "rep"):
            continue
        index = {"stage": 3, "progress": 1}.get(node.func.attr)
        if index is not None and len(node.args) > index:
            value = node.args[index]
            if isinstance(value, ast.Constant) and isinstance(value.value, str) and value.value:
                strings.setdefault(value.value, f"{script.relative_to(ROOT)}:{value.lineno}")
    for label in QT_PICKER_STRINGS:
        strings.setdefault(label, "Qt Quick dialogs")
    return strings


def key():
    k = os.environ.get("DEEPL_AUTH_KEY", "").strip()
    if not k:
        p = Path.home() / ".config" / "deepl" / "key"
        if p.exists():
            k = p.read_text().strip()
    if not k:
        sys.exit("no DeepL key: set DEEPL_AUTH_KEY or write it to ~/.config/deepl/key")
    return k


def api(k, path, fields=None):
    host = "api-free.deepl.com" if k.endswith(":fx") else "api.deepl.com"
    data = urllib.parse.urlencode(fields, doseq=True).encode() if fields is not None else None
    req = urllib.request.Request(f"https://{host}/v2/{path}", data=data,
                                 headers={"Authorization": f"DeepL-Auth-Key {k}", "User-Agent": "launcher-i18n"})
    for attempt in range(5):
        try:
            with urllib.request.urlopen(req, timeout=60) as r:
                return json.load(r)
        except urllib.error.HTTPError as e:
            if e.code in (429, 500, 502, 503, 504) and attempt < 4:
                time.sleep(2 ** attempt)
                continue
            sys.exit(f"DeepL {path}: HTTP {e.code}: {e.read().decode(errors='replace')[:300]}")


KEEP_RE = re.compile("|".join(re.escape(w) for w in sorted(KEEP, key=len, reverse=True)))


def protect(s):
    """XML for DeepL: arguments and kept names in <x>, which DeepL does not translate"""
    out, pos = [], 0
    for m in re.finditer(ARG.pattern + "|" + GLOB_SUFFIX.pattern + "|" + KEEP_RE.pattern, s):
        if m.group(0)[0] not in "% " and (
                (m.start() > 0 and s[m.start() - 1].isalnum()) or (m.end() < len(s) and s[m.end()].isalnum())):
            continue  # part of a longer word
        out.append(html.escape(s[pos:m.start()], quote=False))
        out.append("<x>" + html.escape(m.group(0), quote=False) + "</x>")
        pos = m.end()
    out.append(html.escape(s[pos:], quote=False))
    return "".join(out).replace("\n", "<br/>")


def unprotect(s):
    s = re.sub(r"<br\s*/?>", "\n", s)
    s = re.sub(r"</?x>", "", s)
    return html.unescape(s)


def load(code):
    p = OUT / f"{code}.json"
    return json.loads(p.read_text(encoding="utf-8")) if p.exists() else {}


def save(code, table):
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"{code}.json").write_text(json.dumps(dict(sorted(table.items())), ensure_ascii=False, indent=1) + "\n",
                                      encoding="utf-8")


def translate(args):
    strings = extract()
    k = key()
    available = {l["language"].upper() for l in api(k, "languages?type=target")}
    for code, targets in CATALOGS.items():
        if args.only and code not in args.only:
            continue
        target = next((t for t in targets if t in available), None)
        if target is None:
            sys.exit(f"DeepL has none of {targets} for {code}")
        table = {s: t for s, t in load(code).items() if s in strings}
        todo = [s for s in strings if s not in table]
        for i in range(0, len(todo), 40):
            batch = todo[i:i + 40]
            r = api(k, "translate", {"text": [protect(s) for s in batch], "source_lang": "EN", "target_lang": target,
                                     "tag_handling": "xml", "ignore_tags": "x", "split_sentences": "nonewlines",
                                     "formality": "prefer_less", "preserve_formatting": "1",
                                     "context": "Interface text of a desktop launcher for a video game: buttons, "
                                                "settings labels, option values and short help."})
            for s, t in zip(batch, r["translations"]):
                t = unprotect(t["text"])
                if sorted(ARG.findall(t)) != sorted(ARG.findall(s)):
                    print(f"{code}: arguments changed, kept English: {s!r} -> {t!r}", file=sys.stderr)
                    continue
                pattern = GLOB_SUFFIX.search(s)
                if pattern and not t.endswith(pattern[0]):
                    print(f"{code}: file filter pattern changed, kept English: {s!r} -> {t!r}", file=sys.stderr)
                    continue
                table[s] = t
        save(code, table)
        print(f"{code} ({target}): {len(todo)} new, {len(table)}/{len(strings)}")


def check(_):
    strings = extract()
    bad = 0
    for code in CATALOGS:
        table = load(code)
        missing = [s for s in strings if not isinstance(table.get(s), str) or not table[s].strip()]
        if missing:
            bad = 1
            print(f"{code}: {len(missing)} strings have no translation, the first at {strings[missing[0]]}")
        wrong_args = [s for s in strings if isinstance(table.get(s), str) and table[s].strip()
                      and Counter(ARG.findall(s)) != Counter(ARG.findall(table[s]))]
        if wrong_args:
            bad = 1
            print(f"{code}: {len(wrong_args)} translations changed arguments, the first at {strings[wrong_args[0]]}")
        for source in strings:
            pattern = GLOB_SUFFIX.search(source)
            if pattern and isinstance(table.get(source), str) and not table[source].endswith(pattern[0]):
                bad = 1
                print(f"{code}: file filter pattern changed at {strings[source]}")
    sys.exit(bad)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = p.add_subparsers(dest="cmd", required=True)
    sub.add_parser("extract").set_defaults(fn=lambda a: [print(f"{w}\t{s!r}") for s, w in extract().items()])
    t = sub.add_parser("translate")
    t.add_argument("--only", nargs="*", help="catalog codes to translate (default: all)")
    t.set_defaults(fn=translate)
    sub.add_parser("check").set_defaults(fn=check)
    a = p.parse_args()
    a.fn(a)


if __name__ == "__main__":
    main()
