# Проект перевода Ashita Deatta Shoujo (あした出逢った少女) на русский язык

## Общие сведения

Патч рассчитан на оригинальную японскую версию. Перевод выполнен с помощью Gemini 4 Neon.

## Статус

**Progress:**
`[▩▩▩▩▩▩▩▩▩▩▩▩▩▩▩▩▩▩▩▩] 100%`

- [x] Полный перевод
- [x] Перевод графики

## Установка

1. Скачайте архив с переводом.
2. Распакуйте архив в папку игры. Запустите `asita.exe`.
3. Профит!

## Обновления перевода

Закройте программу и запустите `ПроверкаОбновленийПеревода.exe`.

## Сборка

Запустите `PatchSBR/build_scripts.bat` с локальными таблицами `MD_TR`, папками `PatchSBR/textdata_txt` и `PatchSBR/textdata_unpacked`. Скрипт объединит текст и `patch_graphics` в `update.pak`. Сборка DLL — `asita_ru_dll/build.ps1` (MinGW i686).

Оригинальные ресурсы, рабочие таблицы перевода и сохранения в репозиторий не входят.

# Licenses, Credits & Disclaimers

## Original Game

**Ashita Deatta Shoujo (あした出逢った少女)** is a visual novel by **MOONSTONE**. This patch targets the original 2003 Japanese Windows release (MTS). Rights to the original script, characters, artwork, music, voice recordings, and game code belong to their respective rights holders.

## Build Credits

- **[Universal Injector Framework](https://github.com/AtomCrafty/UniversalInjectorFramework)** (UIF, `winmm.dll`) by AtomCrafty provides the runtime features configured in `uif_config.json`.
- **[Locale Emulator Core](https://github.com/xupefei/Locale-Emulator-Core)** (`LoaderDll.dll`, `LocaleEmulator.dll`) by xupefei provides Japanese locale emulation. These libraries are licensed under the GNU Lesser General Public License v3.0 (LGPL-3.0).
- **Asita Russian text module** (`asita_ru.dll`) handles Cyrillic text and loads translated resources from `update.pak`.
- **PatchSBR** converts the game's MTS scripts from translation tables and packs them together with the localized graphics.

## Fan Patch Disclaimer

This is a free, unofficial fan translation patch. It requires an installed copy of the original game. The patch grants no rights to the original game materials.
