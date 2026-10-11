"""Validate Diffractor translations end to end.

This runs two phases:

  * **Phase 1 - app_text table integrity**: every ``DF_T_*`` / ``DF_P_*``
    id declared in ``src/app_text_ids.h`` must have a matching, unique,
    non-empty entry in ``df_text_english`` / ``df_text_names`` (or
    ``df_plural_english`` / ``df_plural_names``) in ``src/app_text_english.c``,
    with contiguous ids matching ``DF_TEXT_COUNT`` / ``DF_PLURAL_COUNT`` and no
    cross-table name collisions. A broken table is always fatal.
  * **Phase 2 - translation (.po) consistency**: read all of
    ``exe/languages/*.po`` and build a per-string view across every language so
    the translations can be reviewed for consistency. It is meant to give a
    human (or an agent) an easy way to spot:

  * untranslated / absent strings - an English source string that is empty or
    missing in one or more languages, even when no catalogue contains it;
  * placeholder mismatches - anonymous ``{}`` are substituted positionally, so
    the *count* must match the source exactly: dropping one shifts every later
    value and leaves the last one unfilled. Named tokens such as ``{count}`` or
    ``{first-name}`` are substituted by name, so only their presence is checked
    and repeating one is legitimate. (The *order* of anonymous ``{}`` cannot be
    validated - they are textually identical, so a translation that swaps two
    values is indistinguishable from a correct one. That stays a review
    question.)
  * accelerator mismatches - a ``&`` that begins a word in the English source is
    a mnemonic marker (``&OK``, ``As &JPEG``), which dialog buttons press
    on Alt+letter. A translation may move the marker to a different
    letter, but must keep exactly one, before the start of a word - inside one
    (``A&nnuler``) it is shown as text - and must not leave it dangling. A ``&``
    surrounded by spaces or inside a word is literal text (``Fitness &
    Workout``, ``R&B``) and translations may render it as the local "and".
  * quality mismatches in existing translations - objective, language-agnostic
    structural differences between a source string and its translation: leading
    or trailing whitespace (matters because several strings are concatenated in
    the UI), embedded newline count, a dropped trailing colon, or a dropped
    sentence-ending ``.``/``?``/``!`` (the last is skipped for CJK text, where
    omitting the period on labels is the normal convention);
    * extra plural-form tokens - Slavic languages (Czech, Polish, Russian,
        Ukrainian) declare additional forms at index 2 and above (``msgstr[2]``,
        ``msgstr[3]``). ``load_po`` parses them and the app selects them at runtime
        for the relevant counts, so the report only flags an extra form whose
        placeholder tokens are not present in the singular or plural source.

The English tables supply the runtime lookup keys. Catalogue-only keys such as
keyboard shortcuts are also checked across languages.

Usage (from the repo root, using the project virtual environment)::

    tools\\.venv\\Scripts\\python.exe tools\\check_translations.py

A full Markdown report grouped by source string is written to
``tmp/translation_report.md`` and a summary plus the list of problems is printed
to stdout. Pass ``--full`` to also dump every string to stdout. ``--usage``
adds a non-fatal production source audit, grouped by English lookup key.

Exit code: non-zero when phase 1 finds a registration error or phase 2 finds a
placeholder or accelerator mismatch, or a source key absent from all catalogues.
Other untranslated, quality and
extra plural-form issues are reported as warnings and only fail the run under
``--strict`` (many languages are intentionally incomplete).

The parser is intentionally self-contained (no third-party dependency) and
tolerant in the same way Diffractor's own ``load_po`` is - e.g. it accepts the
stray trailing semicolons present in some ``.po`` files.
"""

from __future__ import annotations

import argparse
import re
import sys
from collections import OrderedDict
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_LANG_DIR = REPO_ROOT / "exe" / "languages"
DEFAULT_REPORT = REPO_ROOT / "tmp" / "translation_report.md"

# Source files for the app_text table check (phase 1).
APP_TEXT_IDS_HEADER = REPO_ROOT / "src" / "app_text_ids.h"
APP_TEXT_ENGLISH = REPO_ROOT / "src" / "app_text_english.c"

# Runtime placeholders look like {count}, {first-name}, {total}, {} ...
TOKEN_RE = re.compile(r"\{[^{}]*\}")

# Mirrors df_language_name() in src/app_text.c.
LANGUAGE_NAMES = {
    "ar": "Arabic",
    "br": "Breton",
    "cs": "Czech",
    "da": "Danish",
    "de": "German",
    "el": "Greek",
    "en": "English",
    "es": "Spanish",
    "fi": "Finnish",
    "fr": "French",
    "he": "Hebrew",
    "hi": "Hindi",
    "hu": "Hungarian",
    "it": "Italian",
    "ja": "Japanese",
    "ko": "Korean",
    "lv": "Latvian",
    "nb": "Norwegian",
    "nl": "Dutch",
    "no": "Norwegian",
    "pl": "Polish",
    "pt": "Portuguese",
    "ro": "Romanian",
    "ru": "Russian",
    "sr": "Serbian",
    "sv": "Swedish",
    "tr": "Turkish",
    "uk": "Ukrainian",
    "zh": "Chinese",
}


