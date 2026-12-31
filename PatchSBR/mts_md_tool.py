#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
MTS Plain-Text Scenario Markdown Translation Tool (mts_md_tool.py)
Адаптирован под схему GIFT (| ID | Character | Original | TL | TLE |) для
ранних сборок движка Moonstone с открытыми .txt сценариями:
  - asita (2003): абзацы разделены командами/отступами/кавычками, без обязательного '＠',
    есть #SAVE_TITLE (экспортируется как [Сцена]), выборы через #TEXTOUT под #SELECT_READY.
  - 何処へ行くの、あの日 (2004): реплики и абзацы завершаются '＠',
    имена персонажей в txt/user.txt имеют #TEXTOUT и #BACKLOG_WRITE (как в GIFT).

Команды:
  extract <textdata_txt> [MD_TR]
  insert  <MD_TR> <textdata_txt> [textdata_translated] [-w 52]
  compile <textdata_translated> [textdata_rebuilt] [--encoding cp932] [--extra-dir ...]
"""

from __future__ import annotations

import argparse
import re
import shutil
from pathlib import Path

SYSTEM_TXT_FILES = {
    "first.txt",
    "global.txt",
    "user.txt",
    "cgmode.txt",
    "-cgmode.txt",
    "musicmode.txt",
    "extra.txt",
    "cr.txt",
    "font.txt",
    "dir.txt",
    "残りチップ.txt",
    "_mts_order.txt",
}

NO_START_CHARS = set(".,!?:;…)]}\"'» \t\r\n―-~")

# Настройка режима под конкретную игру: задаётся через --mode или автоопределение
GAME_MODE = "auto"


def detect_mode(base_txt_dir: Path) -> str:
    user_txt = base_txt_dir / "txt" / "user.txt"
    if not user_txt.exists():
        user_txt = base_txt_dir / "user.txt"
    if user_txt.exists():
        ut = user_txt.read_text(encoding="utf-8")
        if "#BACKLOG_WRITE " in ut:
            return "doko"
    return "asita"


# Advances measured in the game with Microsoft YaHei at its native size.
# Keep the same wrapping on build machines without that font.
ASITA_WIDTH = dict(zip(map(chr, range(1040, 1104)), (
    18,16,16,13,19,14,24,15,20,20,16,18,24,19,20,19,15,17,14,15,20,16,20,18,26,27,19,22,16,17,28,16,
    14,16,14,10,15,14,20,12,16,16,14,14,19,16,16,16,16,13,11,13,19,13,16,15,22,22,16,19,14,13,22,14,
)))
ASITA_WIDTH.update(dict(zip(' ёЁ.,!?«»():;…—-＠', (7,14,14,6,6,8,12,11,11,8,8,6,6,27,28,12,0))))
ASITA_WIDTH.update(dict.fromkeys('0123456789', 15))


def asita_width(line: str) -> int:
    return sum(ASITA_WIDTH.get(c, 24) for c in line)


def source_stops(jp: str) -> list[int]:
    """Mirror the quote flag in asita.exe 004235c0, including paired brackets."""
    quoted = False
    stops = []
    for pos, ch in enumerate(jp, 1):
        if ch in "（「『｛":
            quoted = True
        elif ch in "）」』｝":
            quoted = False
        elif ch == "〒":
            quoted = not quoted
        if not quoted and ch in "＠。」』）？・":
            stops.append(pos)
    return stops


def asita_pauses(jp: str, lines: list[str]) -> list[str]:
    """Map source pauses onto the wrapped TL without adding visible characters."""
    stops = source_stops(jp)
    if not stops or not lines:
        return lines
    text = "\n".join(lines).replace("\n＠", "＠\n")
    # Explicit inline markers supplied by the translator take priority.
    fixed = [i + 1 for i, c in enumerate(text) if c == "＠"]
    planned = []
    if stops[-1] == len(jp):
        stops.pop()
        if not text.endswith("＠"):
            planned.append(len(text))
    # Avoid both a leading marker and a pause inside fullwidth parentheses:
    # the engine disables control codes until the closing bracket.
    candidates = []
    inside = False
    for i, ch in enumerate(text, 1):
        if ch in "(（":
            inside = True
        elif ch in ")）":
            inside = False
        if not inside and i < len(text) and text[i].isspace() and ch != "＠":
            if not ch.isspace() and not text[i:].lstrip().startswith("＠"):
                candidates.append(i)
    for anchor in fixed:
        if stops and anchor < len(text):
            stops.remove(min(stops, key=lambda k: abs(k / len(jp) - anchor / len(text))))
    last = 0
    for j, stop in enumerate(stops):
        options = [i for i in candidates if i > last]
        if not options:
            break
        limit = max(1, len(options) - len(stops) + j + 1)
        def cost(i):
            end = text[i - 1]
            penalty = 0 if end in ".!?…»)" else 0.12 if end in ",;:—" else 0.32
            return abs(i / len(text) - stop / len(jp)) + penalty
        last = min(options[:limit], key=cost)
        planned.append(last)
    for i in sorted(planned, reverse=True):
        text = text[:i] + "＠" + text[i:]
    return text.split("\n")



def wrap_text_plain(text: str, max_len: int = 52, suffix: str = "", *, asita: bool = False) -> list[str]:
    """
    Разбивает переведённую реплику по словам на строки длиной до max_len символов.
    Уважает ручные переносы <br> / ♂. Возвращает список физических строк.
    """
    text = text.replace("<br>", "\n").replace("♂", "\n")
    raw_parts = [p.strip() for p in text.replace("\r\n", "\n").split("\n")]
    raw_parts = [p for p in raw_parts if p != ""]
    if not raw_parts:
        return [suffix] if suffix else []

    if len(raw_parts) > 1:
        lines = raw_parts
    else:
        words = raw_parts[0].split()
        lines = []
        cur = ""
        for word in words:
            if not cur:
                cur = word
            elif (len(cur) + 1 + len(word) <= max_len and
                  (not asita or asita_width(cur + " " + word) <= 712)):
                cur += " " + word
            else:
                lines.append(cur)
                cur = word
        if cur:
            lines.append(cur)

        # Защита от висячей пунктуации
        i = 1
        while i < len(lines):
            line = lines[i]
            if line and line[0] in NO_START_CHARS:
                punct = ""
                while line and line[0] in NO_START_CHARS:
                    punct += line[0]
                    line = line[1:]
                lines[i - 1] += punct
                lines[i] = line.lstrip()
                if not lines[i]:
                    lines.pop(i)
                    continue
            i += 1

    if suffix and not lines[-1].endswith(suffix):
        lines[-1] += suffix
    return lines


def is_control_line(line: str) -> bool:
    if not line or line.strip() == "":
        return True
    ch = line[0]
    if ch in "#/*$％;\\":
        return True
    if line.startswith(("GOTO ", "goto ")):
        return True
    if line.startswith("【") and line.endswith("】") and len(line) > 2:
        return True
    return False


def starts_new_paragraph(line: str, prev_line: str, mode: str) -> bool:
    """Определяет начало нового абзаца/реплики внутри блока текста."""
    if not prev_line:
        return True
    if mode == "doko":
        return prev_line.endswith("＠")
    # Режим asita: новая строка после закрытия реплики или новый отступ/кавычка
    if prev_line.endswith(("」", "』", "）", "＠")):
        return True
    if line.startswith(("　", "「", "『", "（")):
        return True
    return False


def parse_scenario_txt(txt_path: Path, mode: str = "asita"):
    """
    Разбирает сценарий .txt (UTF-8) и возвращает (lines, items).
    Каждый item содержит:
      - id, type ('dialogue' | 'choice' | 'scene'), character, original
      - line_indices: list[int] (для dialogue — диапазон подряд идущих строк [start..end])
      - suffix: str ('＠' если блок заканчивался на '＠')
      - choice_params: list[str] (для choice)
    """
    content = txt_path.read_text(encoding="utf-8")
    lines = content.split("\n")

    items = []
    cur_id = 1
    current_speaker = ""
    seen_choices: dict[str, dict] = {}
    in_select = False

    i = 0
    n = len(lines)
    while i < n:
        line = lines[i]

        if not line or line.strip() == "":
            i += 1
            continue

        if line == "\\" or line == "#NEXT":
            current_speaker = ""
            in_select = False
            i += 1
            continue

        if line.startswith("【") and line.endswith("】") and len(line) > 2:
            current_speaker = line[1:-1]
            i += 1
            continue

        if line.startswith(("/", "*", "％", "$", ";")) or line.startswith(("GOTO ", "goto ")):
            i += 1
            continue

        if line.startswith("#"):
            if line.startswith("#SELECT_READY"):
                in_select = True
            elif line.startswith("#SELECT_GO"):
                in_select = False
            elif line.startswith("#SAVE_TITLE "):
                title_text = line[len("#SAVE_TITLE ") :].strip()
                if title_text:
                    items.append(
                        {
                            "id": cur_id,
                            "type": "scene",
                            "character": "[Сцена]",
                            "original": title_text,
                            "line_indices": [i],
                        }
                    )
                    cur_id += 1
            elif line.startswith("#TEXTOUT ") and in_select:
                rest = line[len("#TEXTOUT ") :]
                m = re.match(r"^(.*?)(,\d+,\d+.*)$", rest)
                if m:
                    choice_text, params = m.group(1), m.group(2)
                    if choice_text in seen_choices:
                        seen_choices[choice_text]["line_indices"].append(i)
                        seen_choices[choice_text]["choice_params"].append(params)
                    else:
                        item = {
                            "id": cur_id,
                            "type": "choice",
                            "character": "[Выбор]",
                            "original": choice_text,
                            "line_indices": [i],
                            "choice_params": [params],
                        }
                        seen_choices[choice_text] = item
                        items.append(item)
                        cur_id += 1
            i += 1
            continue

        # Текстовый абзац / реплика (может занимать 1..N строк)
        start = i
        block_indices = [i]
        i += 1
        while i < n:
            nxt = lines[i]
            if is_control_line(nxt):
                break
            if starts_new_paragraph(nxt, lines[i - 1], mode):
                break
            block_indices.append(i)
            i += 1

        joined = "".join(lines[idx] for idx in block_indices)
        # Сохраняем ведущий полноширинный пробел только в начале, но для таблицы убираем
        suffix = ""
        if joined.endswith("＠"):
            suffix = "＠"
            display_orig = joined[:-1]
        else:
            display_orig = joined

        display_orig = display_orig.lstrip("\u3000")
        if not display_orig:
            continue

        items.append(
            {
                "id": cur_id,
                "type": "dialogue",
                "character": current_speaker,
                "original": display_orig,
                "line_indices": block_indices,
                "suffix": suffix,
                "leading_indent": "\u3000" if lines[start].startswith("\u3000") and not display_orig.startswith(("「", "『", "（")) else "",
            }
        )
        cur_id += 1
        current_speaker = ""

    return lines, items


def parse_md_table(md_path: Path) -> dict[int, dict]:
    result: dict[int, dict] = {}
    if not md_path.exists():
        return result

    for raw_line in md_path.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        if not line.startswith("|"):
            continue
        # Разделяем по неэкранированным '|'
        parts = [p.strip().replace("\\|", "|") for p in re.split(r"(?<!\\)\|", line)[1:-1]]
        if len(parts) < 3 or parts[0] == "ID" or parts[0].startswith("-"):
            continue
        try:
            row_id = int(parts[0])
        except ValueError:
            continue

        char_col = parts[1] if len(parts) > 1 else ""
        orig_col = parts[2] if len(parts) > 2 else ""
        tl_col = parts[3] if len(parts) > 3 else ""
        tle_col = parts[4] if len(parts) > 4 else ""
        chosen = tle_col if tle_col else tl_col

        result[row_id] = {
            "character": char_col,
            "original": orig_col,
            "tl": tl_col,
            "tle": tle_col,
            "chosen": chosen,
        }
    return result


def escape_md_cell(text: str) -> str:
    return text.replace("|", "\\|").replace("\r", "").replace("\n", " ")


def write_md_table(md_path: Path, rows: list[tuple[int, str, str, str, str]]):
    md_path.parent.mkdir(parents=True, exist_ok=True)
    out_lines = [
        "| ID | Character | Original | TL | TLE |",
        "| --- | --- | --- | --- | --- |",
    ]
    for r_id, char, orig, tl, tle in rows:
        out_lines.append(
            f"| {r_id} | {escape_md_cell(char)} | {escape_md_cell(orig)} | {escape_md_cell(tl)} | {escape_md_cell(tle)} |"
        )
    md_path.write_text("\n".join(out_lines) + "\n", encoding="utf-8")


def parse_user_txt_characters(user_txt_path: Path):
    """
    Находит определения макросов говорящих *【Имя】 в txt/user.txt.
    В doko_iku содержит #TEXTOUT и #BACKLOG_WRITE (полная поддержка замены имени);
    в asita — только параметры скорости/озвучки (экспорт в _characters.md для глоссария).
    """
    lines = user_txt_path.read_text(encoding="utf-8").split("\n")
    char_defs = []
    cur_id = 1
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith("*【") and line.endswith("】"):
            macro_name = line[2:-1]
            textout_idx = -1
            backlog_idx = -1
            display_orig = macro_name
            leading_spaces = ""
            textout_params = ""
            y_pos = "392"

            j = i + 1
            while j < len(lines) and not lines[j].startswith("*"):
                l2 = lines[j]
                if l2.startswith("#TEXTOUT "):
                    rest = l2[len("#TEXTOUT ") :]
                    m = re.match(r"^(\u3000*)(.*?)(,\d+,\d+.*)$", rest)
                    if m:
                        leading_spaces = m.group(1)
                        display_orig = m.group(2)
                        textout_params = m.group(3)
                        ym = re.match(r"^,\d+,(\d+),", textout_params)
                        if ym:
                            y_pos = ym.group(1)
                        textout_idx = j
                elif l2.startswith("#BACKLOG_WRITE "):
                    backlog_idx = j
                if l2 == "#RETURN":
                    break
                j += 1

            char_defs.append(
                {
                    "id": cur_id,
                    "macro": macro_name,
                    "display_orig": display_orig,
                    "leading_spaces": leading_spaces,
                    "textout_idx": textout_idx,
                    "textout_params": textout_params,
                    "y_pos": y_pos,
                    "backlog_idx": backlog_idx,
                }
            )
            cur_id += 1
            i = j
        else:
            i += 1
    return lines, char_defs


def extract_all_to_md(scenario_dir: Path, md_dir: Path, mode: str = "auto"):
    if mode == "auto":
        mode = detect_mode(scenario_dir)
    md_dir.mkdir(parents=True, exist_ok=True)
    print(f"[i] Режим парсера: {mode}")

    # 1. Персонажи из txt/user.txt
    user_txt = scenario_dir / "txt" / "user.txt"
    if not user_txt.exists():
        user_txt = scenario_dir / "user.txt"
    if user_txt.exists():
        _, char_defs = parse_user_txt_characters(user_txt)
        char_md_path = md_dir / "_characters.md"
        existing_chars = parse_md_table(char_md_path)
        char_rows = []
        for cd in char_defs:
            ex = existing_chars.get(cd["id"], {})
            char_rows.append(
                (cd["id"], cd["macro"], cd["display_orig"], ex.get("tl", ""), ex.get("tle", ""))
            )
        write_md_table(char_md_path, char_rows)
        print(f"Сохранена таблица персонажей: {char_md_path} ({len(char_rows)} имён)")

    # 2. Сюжетные .txt
    base_txt_dir = scenario_dir / "txt" if (scenario_dir / "txt").exists() else scenario_dir
    txt_files = sorted(base_txt_dir.rglob("*.txt"))

    extracted_files = 0
    total_rows = 0
    total_choices = 0
    total_scenes = 0

    for txt_file in txt_files:
        if txt_file.name.lower() in SYSTEM_TXT_FILES:
            continue
        _, items = parse_scenario_txt(txt_file, mode=mode)
        if not items:
            continue

        rel = txt_file.relative_to(base_txt_dir).with_suffix(".md")
        md_path = md_dir / rel
        existing = parse_md_table(md_path)

        rows = []
        for item in items:
            iid = item["id"]
            ex = existing.get(iid, {})
            char_val = ex.get("character", "") or item["character"]
            rows.append((iid, char_val, item["original"], ex.get("tl", ""), ex.get("tle", "")))
            if item["type"] == "choice":
                total_choices += 1
            elif item["type"] == "scene":
                total_scenes += 1

        write_md_table(md_path, rows)
        extracted_files += 1
        total_rows += len(rows)

    print(
        f"Экспорт завершён: {extracted_files} .md файлов -> '{md_dir}' "
        f"(строк: {total_rows}, выборов: {total_choices}, названий сцен: {total_scenes})."
    )


def insert_all_from_md(
    md_dir: Path,
    orig_txt_dir: Path,
    out_txt_dir: Path,
    max_len: int = 52,
    mode: str = "auto",
):
    if orig_txt_dir.resolve() == out_txt_dir.resolve():
        raise ValueError("Папка назначения (out_txt_dir) должна отличаться от orig_txt_dir!")
    if mode == "auto":
        mode = detect_mode(orig_txt_dir)
    print(f"[i] Режим парсера: {mode}")

    if out_txt_dir.exists():
        shutil.rmtree(out_txt_dir)
    shutil.copytree(orig_txt_dir, out_txt_dir)

    base_out_txt = out_txt_dir / "txt" if (out_txt_dir / "txt").exists() else out_txt_dir

    # Словарь перевода имён персонажей
    char_name_translations: dict[str, str] = {}
    char_md_path = md_dir / "_characters.md"
    if char_md_path.exists():
        for _, data in parse_md_table(char_md_path).items():
            if data["chosen"]:
                char_name_translations[data["character"]] = data["chosen"]

    updated_files = 0
    translated_lines_count = 0
    translated_choices_count = 0
    translated_scenes_count = 0

    for md_file in sorted(md_dir.rglob("*.md")):
        if md_file.name == "_characters.md":
            continue
        md_rows = parse_md_table(md_file)
        if not md_rows:
            continue

        rel = md_file.relative_to(md_dir).with_suffix(".txt")
        target_txt = base_out_txt / rel
        if not target_txt.exists():
            matches = list(base_out_txt.rglob(md_file.with_suffix(".txt").name))
            if not matches:
                continue
            target_txt = matches[0]

        lines, items = parse_scenario_txt(target_txt, mode=mode)
        # Собираем точечные замены, применяем с конца чтобы не сдвигать индексы
        replacements: list[tuple[int, int, list[str]]] = []
        file_modified = False

        for item in items:
            iid = item["id"]
            if iid not in md_rows:
                continue
            row_data = md_rows[iid]

            orig_char = item["character"]
            md_char = row_data["character"]
            if (
                item["type"] == "dialogue"
                and orig_char
                and md_char
                and md_char != orig_char
                and orig_char not in char_name_translations
            ):
                char_name_translations[orig_char] = md_char

            chosen_text = row_data["chosen"]
            if not chosen_text:
                continue

            if item["type"] == "dialogue":
                idxs = item["line_indices"]
                suffix = item.get("suffix", "")
                wrapped = wrap_text_plain(chosen_text, max_len=max_len, suffix=suffix, asita=mode == "asita")
                if mode == "asita":
                    wrapped = asita_pauses(item["original"] + suffix, wrapped)
                replacements.append((idxs[0], idxs[-1], wrapped))
                file_modified = True
                translated_lines_count += 1

            elif item["type"] == "choice":
                for l_idx, params in zip(item["line_indices"], item["choice_params"]):
                    replacements.append((l_idx, l_idx, [f"#TEXTOUT {chosen_text}{params}"]))
                file_modified = True
                translated_choices_count += 1

            elif item["type"] == "scene":
                l_idx = item["line_indices"][0]
                replacements.append((l_idx, l_idx, [f"#SAVE_TITLE {chosen_text}"]))
                file_modified = True
                translated_scenes_count += 1

        if file_modified:
            # Применяем замены строго по убыванию start_idx
            for start_idx, end_idx, new_lines in sorted(replacements, key=lambda x: x[0], reverse=True):
                lines[start_idx : end_idx + 1] = new_lines
            target_txt.write_text("\n".join(lines), encoding="utf-8", newline="\n")
            updated_files += 1

    # Обновляем user.txt (только если у макросов есть #TEXTOUT, как в doko_iku)
    out_user_txt = base_out_txt / "user.txt"
    if out_user_txt.exists() and char_name_translations:
        u_lines, char_defs = parse_user_txt_characters(out_user_txt)
        u_modified = 0
        for cd in char_defs:
            macro = cd["macro"]
            if macro in char_name_translations and cd["textout_idx"] != -1:
                tr_name = char_name_translations[macro]
                x_pos = max(16, 120 - (len(tr_name) * 14) // 2)
                tail = re.sub(r"^,\d+,\d+", f",{x_pos},{cd['y_pos']}", cd["textout_params"])
                u_lines[cd["textout_idx"]] = f"#TEXTOUT {tr_name}{tail}"
                if cd["backlog_idx"] != -1:
                    u_lines[cd["backlog_idx"]] = f"#BACKLOG_WRITE 【{tr_name}】"
                u_modified += 1
        if u_modified > 0:
            out_user_txt.write_text("\n".join(u_lines), encoding="utf-8", newline="\n")
            print(f"Обновлено имён персонажей в user.txt: {u_modified}")

    print(
        f"Импорт из Markdown завершён: обновлено файлов: {updated_files}, "
        f"реплик: {translated_lines_count}, выборов: {translated_choices_count}, "
        f"названий сцен: {translated_scenes_count} -> '{out_txt_dir}'"
    )


def asita_scene_blocks(text: str) -> str:
    """Separate text records before the engine joins lines with CP932 ♂."""
    def dialogue(line: str) -> bool:
        s = line.lstrip()
        return bool(s) and not s.startswith(("#", "％", "/", "$", "*", ";", "GOTO ", "goto ", "【"))

    # TEXT_AREA y=32..584, TEXT_COL dy=40. After row 14 the cursor
    # wraps to row 1 without clearing. Keep VOICE + speaker with their line.
    def pages(lines: list[str]):
        while True:
            rows = [i for i, line in enumerate(lines) if dialogue(line)]
            if len(rows) <= 14:
                yield from lines
                return
            def score(n: int):
                prev = lines[rows[n - 1]].rstrip("＠ ")
                boundary = prev.endswith(("．", "！", "？", "…", "＂", "）"))
                return boundary, prev.endswith("，"), -abs(n - 9)
            n = max(range(6, 15), key=score)
            cut = rows[n - 1] + 1
            yield from lines[:cut]
            yield "#NEXT"
            lines = lines[cut:]

    out = []
    pending = []
    used = 0
    for line in text.split("\n") + [None]:
        if line is not None and line.strip() != "#NEXT":
            pending.append(line)
            continue
        for part in pages(pending):
            # A blank line ends a record without waiting for a click.
            # DLL expands dialogue to 2048 bytes. Reserve two bytes per line for the engine's ♂.
            size = len(part.encode("cp932", errors="replace")) + 2 if dialogue(part) else 0
            if size > 2046:
                raise ValueError(f"Строка не помещается в буфер Asita: {part[:60]}")
            # An extra blank before #NEXT after a pause makes the game
            # wait twice. A marker already terminates the engine record.
            if used and (not size or used + size > 2046):
                if part:
                    out.append("")
                used = 0
            out.append(part)
            used = 0 if part.endswith("＠") else used + size
        pending = []
        if used:
            out.append("")
            used = 0
        if line is not None:
            out.append(line)
    return "\n".join(out)



def compile_txt_dir(
    src_txt_dir: Path,
    out_dir: Path,
    encoding: str = "cp932",
    extra_dirs: list[Path] | None = None,
    raw_dir: Path | None = None,
):
    """
    Конвертирует UTF-8 .txt (LF) из src_txt_dir в целевую кодировку (по умолчанию CP932, CRLF)
    в out_dir, готовый к упаковке в .pak через pack_update_pak.py.
    Бинарные служебные таблицы (font.txt) копируются из raw_dir без перекодировки.
    """
    if out_dir.exists():
        shutil.rmtree(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)

    # Сначала копируем дополнительные файлы (например .pre из updata_unpacked),
    # не перезаписывая их потом .txt из src_txt_dir
    extra_count = 0
    for ed in extra_dirs or []:
        if not ed.is_dir():
            continue
        for p in sorted(ed.rglob("*")):
            if not p.is_file() or p.suffix.lower() == ".txt":
                continue
            rel = p.relative_to(ed)
            dst = out_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(p, dst)
            extra_count += 1

    mode = detect_mode(src_txt_dir)
    raw_keep = {"font.txt", "cr.txt"}
    typo_map = {
        "«": '"',
        "»": '"',
        "—": "―",  # U+2015 -> 0x815C
        "„": "'",
        "“": "'",
    }

    def to_fullwidth_sjis(s: str) -> str:
        """
        Как в GIFT (mts_tool.py): переводит однобайтовые ASCII (пробел, цифры, латиницу,
        пунктуацию) в двухбайтовые Shift-JIS, чтобы движок не съедал пробелы и знаки.
        asita_ru.dll декодирует 0x8140 -> ' ', U+FF01..U+FF5E -> ASCII, U+2010 -> '-'.
        """
        for k, v in typo_map.items():
            s = s.replace(k, v)
        out_chars = []
        for ch in s:
            code = ord(ch)
            if code == 0x20:
                out_chars.append("\u3000")
            elif ch == "-":
                out_chars.append("\u2010")
            elif 0x21 <= code <= 0x7E:
                out_chars.append(chr(code + 0xFEE0))
            else:
                out_chars.append(ch)
        return "".join(out_chars)

    def normalize_line_for_cp932(line: str, is_scene_txt: bool) -> str:
        if line.startswith("#SAVE_TITLE "):
            return "#SAVE_TITLE " + to_fullwidth_sjis(line[len("#SAVE_TITLE "):])
        if line.startswith("#TEXTOUT "):
            rest = line[len("#TEXTOUT "):]
            m = re.match(r"^(.*?)(,\d+,\d+.*)$", rest)
            if m:
                return "#TEXTOUT " + to_fullwidth_sjis(m.group(1)) + m.group(2)
            return line
        if line.startswith("#BACKLOG_WRITE "):
            return "#BACKLOG_WRITE " + to_fullwidth_sjis(line[len("#BACKLOG_WRITE "):])
        if not is_scene_txt:
            return line
        stripped = line.lstrip()
        if not stripped or stripped[0] in "#％/$*" or stripped.startswith("GOTO "):
            return line
        return to_fullwidth_sjis(line)

    is_cp932 = encoding.lower().replace("-", "").replace("_", "") in {"cp932", "shiftjis", "sjis", "ms932"}
    txt_count = 0
    other_count = 0
    replaced_chars_files = 0
    for p in sorted(src_txt_dir.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(src_txt_dir)
        dst = out_dir / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        if mode == "asita" and is_cp932 and p.name.lower() == "cr.txt":
            # Russian ? and ) are ordinary glyphs. Keep ＠ at index 0.
            table = p.read_text(encoding="utf-8").strip()
            dst.write_bytes(table.replace("？", "").replace("）", "").encode("cp932"))
            other_count += 1
        elif p.name.lower() in raw_keep and raw_dir and (raw_dir / rel).is_file():
            shutil.copy2(raw_dir / rel, dst)
            other_count += 1
        elif p.suffix.lower() == ".txt":
            text = p.read_text(encoding="utf-8").replace("\r\n", "\n").replace("\r", "\n")
            if is_cp932:
                is_scene_txt = len(rel.parts) >= 2 and rel.parts[0].lower() == "txt" and p.name.lower() != "user.txt"
                text = "\n".join(normalize_line_for_cp932(ln, is_scene_txt) for ln in text.split("\n"))
                if is_scene_txt and mode == "asita":
                    text = asita_scene_blocks(text)
            try:
                raw = text.replace("\n", "\r\n").encode(encoding)
            except UnicodeEncodeError:
                raw = text.replace("\n", "\r\n").encode(encoding, errors="replace")
                replaced_chars_files += 1
            dst.write_bytes(raw)
            txt_count += 1
        else:
            if p.name.lower() == "thumbs.db":
                continue
            shutil.copy2(p, dst)
            other_count += 1

    print(
        f"[OK] Скомпилировано {txt_count} .txt ({encoding}, CRLF), "
        f"скопировано {other_count + extra_count} доп. файлов -> '{out_dir}'"
    )
    if replaced_chars_files:
        print(
            f"[WARN] В {replaced_chars_files} файле(ах) встретились символы вне кодировки {encoding} "
            "(заменены на '?'). Для кириллицы используйте --encoding utf-8/cp1251 вместе с DLL-хуком."
        )


def main():
    parser = argparse.ArgumentParser(
        description="Экспорт/импорт/сборка сценариев Moonstone (.txt) по схеме GIFT"
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_ext = sub.add_parser("extract", help="Извлечь сценарии .txt в таблицы .md")
    p_ext.add_argument("scenario_dir", type=Path)
    p_ext.add_argument("md_dir", type=Path, nargs="?", default=Path("MD_TR"))
    p_ext.add_argument("--mode", choices=["auto", "asita", "doko"], default="auto")

    p_ins = sub.add_parser("insert", help="Импортировать переводы из .md в textdata_translated")
    p_ins.add_argument("md_dir", type=Path)
    p_ins.add_argument("orig_txt_dir", type=Path)
    p_ins.add_argument("out_txt_dir", type=Path, nargs="?", default=Path("textdata_translated"))
    p_ins.add_argument("-w", "--wrap", type=int, default=52)
    p_ins.add_argument("--mode", choices=["auto", "asita", "doko"], default="auto")

    p_cmp = sub.add_parser("compile", help="Перекодировать textdata_translated (UTF-8) -> textdata_rebuilt (CP932 CRLF)")
    p_cmp.add_argument("src_txt_dir", type=Path)
    p_cmp.add_argument("out_dir", type=Path, nargs="?", default=Path("textdata_rebuilt"))
    p_cmp.add_argument("--encoding", default="cp932")
    p_cmp.add_argument("--extra-dir", type=Path, action="append", default=[])
    p_cmp.add_argument("--raw-dir", type=Path, default=None)

    args = parser.parse_args()
    if args.command == "extract":
        extract_all_to_md(args.scenario_dir, args.md_dir, args.mode)
    elif args.command == "insert":
        insert_all_from_md(args.md_dir, args.orig_txt_dir, args.out_txt_dir, args.wrap, args.mode)
    elif args.command == "compile":
        compile_txt_dir(args.src_txt_dir, args.out_dir, args.encoding, args.extra_dir, args.raw_dir)


if __name__ == "__main__":
    main()