def language_name(code: str) -> str:
    return LANGUAGE_NAMES.get(code, code)


def tokens(text: str) -> list[str]:
    """Return the sorted, de-duplicated set of {placeholder} tokens in text."""
    return sorted(set(TOKEN_RE.findall(text)))


def _split_tokens(text: str) -> tuple[int, list[str]]:
    """Split placeholders into the anonymous count and the named token list."""
    anonymous = 0
    named: list[str] = []
    for token in TOKEN_RE.findall(text):
        if token == "{}":
            anonymous += 1
        else:
            named.append(token)
    return anonymous, named


def placeholder_issues(src: str, got: str) -> list[str]:
    """Placeholder defects that break substitution at runtime.

    Anonymous ``{}`` are filled positionally, so the *count* must match exactly:
    a translation that drops one shifts every later value and leaves the last
    ``{}`` unfilled. Named tokens such as ``{count}`` are filled by name, so only
    their presence matters and repeating one is legitimate.

    The order of anonymous ``{}`` cannot be validated here - they are textually
    identical, so a translation that swaps two values is indistinguishable from
    a correct one. That remains a review question, not a check.
    """
    issues: list[str] = []

    src_anonymous, src_named = _split_tokens(src)
    got_anonymous, got_named = _split_tokens(got)

    if src_anonymous != got_anonymous:
        issues.append(
            f"placeholder count mismatch: {src_anonymous} x '{{}}' in source, {got_anonymous} in translation"
        )

    src_names, got_names = sorted(set(src_named)), sorted(set(got_named))
    if src_names != got_names:
        issues.append(f"placeholder token mismatch: src {src_names} != {got_names}")

    return issues


# A '&' that begins a word in the English source is a mnemonic marker
# (&OK, As &JPEG, &Don't Save): the dialog buttons created by create_button read
# it the same way (libdesktop's ui::parse_mnemonic), so Alt+letter activates them. A '&' that is surrounded by
# spaces or sits inside a word is literal text (Fitness & Workout, R&B) and a
# translation may legitimately render it as the local word for "and".
MNEMONIC_RE = re.compile(r"(?:^|(?<=\s))&(?=\w)")


def _word_character(c: str) -> bool:
    # As ui::parse_mnemonic reads a word, every character beyond ASCII is part of one.
    return not c.isascii() or c.isalnum() or c == "_"


def _marks_word_start(text: str, at: int) -> bool:
    """Whether the ``&`` at ``at`` marks a letter by libdesktop's word_start rule, which Diffractor's labels use."""
    before_word = at == 0 or not _word_character(text[at - 1])
    return before_word and at + 1 < len(text) and _word_character(text[at + 1])


def accelerator_issues(src: str, got: str) -> list[str]:
    """Mnemonic ``&`` markers dropped, duplicated, left dangling or put inside a word.

    Only checked when the English source carries a mnemonic. A translation may
    move the marker to a different letter - that is the translator's job - but it
    must keep exactly one, and it must sit before the first character of a word:
    one inside a word (``A&nnuler``) marks nothing and is shown as text.

    Not checked: whether two commands in the same menu claim the same letter.
    That needs the menu grouping, which is not visible in a .po file.
    """
    issues: list[str] = []

    expected = len(MNEMONIC_RE.findall(src))
    if expected == 0:
        return issues

    found = got.count("&")
    if found != expected:
        issues.append(f"accelerator mismatch: {expected} mnemonic '&' in source, {found} in translation")
    elif re.search(r"&(\s|$)", got):
        issues.append("accelerator marker '&' does not precede a character")
    elif not all(_marks_word_start(got, i) for i, c in enumerate(got) if c == "&"):
        issues.append("accelerator marker '&' is not at the start of a word, so it is shown as text")

    return issues


# Phrase-terminating punctuation, ASCII plus the full-width / CJK forms used by
# Japanese so the check does not flag legitimate Japanese punctuation.
_TERMINAL_MAP = {
    "。": ".", "．": ".", "：": ":", "？": "?", "！": "!", "…": "…", "‥": "…",
    ".": ".", ":": ":", "?": "?", "!": "!",
}


def _terminal(text: str) -> str:
    """Return the normalised trailing terminal punctuation of text, or ''."""
    text = text.rstrip()
    if not text:
        return ""
    return _TERMINAL_MAP.get(text[-1], "")


def _has_cjk(text: str) -> bool:
    """True if text contains Japanese/Chinese script.

    Japanese UI text conventionally omits the sentence-ending period on short
    labels and tooltips, so the dropped-period check is skipped for CJK to avoid
    flagging that deliberate, consistent style.
    """
    return any(
        "\u3040" <= ch <= "\u30ff"  # hiragana + katakana
        or "\u3400" <= ch <= "\u9fff"  # CJK ideographs
        or "\uff66" <= ch <= "\uff9f"  # half-width katakana
        for ch in text
    )


def quality_issues(src: str, got: str) -> list[str]:
    """Objective source-vs-translation mismatches in an existing translation.

    These are structural (not fluency) checks that are safe to flag without
    knowing the language: leading/trailing whitespace, embedded newline count,
    and presence of trailing terminal punctuation (``.``/``:``/``?``/``!``,
    CJK-aware). They catch dropped colons, broken concatenation spacing and
    truncated sentences.
    """
    issues: list[str] = []
    if not got.strip():
        return issues  # empty is reported separately as "untranslated"

    if src.startswith((" ", "\t")) != got.startswith((" ", "\t")):
        issues.append("leading-space mismatch")
    src_space = src.endswith((" ", "\t"))
    got_space = got.endswith((" ", "\t"))
    # CJK text conventionally omits ASCII separator spaces, so a CJK translation
    # dropping the source's trailing separator space is a deliberate, correct
    # typographic choice - not a defect. A translation that ADDS an unexpected
    # trailing space is still flagged.
    if src_space != got_space and not (src_space and not got_space and _has_cjk(got)):
        issues.append("trailing-space mismatch")
    if src.count("\n") != got.count("\n"):
        issues.append(f"newline mismatch (src {src.count(chr(10))} / got {got.count(chr(10))})")

    s_term, g_term = _terminal(src), _terminal(got)
    # A trailing colon is a structural label marker - flag if either side has it
    # but the other does not. Sentence enders (. ? !) are only flagged when the
    # source has one but a non-CJK translation dropped all terminal punctuation.
    if (s_term == ":") != (g_term == ":"):
        issues.append(f"colon mismatch (src {s_term!r} / got {g_term!r})")
    elif s_term in (".", "?", "!") and g_term == "" and not _has_cjk(got):
        issues.append(f"end-punctuation dropped (src {s_term!r})")

    return issues


def display(text: str) -> str:
    """Collapse a translation onto a single readable line for the report."""
    return text.replace("\r\n", "\n").replace("\n", "\\n").strip()


_UNESCAPE_MAP = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\"}


def un_escape(line: str) -> str:
    """Extract and un-escape the quoted value from a .po line.

    Mirrors ``un_escape_into`` in src/app_text.c: take the text between the first
    and last double quote, then resolve ``\\n``, ``\\t``, ``\\r``, ``\\"`` and
    ``\\\\`` in one pass. This is deliberately lenient about anything outside
    the quotes (e.g. a stray trailing ``;``).
    """
    start = line.find('"')
    end = line.rfind('"')
    if start == -1 or end == -1 or start >= end:
        return ""
    body = line[start + 1:end]
    out: list[str] = []
    i = 0
    while i < len(body):
        ch = body[i]
        if ch == "\\" and i + 1 < len(body) and body[i + 1] in _UNESCAPE_MAP:
            out.append(_UNESCAPE_MAP[body[i + 1]])
            i += 2
        else:
            out.append(ch)
            i += 1
    return "".join(out)


def _new_entry() -> dict:
    return {"id": "", "id_plural": "", "str": "", "str_plural": "", "str_extra": ""}


def _is_empty(entry: dict) -> bool:
    return not any(entry.values())


def parse_po(path: Path) -> list[dict]:
    """Parse a .po file into raw entries, mirroring Diffractor's load_po state
    machine but keeping forms at index 2 and above in ``str_extra`` so the
    report can distinguish them from the two forms Diffractor loads.
    """
    entries: list[dict] = []
    entry = _new_entry()
    state = None

    with open(path, encoding="utf-8") as handle:
        for raw in handle:
            line = raw.rstrip(" \t\r\n")
            if not line or line[0] == "#":
                continue

            if line.startswith("msgstr[1]"):
                state = "str_plural"
            elif line.startswith("msgstr[0]"):
                state = "str"
            elif line.startswith("msgstr["):
                state = "str_extra"
            elif line.startswith("msgid_plural"):
                state = "id_plural"
            elif line.startswith("msgstr"):
                state = "str"
            elif line.startswith("msgid"):
                state = "id"
            # otherwise this is a continuation line ("...") and keeps the state

            if state == "id" and not _is_empty(entry) and line[0] != '"':
                entries.append(entry)
                entry = _new_entry()

            value = un_escape(line)
            if state is not None:
                entry[state] += value

    if not _is_empty(entry):
        entries.append(entry)

    return entries


def load_po_file(path: Path) -> "OrderedDict[str, dict]":
    """Parse one .po file into an ordered map: msgid -> entry data.

    ``msgstr`` is the singular (``msgstr`` or ``msgstr[0]``), ``msgstr_plural``
    is ``msgstr[1]``, and ``msgstr_extra`` holds the higher indexes (the extra
    Slavic forms), which are selected at runtime for the relevant counts.
    """
    out: "OrderedDict[str, dict]" = OrderedDict()
    for entry in parse_po(path):
        if entry["id"] == "":
            continue  # skip the header entry
        out[entry["id"]] = {
            "singular": entry["id"],
            "plural": entry["id_plural"],
            "msgstr": entry["str"],
            "msgstr_plural": entry["str_plural"],
            "msgstr_extra": entry["str_extra"],
        }
    return out


def analyse(languages: "OrderedDict[str, OrderedDict]"):
    """Build the reference source set and find per-string problems.

    Returns a tuple ``(source, problems)`` where ``source`` maps each msgid to
    its English singular/plural text and ``problems`` is a list of
    ``(msgid, {lang_code: [issue, ...]})`` for every string with at least one
    issue in at least one language.
    """
    source: "OrderedDict[str, dict]" = OrderedDict()
    english = APP_TEXT_ENGLISH.read_text(encoding="utf-8")
    for text in _parse_c_array(english, "df_text_english", is_plural=False)[1:]:
        source[text] = {"singular": text, "plural": ""}
    for one, other in _parse_c_array(english, "df_plural_english", is_plural=True)[1:]:
        source[one] = {"singular": one, "plural": other}
    for entries in languages.values():
        for msgid, data in entries.items():
            if msgid not in source:
                source[msgid] = {"singular": data["singular"], "plural": data["plural"]}

    problems = []

    for msgid, src in source.items():
        src_singular_tokens = tokens(src["singular"])
        src_plural_tokens = tokens(src["plural"]) if src["plural"] else []
        row_issues: "OrderedDict[str, list[str]]" = OrderedDict()

        for code, entries in languages.items():
            data = entries.get(msgid)
            issues: list[str] = []

            if data is None:
                issues.append("absent")
            else:
                if data["plural"] != src["plural"]:
                    issues.append("plural source mismatch")
                if not data["msgstr"].strip():
                    issues.append("untranslated")
                else:
                    issues.extend(placeholder_issues(src["singular"], data["msgstr"]))
                    issues.extend(accelerator_issues(src["singular"], data["msgstr"]))
                    issues.extend(quality_issues(src["singular"], data["msgstr"]))

                if src["plural"]:
                    if not data["msgstr_plural"].strip():
                        issues.append("plural untranslated")
                    else:
                        issues.extend(
                            f"plural {i}" for i in placeholder_issues(src["plural"], data["msgstr_plural"])
                        )
                        issues.extend(
                            f"plural {i}" for i in accelerator_issues(src["plural"], data["msgstr_plural"])
                        )
                        issues.extend(
                            f"plural {i}" for i in quality_issues(src["plural"], data["msgstr_plural"])
                        )

                if data["msgstr_extra"].strip():
                    # Extra Slavic plural forms (msgstr[2..]) are used at runtime.
                    # They legitimately draw tokens from the singular or plural
                    # source; only an unexpected token is a real defect.
                    got_extra = tokens(data["msgstr_extra"])
                    allowed = set(src_singular_tokens) | set(src_plural_tokens)
                    unexpected = sorted({t for t in got_extra if t not in allowed})
                    if unexpected:
                        issues.append(
                            f"extra plural token mismatch: {unexpected} not in {sorted(allowed)}"
                        )

            if issues:
                row_issues[code] = issues

        if row_issues:
            problems.append((msgid, row_issues))

    return source, problems


def compute_stats(languages, source, problems):
    """Per-language coverage and issue counts keyed by language code."""
    problem_map = {msgid: ri for msgid, ri in problems}
    stats: "OrderedDict[str, dict]" = OrderedDict()

    for code, entries in languages.items():
        total = len(source)
        translated = sum(
            1 for m, src in source.items()
            if m in entries and entries[m]["msgstr"].strip()
            and entries[m]["plural"] == src["plural"]
            and (not src["plural"] or entries[m]["msgstr_plural"].strip())
        )
        token_issues = sum(
            1
            for ri in problem_map.values()
            if code in ri and any("placeholder" in issue for issue in ri[code])
        )
        accelerator = sum(
            1
            for ri in problem_map.values()
            if code in ri and any("accelerator" in issue for issue in ri[code])
        )
        extra_issues = sum(
            1
            for ri in problem_map.values()
            if code in ri and any("extra plural" in issue for issue in ri[code])
        )
        quality = sum(
            1
            for ri in problem_map.values()
            if code in ri and any(
                ("space" in issue or "newline" in issue or "punctuation" in issue
                 or "colon" in issue)
                for issue in ri[code]
            )
        )
        stats[code] = {
            "total": total,
            "translated": translated,
            "missing": total - translated,
            "token_issues": token_issues,
            "accelerator": accelerator,
            "quality": quality,
            "extra_plurals": extra_issues,
        }

    return stats


def format_string_block(msgid, source, languages, row_issues=None):
    """Render one source string with every language's translation."""
    src = source[msgid]
    lines = [f"- **en**: `{display(src['singular'])}`"]
    if src["plural"]:
        lines.append(f"    - en *(plural)*: `{display(src['plural'])}`")

    for code, entries in languages.items():
        data = entries.get(msgid)
        if data is None:
            lines.append(f"    - **{code}**: _(absent)_")
            continue

        value = display(data["msgstr"]) if data["msgstr"].strip() else "_(untranslated)_"
        lines.append(f"    - **{code}**: {value}")
        if src["plural"]:
            plural_value = (
                display(data["msgstr_plural"]) if data["msgstr_plural"].strip() else "_(untranslated)_"
            )
            lines.append(f"        - plural: {plural_value}")

        if row_issues and code in row_issues:
            lines.append(f"        - :warning: {'; '.join(row_issues[code])}")

    return "\n".join(lines)


def translation_usage(source):
    """Find lexical evidence, not runtime reachability. One ID can keep a shared msgid live."""
    root = APP_TEXT_IDS_HEADER.parent
    english = APP_TEXT_ENGLISH.read_text(encoding="utf-8")
    symbols = {}
    for prefix, table, plural in (("DF_T_", "text", False), ("DF_P_", "plural", True)):
        names = _parse_c_array(english, f"df_{table}_names", False)
        values = _parse_c_array(english, f"df_{table}_english", plural)
        for name, value in zip(names[1:], values[1:]):
            symbols.setdefault(value[0] if plural else value, []).append(prefix + name.upper())

    # Match quoted strings before looking for IDs so even URLs and // contexts
    # inside them cannot turn the rest of a source line into a comment.
    token = re.compile(r'''//[^\n]*|/\*.*?\*/|'(?:\\.|[^'\\])*'|"(?:\\.|[^"\\])*"|\bDF_[TP]_\w+\b''', re.S)
    refs, literals, runtime = {}, {}, {}
    for path in sorted(root.rglob("*.[ch]")):
        if path in (APP_TEXT_IDS_HEADER, APP_TEXT_ENGLISH) or path.name == "app_validate_po.c":
            continue
        text = path.read_text(encoding="utf-8")
        location = str(path.relative_to(root))
        for match in token.finditer(text):
            word = match.group()
            if word.startswith("DF_"):
                refs.setdefault(word, location)
            elif word.startswith('"'):
                literals.setdefault(un_escape(word), location)

        if path.name == "app_text.c":
            # df_text_load_lang pulls libdesktop's words and UI messages by English key.
            for field in re.findall(r"&next->words\.(\w+)", text):
                key = field.split("_")[-1]
                if field.startswith("month_") and not field.startswith("month_short_"):
                    key = key.capitalize()
                runtime[key] = field
            for field, key in re.findall(r'\.(keyboard_\w+|menu_\w+)\s*=\s*DD_STR\("([^"]+)"\)', text):
                if f"&next->messages.{field}" in text:
                    runtime[key] = field
        if path.name == "files.c":
            for group in re.findall(r"const df_file_group df_file_group_\w+\s*=\s*\{(.*?)\};", text, re.S):
                for key in re.findall(r'DD_STR\("([^"]*)"\)', group)[:2]:
                    runtime[key] = "df_file_group_display_name"
        if path.name == "app_settings.c":
            # The sidebar translates saved favourite titles by value, not by ID.
            titles = dict(re.findall(r'const dd_string (\w+) = DD_STR\("([^"]+)"\)', text))
            for key, name in re.findall(r'push_default_favorite\(&settings\.favorite_searches,\s*'
                                        r'(?:df_cs\("([^"]+)"\)|(\w+)),', text):
                if key or name in titles:
                    runtime[key or titles[name]] = "app_sidebar.c: df_translate_text(fav->title)"

    groups = {"No reference found": {}, "Literal only": {}, "Runtime keys": {}, "Referenced by ID": {}}
    for key, entry in source.items():
        ids = symbols.get(key, [])
        used = [f"{sym} in {refs[sym]}" for sym in ids if sym in refs]
        literal = literals.get(key) or (entry["plural"] and literals.get(entry["plural"]))
        if used:
            groups["Referenced by ID"][key] = ", ".join(used)
        elif key in runtime:
            groups["Runtime keys"][key] = runtime[key]
        elif literal:
            groups["Literal only"][key] = f"{', '.join(ids) or 'catalogue only'}; literal in {literal}"
        else:
            groups["No reference found"][key] = ", ".join(ids) or "catalogue only"
    return groups


def write_report(report_path, languages, source, stats, problems, usage=None):
    lines: list[str] = []
    lines.append("# Diffractor translation consistency report")
    lines.append("")
    lines.append(f"Languages: {', '.join(f'{c} ({language_name(c)})' for c in languages)}")
    lines.append(f"Source strings (English tables and catalogues): **{len(source)}**")
    lines.append("")

    # Notes for reviewers
    lines.append("## Notes for reviewers")
    lines.append("")
    lines.append(
        "- **`//` disambiguation operator**: a msgid may contain a `//` marker, "
        "for example `Country//genre`. Everything **before** `//` is the text "
        "shown to the user (`Country`); everything **after** `//` is "
        "disambiguation context for translators (`genre`) and is **stripped at "
        "runtime** by `df_tt_prep` in `src/app_text.c`. This lets two identical "
        "display strings (e.g. the *Country* location field vs. the *Country* "
        "music genre) exist as distinct msgids with separate translations. When "
        "translating, translate only the part before `//` and keep the `//...` "
        "suffix unchanged in the msgid."
    )
    lines.append(
        "- **Plural forms**: `msgstr[0]` is the singular, `msgstr[1]` the general "
        "plural, and `msgstr[2]`/`msgstr[3]` the extra Slavic forms (Czech, "
        "Polish, Russian, Ukrainian). The extra forms are selected at runtime "
        "for the relevant counts; other languages use only `msgstr[0]`/`msgstr[1]`."
    )
    lines.append(
        "- **What the checks cannot see**: the *order* of anonymous `{}` "
        "placeholders is not verifiable - they are textually identical, so a "
        "translation that renders a date where the count belongs looks correct "
        "to the tool. Likewise, two commands in the same menu claiming the same "
        "`&` mnemonic letter needs the menu grouping, which a `.po` file does "
        "not carry. Both remain review questions."
    )
    lines.append("")

    # Summary table
    lines.append("## Coverage summary")
    lines.append("")
    lines.append("| Code | Language | Source | Translated | Missing | Placeholders | Accelerators | Quality | Extra plurals |")
    lines.append("|------|----------|-------:|-----------:|--------:|-------------:|-------------:|--------:|----------:|")
    for code, s in stats.items():
        lines.append(
            f"| {code} | {language_name(code)} | {s['total']} | {s['translated']} "
            f"| {s['missing']} | {s['token_issues']} | {s['accelerator']} | {s['quality']} | {s['extra_plurals']} |"
        )
    lines.append("")

    # Problems
    lines.append(f"## Problems ({len(problems)} strings)")
    lines.append("")
    if not problems:
        lines.append("No missing translations, placeholder or accelerator mismatches or extra plural forms found.")
    else:
        lines.append(
            "Each entry below has a missing translation, a placeholder "
            "mismatch, an accelerator (`&`) mismatch, a structural quality "
            "mismatch (whitespace / newline / punctuation) or an extra plural "
            "form in at least one language."
        )
        lines.append("")
        for msgid, row_issues in problems:
            lines.append(format_string_block(msgid, source, languages, row_issues))
            lines.append("")
    lines.append("")

    if usage:
        lines.extend(["## Production source usage", "",
                      "Static review only. A literal may be data rather than a translation lookup. "
                      "Computed keys can have no visible reference. Do not delete on this evidence alone.", ""])
        for category, entries in usage.items():
            lines.extend([f"### {category} ({len(entries)})", ""])
            lines.extend(f"- `{evidence}`: {display(key)}" for key, evidence in entries.items())
            lines.append("")

    # Full dump
    lines.append("## All strings")
    lines.append("")
    for msgid in source:
        lines.append(format_string_block(msgid, source, languages))
        lines.append("")

    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text("\n".join(lines), encoding="utf-8")


def print_summary(languages, source, stats, problems, report_path):
    print(f"Parsed {len(languages)} languages from {DEFAULT_LANG_DIR}")
    print(f"Source strings (English tables and catalogues): {len(source)}")
    print()
    header = (
        f"{'Code':<5} {'Language':<12} {'Source':>7} {'Translated':>11} "
        f"{'Missing':>8} {'Holders':>8} {'Accel':>6} {'Quality':>8} {'Extra':>10}"
    )
    print(header)
    print("-" * len(header))
    for code, s in stats.items():
        print(
            f"{code:<5} {language_name(code):<12} {s['total']:>7} {s['translated']:>11} "
            f"{s['missing']:>8} {s['token_issues']:>8} {s['accelerator']:>6} "
            f"{s['quality']:>8} {s['extra_plurals']:>10}"
        )
    print()
    print(f"Strings with at least one problem: {len(problems)}")
    print(f"Full report written to: {report_path}")


def print_full(languages, source):
    for msgid in source:
        print(format_string_block(msgid, source, languages))
        print()


# ---------------------------------------------------------------------------
# Phase 1: app_text table integrity
#
# Verify that every ``DF_T_*`` / ``DF_P_*`` id in src/app_text_ids.h has a
# matching, unique, non-empty entry in src/app_text_english.c. A broken table
# is a hard build/runtime bug, so these are always fatal.
# ---------------------------------------------------------------------------


def _parse_enum(ids_source: str, enum_name: str, empty_sym: str, prefix: str, count_name: str) -> tuple[list[tuple[str, int]], int]:
    enum_match = re.search(rf"typedef\s+enum\s+{re.escape(enum_name)}\s*\{{(?P<body>.*?)\}}\s*{re.escape(enum_name)}\s*;", ids_source, re.DOTALL)
    if enum_match is None:
        raise ValueError(f"Could not find enum {enum_name} in {APP_TEXT_IDS_HEADER}")

    count_match = re.search(rf"{re.escape(count_name)}\s*=\s*(\d+)", ids_source)
    if count_match is None:
        raise ValueError(f"Could not find {count_name} in {APP_TEXT_IDS_HEADER}")
    declared_count = int(count_match.group(1))

    entries: list[tuple[str, int]] = []
    for raw_line in enum_match.group("body").splitlines():
        line = re.sub(r"/\*.*?\*/", "", raw_line).split("//", 1)[0].strip().rstrip(",")
        if not line:
            continue
        m = re.fullmatch(r"([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(\d+)", line)
        if m is None:
            raise ValueError(f"Unexpected entry in {enum_name}: {raw_line.strip()}")
        sym, val = m.group(1), int(m.group(2))
        if val == 0:
            if sym != empty_sym:
                raise ValueError(f"Index 0 in {enum_name} must be {empty_sym}, got {sym}")
        elif not sym.startswith(prefix):
            raise ValueError(f"Unexpected symbol {sym} in {enum_name} (expected {prefix}*)")
        entries.append((sym, val))

    return entries, declared_count


def _parse_c_array(eng_source: str, array_name: str, is_plural: bool) -> list[str | tuple[str, str]]:
    match = re.search(rf"{re.escape(array_name)}\s*\[[^\]]+\]\s*=\s*\{{(?P<body>.*?)^\s*\}}\s*;", eng_source, re.MULTILINE | re.DOTALL)
    if match is None:
        raise ValueError(f"Could not find {array_name} in {APP_TEXT_ENGLISH}")

    items: list[str | tuple[str, str]] = []
    for raw_line in match.group("body").splitlines():
        line = raw_line.strip()
        if not line or line.startswith("//"):
            continue
        if line.startswith("{0}") or line.startswith("{{0}, {0}}"):
            items.append(("" , "") if is_plural else "")
            continue
        if is_plural:
            m = re.fullmatch(r'\{\s*DD_STR\("((?:[^"\\]|\\.)*)"\)\s*,\s*DD_STR\("((?:[^"\\]|\\.)*)"\)\s*\}\s*,?', line)
            if m is None:
                raise ValueError(f"Unexpected entry in {array_name}: {line}")
            items.append((un_escape(f'"{m.group(1)}"'), un_escape(f'"{m.group(2)}"')))
        else:
            m = re.fullmatch(r'DD_STR\("((?:[^"\\]|\\.)*)"\)\s*,?', line)
            if m is None:
                raise ValueError(f"Unexpected entry in {array_name}: {line}")
            items.append(un_escape(f'"{m.group(1)}"'))
    return items


def _first_duplicates(names: list[str]) -> set[str]:
    seen: set[str] = set()
    return {name for name in names if name in seen or seen.add(name)}


def check_app_text_registration() -> list[str]:
    """Return a list of human-readable error lines; empty means everything is OK."""
    try:
        ids_source = APP_TEXT_IDS_HEADER.read_text(encoding="utf-8")
        eng_source = APP_TEXT_ENGLISH.read_text(encoding="utf-8")

        text_ids, text_count = _parse_enum(ids_source, "df_text_id", "DF_TEXT_EMPTY", "DF_T_", "DF_TEXT_COUNT")
        plural_ids, plural_count = _parse_enum(ids_source, "df_plural_id", "DF_PLURAL_EMPTY", "DF_P_", "DF_PLURAL_COUNT")

        text_english = _parse_c_array(eng_source, "df_text_english", is_plural=False)
        text_names = _parse_c_array(eng_source, "df_text_names", is_plural=False)
        plural_english = _parse_c_array(eng_source, "df_plural_english", is_plural=True)
        plural_names = _parse_c_array(eng_source, "df_plural_names", is_plural=False)
    except (OSError, ValueError) as error:
        return [f"ERROR: {error}"]

    problems: list[str] = []

    def check_enum(label: str, entries: list[tuple[str, int]], declared_count: int) -> None:
        if len(entries) != declared_count:
            problems.append(f"{label} count mismatch: {len(entries)} entries, {declared_count} declared")
        syms = [sym for sym, _ in entries]
        dups = _first_duplicates(syms)
        if dups:
            problems.append(f"Duplicate enum symbols in {label} ({len(dups)}): " + ", ".join(sorted(dups)))
        for expected_idx, (sym, val) in enumerate(entries):
            if val != expected_idx:
                problems.append(f"Non-contiguous enum value in {label}: {sym} = {val} (expected {expected_idx})")
                break

    check_enum("df_text_id", text_ids, text_count)
    check_enum("df_plural_id", plural_ids, plural_count)

    for arr_name, arr, expected_count in (
        ("df_text_english", text_english, text_count),
        ("df_text_names", text_names, text_count),
        ("df_plural_english", plural_english, plural_count),
        ("df_plural_names", plural_names, plural_count),
    ):
        if len(arr) != expected_count:
            problems.append(f"{arr_name} length mismatch: {len(arr)} entries, expected {expected_count}")

    if problems:
        return problems

    for i in range(1, text_count):
        sym = text_ids[i][0]
        expected_name = sym[5:].lower()
        if not text_english[i]:
            problems.append(f"Empty English string in df_text_english at {sym} ({i})")
        if text_names[i] != expected_name:
            problems.append(f"Name mismatch at {sym} ({i}): df_text_names has {text_names[i]!r}, expected {expected_name!r}")

    for i in range(1, plural_count):
        sym = plural_ids[i][0]
        expected_name = sym[5:].lower()
        one, other = plural_english[i]
        if not one or not other:
            problems.append(f"Empty English plural string in df_plural_english at {sym} ({i})")
        if plural_names[i] != expected_name:
            problems.append(f"Name mismatch at {sym} ({i}): df_plural_names has {plural_names[i]!r}, expected {expected_name!r}")

    dup_text_names = _first_duplicates(text_names[1:])
    if dup_text_names:
        problems.append(f"Duplicate entries in df_text_names ({len(dup_text_names)}): " + ", ".join(sorted(dup_text_names)))
    dup_plural_names = _first_duplicates(plural_names[1:])
    if dup_plural_names:
        problems.append(f"Duplicate entries in df_plural_names ({len(dup_plural_names)}): " + ", ".join(sorted(dup_plural_names)))

    cross = set(text_names[1:]) & set(plural_names[1:])
    if cross:
        problems.append(f"Names registered in both text and plural tables ({len(cross)}): " + ", ".join(sorted(cross)))

    return problems


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--lang-dir", type=Path, default=DEFAULT_LANG_DIR,
        help="folder containing the .po files (default: exe/languages)",
    )
    parser.add_argument(
        "--report", type=Path, default=DEFAULT_REPORT,
        help="path for the Markdown report (default: tmp/translation_report.md)",
    )
    parser.add_argument(
        "--usage", action="store_true",
        help="audit production C and header references; report review candidates without failing validation",
    )
    parser.add_argument(
        "--full", action="store_true",
        help="also print the full per-string comparison to stdout",
    )
    parser.add_argument(
        "--strict", action="store_true",
        help="also fail on warnings (untranslated, quality and extra plural forms), "
             "not just on registration errors and token mismatches",
    )
    args = parser.parse_args(argv)

    # Phase 1: app_text registration integrity (always fatal on error).
    print("== Phase 1: app_text registration ==")
    app_text_errors = check_app_text_registration()
    for line in app_text_errors:
        print(f"  {line}", file=sys.stderr)
    if app_text_errors:
        return 1
    print("  app_text registration OK")
    print()

    # Phase 2: translation (.po) consistency.
    print("== Phase 2: translation (.po) consistency ==")
    po_paths = sorted(args.lang_dir.glob("*.po"))
    if not po_paths:
        print(f"No .po files found in {args.lang_dir}", file=sys.stderr)
        return 1

    languages = OrderedDict((p.stem, load_po_file(p)) for p in po_paths)
    source, problems = analyse(languages)
    stats = compute_stats(languages, source, problems)

    usage = translation_usage(source) if args.usage else None
    write_report(args.report, languages, source, stats, problems, usage)
    print_summary(languages, source, stats, problems, args.report)
    if usage:
        print("\nProduction source usage (static audit):")
        for category, entries in usage.items():
            print(f"  {category}: {len(entries)}")
    if args.full:
        print()
        print_full(languages, source)

    absent = [key for key in source if all(key not in entries for entries in languages.values())]
    for key in absent:
        print(f"Missing from every catalogue: {key!r}", file=sys.stderr)
    placeholder_failures = sum(s["token_issues"] for s in stats.values())
    accelerator_failures = sum(s["accelerator"] for s in stats.values())
    quality_failures = sum(
        s["missing"] + s["quality"] + s["extra_plurals"] for s in stats.values()
    )

    hard_fail = bool(absent) or placeholder_failures > 0 or accelerator_failures > 0
    if args.strict:
        hard_fail = hard_fail or quality_failures > 0

    print()
    if hard_fail:
        reasons = []
        if absent:
            reasons.append(f"{len(absent)} source string(s) absent from every catalogue")
        if placeholder_failures:
            reasons.append(f"{placeholder_failures} placeholder mismatch(es)")
        if accelerator_failures:
            reasons.append(f"{accelerator_failures} accelerator mismatch(es)")
        if args.strict and quality_failures:
            reasons.append(f"{quality_failures} warning(s) (strict)")
        print(f"FAILED: {', '.join(reasons)}", file=sys.stderr)
        return 1

    print("Translation validation OK")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
