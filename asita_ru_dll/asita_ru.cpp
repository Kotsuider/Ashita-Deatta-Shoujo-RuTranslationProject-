#define UNICODE
#define _UNICODE
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdint.h>
#include <wchar.h>
#include <string.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>

// ============================================================================
// Asita (あししょ) Unified Russian DLL
// Adapted from gift_ru.cpp for asita.exe (MOONSTONE, 2003-05-18)
// Loaded via UIF winmm.dll / uif_config.json
// - Proportional Unicode text renderer (used by dialogue AND native history)
// - Dynamic patch\ and update.pak resource/script loader (hooks CPak::Open 0x40aa40)
//   NOTE: Original asita.exe has NO update.pak loader at all — we add it here!
// - Runtime font patches (proportional fonts, DEFAULT_CHARSET, 1000-entry list)
// - Runtime Win32 UI translation: menus, dialogs, tabs, message boxes
// ============================================================================

static BYTE* g_base = NULL;
static FILE* g_logFile = NULL;
static wchar_t g_exeDir[MAX_PATH] = {0};
static wchar_t g_cacheDir[MAX_PATH] = {0};

template<class T>
static T& mem(unsigned va) {
    return *(T*)(g_base + va - 0x400000);
}

static void Log(const char* fmt, ...) {
    if (!g_logFile) return;
    if (ftell(g_logFile) > 2 * 1024 * 1024) return;
    va_list a;
    va_start(a, fmt);
    vfprintf(g_logFile, fmt, a);
    va_end(a);
    fflush(g_logFile);
}

static bool PatchBytes(unsigned va, const void* bytes, size_t len) {
    BYTE* p = g_base + va - 0x400000;
    DWORD old = 0;
    if (!VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(p, bytes, len);
    VirtualProtect(p, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, len);
    return true;
}

static bool Jump(unsigned va, void* target, int len, void** trampoline) {
    BYTE* p = g_base + va - 0x400000;
    if (trampoline) {
        BYTE* t = (BYTE*)VirtualAlloc(NULL, len + 5, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (!t) return false;
        memcpy(t, p, len);
        t[len] = 0xe9;
        *(int*)(t + len + 1) = (int)(p + len - (t + len + 5));
        *trampoline = t;
    }
    DWORD old = 0;
    if (!VirtualProtect(p, len, PAGE_EXECUTE_READWRITE, &old)) return false;
    p[0] = 0xe9;
    *(int*)(p + 1) = (int)((BYTE*)target - p - 5);
    for (int i = 5; i < len; i++) p[i] = 0x90;
    VirtualProtect(p, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, len);
    return true;
}

// ============================================================================
// 1. Resource & Script Patch Loader (hooks CPak::Open at 0x40aa40)
//    Priority: <exeDir>\patch\<name> -> update.pak (indexed here) -> data.pak
//    Extracts update.pak entries on demand to %TEMP%\asita_ru_cache\ so we
//    pass a plain file path to g_origOpenPak with zero cross-CRT risk.
// ============================================================================
typedef int (__attribute__((thiscall)) *OpenPakFn)(void* self, const char* name);
static OpenPakFn g_origOpenPak = NULL;

struct PakEntry {
    uint32_t absOffset;
    uint32_t size;
};
static HANDLE g_updPakFile = INVALID_HANDLE_VALUE;
static bool g_updPakIndexed = false;
static std::unordered_map<std::string, PakEntry> g_updPakIndex;
static std::unordered_map<std::string, std::string> g_updCachePaths;
static CRITICAL_SECTION g_pakLock;
static bool g_pakLockInit = false;

static void EnsureDirsForFile(const wchar_t* path) {
    wchar_t tmp[MAX_PATH * 2];
    wcsncpy(tmp, path, MAX_PATH * 2 - 1);
    tmp[MAX_PATH * 2 - 1] = L'\0';
    for (wchar_t* p = tmp; *p; ++p) {
        if (*p == L'\\' || *p == L'/') {
            wchar_t ch = *p;
            *p = L'\0';
            if (tmp[0] && wcslen(tmp) > 2) CreateDirectoryW(tmp, NULL);
            *p = ch;
        }
    }
}

static void EnsureUpdatePakIndex() {
    if (g_updPakIndexed) return;
    g_updPakIndexed = true;

    wchar_t pakPath[MAX_PATH * 2] = {0};
    _snwprintf(pakPath, MAX_PATH * 2 - 1, L"%ls\\update.pak", g_exeDir);
    HANDLE h = CreateFileW(pakPath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    BYTE slot0[64];
    DWORD rd = 0;
    if (!ReadFile(h, slot0, 64, &rd, NULL) || rd != 64) {
        CloseHandle(h);
        return;
    }
    uint32_t nSlots = *(uint32_t*)(slot0 + 56);
    if (nSlots < 2 || nSlots > 200000) {
        CloseHandle(h);
        return;
    }
    std::vector<BYTE> table((size_t)(nSlots - 1) * 64);
    if (!ReadFile(h, table.data(), (DWORD)table.size(), &rd, NULL) || rd != table.size()) {
        CloseHandle(h);
        return;
    }
    uint32_t tableEnd = nSlots * 64;
    for (uint32_t i = 0; i < nSlots - 1; ++i) {
        const BYTE* rec = table.data() + (size_t)i * 64;
        uint32_t relOff = *(const uint32_t*)(rec + 48);
        uint32_t sz = *(const uint32_t*)(rec + 56);
        if (sz == 0 || rec[0] == 0) continue;
        char nameBuf[49] = {0};
        memcpy(nameBuf, rec, 48);
        std::string key(nameBuf);
        for (char& ch : key) {
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            else if (ch == '/') ch = '\\';
        }
        g_updPakIndex[key] = { tableEnd + relOff, sz };
    }
    g_updPakFile = h;
    Log("update.pak indexed: %u entries\n", (unsigned)g_updPakIndex.size());
}

static bool ExtractUpdatePakToCache(const std::string& key, char* outAnsiPath, size_t outCap) {
    if (g_pakLockInit) EnterCriticalSection(&g_pakLock);
    EnsureUpdatePakIndex();
    if (g_updPakFile == INVALID_HANDLE_VALUE) {
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return false;
    }
    auto cit = g_updCachePaths.find(key);
    if (cit != g_updCachePaths.end()) {
        strncpy(outAnsiPath, cit->second.c_str(), outCap - 1);
        outAnsiPath[outCap - 1] = '\0';
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return true;
    }
    auto it = g_updPakIndex.find(key);
    if (it == g_updPakIndex.end() || it->second.size == 0 || it->second.size > 64 * 1024 * 1024) {
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return false;
    }
    if (SetFilePointer(g_updPakFile, (LONG)it->second.absOffset, NULL, FILE_BEGIN) == INVALID_SET_FILE_POINTER &&
        GetLastError() != NO_ERROR) {
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return false;
    }
    std::vector<BYTE> buf(it->second.size);
    DWORD rd = 0;
    if (!ReadFile(g_updPakFile, buf.data(), it->second.size, &rd, NULL) || rd != it->second.size) {
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return false;
    }
    if (!g_cacheDir[0]) {
        wchar_t tmpBase[MAX_PATH] = {0};
        GetTempPathW(MAX_PATH, tmpBase);
        _snwprintf(g_cacheDir, MAX_PATH - 1, L"%lsasita_ru_cache", tmpBase);
        CreateDirectoryW(g_cacheDir, NULL);
    }
    wchar_t wname[MAX_PATH] = {0};
    MultiByteToWideChar(932, 0, key.c_str(), -1, wname, MAX_PATH);
    wchar_t wout[MAX_PATH * 2] = {0};
    _snwprintf(wout, MAX_PATH * 2 - 1, L"%ls\\%ls", g_cacheDir, wname);
    EnsureDirsForFile(wout);

    HANDLE hf = CreateFileW(wout, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return false;
    }
    DWORD wr = 0;
    BOOL ok = WriteFile(hf, buf.data(), (DWORD)buf.size(), &wr, NULL) && wr == buf.size();
    CloseHandle(hf);
    if (!ok) {
        if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
        return false;
    }
    int n = WideCharToMultiByte(CP_ACP, 0, wout, -1, outAnsiPath, (int)outCap, NULL, NULL);
    if (n > 0) g_updCachePaths[key] = outAnsiPath;
    if (g_pakLockInit) LeaveCriticalSection(&g_pakLock);
    return n > 0;
}

static int __attribute__((fastcall)) HookOpenPak(void* self, void*, const char* name) {
    void* dataPak = mem<void*>(0x6b96ec);
    if (self && self == dataPak && name && name[0] && name[1] != ':') {
        // 1. Loose file in <exeDir>\patch\<name>
        wchar_t wname[MAX_PATH] = {0};
        MultiByteToWideChar(932, 0, name, -1, wname, MAX_PATH);
        for (wchar_t* p = wname; *p; ++p) {
            if (*p == L'/') *p = L'\\';
        }
        wchar_t wfull[MAX_PATH * 2] = {0};
        _snwprintf(wfull, MAX_PATH * 2 - 1, L"%ls\\patch\\%ls", g_exeDir, wname);
        DWORD attr = GetFileAttributesW(wfull);
        if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            char afull[MAX_PATH * 2] = {0};
            if (WideCharToMultiByte(CP_ACP, 0, wfull, -1, afull, sizeof(afull), NULL, NULL) > 0) {
                int savedErr = mem<int>(0x6b96e4);
                mem<int>(0x6b96e4) = 0;
                int r = g_origOpenPak(self, afull);
                mem<int>(0x6b96e4) = savedErr;
                if (r) {
                    Log("res.patch '%s'\n", name);
                    return r;
                }
            }
        }

        // 2. update.pak (managed directly by asita_ru.dll)
        std::string key(name);
        for (char& ch : key) {
            if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
            else if (ch == '/') ch = '\\';
        }
        char cachedPath[MAX_PATH * 2] = {0};
        if (ExtractUpdatePakToCache(key, cachedPath, sizeof(cachedPath))) {
            int savedErr = mem<int>(0x6b96e4);
            mem<int>(0x6b96e4) = 0;
            int r = g_origOpenPak(self, cachedPath);
            mem<int>(0x6b96e4) = savedErr;
            if (r) {
                Log("res.update_pak '%s'\n", name);
                return r;
            }
        }
    }
    return g_origOpenPak(self, name);
}

// ============================================================================
// 2. Proportional Text Renderer (shared by dialogue & native page history)
//    Verified offsets in asita.exe:
//      - HFONT inside font object:       self + 0xb8
//      - Dirty rect inside font object:  self + 0x60..0x6c
//      - Font menu ID base:              count + 90 (0x5a)
//      - Draw inner function:            0x405930 (7-byte prologue)
//      - Record:                         0x40a4b0
//      - Advance:                        0x40a110
//      - BeginLine:                      0x42a010
//      - ObserveClear:                   0x406830
//      - UniqueFont:                     0x421f40
// ============================================================================
static unsigned short g_pending = 0x8140;
static int g_previousAdvance = 0;
static int g_endX, g_endY;
static char g_dialogue[2048];

// The generic argument parser copies only 256 bytes. Opcode 9999 has
// one literal argument, already joined by the scenario loader.
static int __attribute__((fastcall)) ParseArgs(const char* src, int opcode) {
    if (opcode != 9999 || !src || !*src)
        return ((int (__stdcall *)(const char*))(g_base + 0x245c0))(src);
    size_t n = strlen(src);
    if (n >= sizeof g_dialogue) {
        Log("Dialogue too long: %u bytes\n", (unsigned)n);
        return 0;
    }
    memcpy(g_dialogue, src, n + 1);
    mem<char*>(0x6c33b8) = g_dialogue;
    return 1;
}

static bool InstallDialogueParser() {
    // Preserve the dispatcher's EAX (opcode) and EDI (argument count).
    const BYTE expected[] = {0x8b,0x4c,0x28,0x44,0x51,0x8b,0xcb,0xe8,0xec,0xfc,0xff,0xff,
                             0x8b,0xf8,0x8b,0x84,0x24,0x9c,6,0,0};
    if (memcmp(g_base + 0x248c8, expected, sizeof expected)) return false;
    BYTE code[] = {0x8b,0x4c,0x28,0x44,        // ecx = record->argument
                   0x8b,0x94,0x24,0x9c,6,0,0, // edx = opcode
                   0x52,0xe8,0,0,0,0,          // push edx, call ParseArgs
                   0x8b,0xf8,0x58,0x90};
    int rel = (int)((BYTE*)ParseArgs - (g_base + 0x248c8 + 17));
    memcpy(code + 13, &rel, 4);
    return PatchBytes(0x4248c8, code, sizeof code);
}
static constexpr int FontLimit = 1000;
static char g_fontNames[FontLimit][LF_FACESIZE];

typedef int (CALLBACK *FontEnumFn)(const LOGFONTA*, const TEXTMETRICA*, DWORD, LPARAM);
typedef int (__attribute__((thiscall)) *DrawFn)(void*, BYTE*, int, int, int, int, unsigned short, int, int, unsigned, unsigned, unsigned, void*);
typedef void (__cdecl *RecordFn)(unsigned short);
typedef int (__cdecl *LineFn)();
typedef void (__attribute__((fastcall)) *ClearFn)(void*);

static FontEnumFn g_origFontEnum = NULL;
static DrawFn g_origDraw = NULL;
static RecordFn g_origRecord = NULL;
static LineFn g_origLine = NULL;
static ClearFn g_origClear = NULL;

static int CALLBACK UniqueFont(const LOGFONTA* font, const TEXTMETRICA*, DWORD type, LPARAM) {
    if (!font || font->lfFaceName[0] == '@' || !(type & TRUETYPE_FONTTYPE)) return 1;
    int count = mem<int>(0x6ba9d8);
    if (count < 0 || count >= FontLimit) return 0;
    for (int i = 0; i < count; i++) {
        if (lstrcmpiA(g_fontNames[i], font->lfFaceName) == 0) return 1;
    }
    lstrcpynA(g_fontNames[count], font->lfFaceName, LF_FACESIZE);
    if (!AppendMenuA(mem<HMENU>(0x6ba9d4), MF_STRING, count + 90, g_fontNames[count])) return 0;
    mem<int>(0x6ba9d8) = count + 1;
    return 1;
}

// Both engine font factories request SHIFTJIS_CHARSET and FIXED_PITCH.
// Use the requested family even when it has no Japanese character set.
static HFONT WINAPI CreateGameFont(const LOGFONTA* src) {
    if (!src) return NULL;
    LOGFONTW lf = {};
    memcpy(&lf, src, offsetof(LOGFONTW, lfFaceName));
    MultiByteToWideChar(932, 0, src->lfFaceName, -1, lf.lfFaceName, LF_FACESIZE);
    lf.lfWidth = 0;
    lf.lfCharSet = RUSSIAN_CHARSET;
    lf.lfPitchAndFamily = DEFAULT_PITCH;
    return CreateFontIndirectW(&lf);
}

static WCHAR DecodeChar(unsigned short c) {
    if (c == 0x8140 || c == 0x8189) return L' ';
    char bytes[2] = { (char)(c >> 8), (char)c };
    WCHAR w = L'?';
    MultiByteToWideChar(932, 0, c > 255 ? bytes : bytes + 1, c > 255 ? 2 : 1, &w, 1);
    if (w >= 0xff01 && w <= 0xff5e) w -= 0xfee0;
    if (w == 0x3001) w = L',';
    if (w == 0x3002) w = L'.';
    if (w == 0x2010) w = L'-';
    if (w == 0x2015) w = 0x2014;
    return w;
}

struct Glyph {
    GLYPHMETRICS gm = {};
    TEXTMETRICW tm = {};
    std::vector<BYTE> pixels;
    int advance = 1;
    int stride = 0;
};

static bool GetGlyph(void* self, unsigned short c, Glyph& g, bool bitmap, bool choice = false) {
    HDC dc = CreateCompatibleDC(NULL);
    if (!dc) return false;
    HFONT font = *(HFONT*)((BYTE*)self + 0xb8);
    LOGFONTW lf = {};
    HFONT natural = NULL;
    if (GetObjectW(font, sizeof lf, &lf)) {
        // The choice rows are 36 px high. Reserve headroom for accents,
        // descenders and the outline even with a tall system typeface.
        if (choice) {
            // The font picker writes the active dialogue family here.
            const char* configured = (const char*)(g_base + 0x2ba98c);
            wchar_t family[LF_FACESIZE] = {};
            if (*configured && memchr(configured,0,LF_FACESIZE) &&
                MultiByteToWideChar(932,0,configured,-1,family,LF_FACESIZE)>0)
                lstrcpynW(lf.lfFaceName,family,LF_FACESIZE);
            lf.lfHeight = -21;
        }
        lf.lfWidth = 0;
        lf.lfPitchAndFamily = DEFAULT_PITCH;
        lf.lfCharSet = RUSSIAN_CHARSET;
        natural = CreateFontIndirectW(&lf);
    }
    HGDIOBJ old = SelectObject(dc, natural ? natural : font);
    MAT2 m = { {0, 1}, {0, 0}, {0, 0}, {0, 1} };
    WCHAR w = DecodeChar(c);
    WORD glyph = 0;
    HFONT fallback = NULL;
    if (GetGlyphIndicesW(dc, &w, 1, &glyph, GGI_MARK_NONEXISTING_GLYPHS) != GDI_ERROR &&
        glyph == 0xffff) {
        // Substitute only the missing glyph, keeping the chosen Russian face.
        lstrcpynW(lf.lfFaceName, w >= 0x3000 ? L"MS Gothic" : L"Arial", LF_FACESIZE);
        lf.lfCharSet = w >= 0x3000 ? SHIFTJIS_CHARSET : RUSSIAN_CHARSET;
        fallback = CreateFontIndirectW(&lf);
        if (fallback) SelectObject(dc, fallback);
    }
    SIZE extent = {};
    bool ok = GetTextMetricsW(dc, &g.tm) && GetTextExtentPoint32W(dc, &w, 1, &extent);
    DWORD size = GetGlyphOutlineW(dc, w, GGO_GRAY8_BITMAP, &g.gm, 0, NULL, &m);
    if (size == GDI_ERROR || size > 1024 * 1024) ok = false;
    if (ok) {
        g.advance = std::max(1, (int)g.gm.gmCellIncX);
        if (w == L' ') g.advance = std::max(1, (int)extent.cx);
        g.stride = (g.gm.gmBlackBoxX + 3) & ~3;
        if (bitmap && size) {
            g.pixels.resize(size);
            ok = GetGlyphOutlineW(dc, w, GGO_GRAY8_BITMAP, &g.gm, size, g.pixels.data(), &m) != GDI_ERROR;
        }
    }
    SelectObject(dc, old);
    if (fallback) DeleteObject(fallback);
    if (natural) DeleteObject(natural);
    DeleteDC(dc);
    return ok;
}

static int __cdecl BeginLine() {
    // A pause inside a sentence resumes at the previous glyph's origin.
    if (!mem<int>(0x6b5f08)) g_previousAdvance = 0;
    g_endX = -1;
    int result = g_origLine();
    if (g_endX >= 0) {
        // Both cursor blitters add 32 to X. Place the 32px sprite
        // just past the final visible character, before the trailing CR.
        int x = g_endX + 6, y = g_endY;
        if (x > 768 && y + mem<int>(0x44878c) <= 568) {
            x = mem<int>(0x448778);
            y += mem<int>(0x44878c);
        }
        mem<int>(0x6fdfa8) = std::min(768, x) - 32;
        mem<int>(0x6fdfac) = std::min(568, y);
    }
    return result;
}

static void __attribute__((fastcall)) ObserveClear(void* self, void*) {
    g_origClear(self);
}

static void __cdecl Record(unsigned short c) {
    g_pending = c;
}

static int __cdecl Advance() {
    if (g_pending == 0x8189 && mem<int>(0x6b5f14)) {
        g_origRecord(g_pending);
        g_previousAdvance = 0;
        return 1;
    }
    int step = mem<int>(0x448788);
    void* obj = mem<void*>(0x6b96f0);
    Glyph g;
    if (obj && GetGlyph(obj, g_pending, g, false)) step = g.advance;
    int& x = mem<int>(0x6b5f08);
    x += g_previousAdvance;
    g_previousAdvance = step;
    bool wrap = x > 0 && x + step > mem<int>(0x448780) - mem<int>(0x448778);
    // The engine records before testing the width. Start the history line
    // first so its first glyph isn't appended to the preceding line.
    if (wrap) {
        x = 0;
        ((void (__cdecl *)())(g_base + 0xa550))();
    }
    g_origRecord(g_pending);
    g_endX = mem<int>(0x448778) + x + step;
    g_endY = mem<int>(0x44877c) + mem<int>(0x6b5f0c) + (wrap ? mem<int>(0x44878c) : 0);
    return wrap ? 0 : 1;
}

namespace History {
// Native storage advances automatically after 40 codes. An explicit CR
// advances again, leaving an empty record if the line ended exactly at 40.
struct Block {
    WORD text[40];
    int page;
    char voice[64];
    BYTE active, padding[3];
};
static_assert(sizeof(Block) == 0x98, "history record layout");
struct Pen { int x, y; };

static const WORD* __attribute__((fastcall)) Next(const Block* block, Pen* pen, const WORD* current) {
    const WORD* next = current + 1;
    bool full = next == block->text + 40;
    if (full) {
        const Block* following = block + 1;
        next = block != &mem<Block>(0x691c98) && following->active == 1 &&
               following->page == block->page ? following->text : nullptr;
    }
    if (next && *next) {
        pen->x += mem<int>(0x448788);
        Glyph glyph;
        void* font = mem<void*>(0x6b96f0);
        if (font && GetGlyph(font, *next, glyph, false) &&
            pen->x + glyph.advance > mem<int>(0x448780)) {
            pen->x = mem<int>(0x448778);
            pen->y += mem<int>(0x44878c);
        }
    } else {
        pen->x = mem<int>(0x448778);
        pen->y += mem<int>(0x44878c);
        return nullptr;
    }
    // Let the outer loop pick up the next block and its voice metadata.
    return full ? nullptr : next;
}

static bool Install() {
    const BYTE init[] = {0x8b,0x0d,0x88,0x87,0x44,0};
    const BYTE indent[] = {0x8b,0x15,0x78,0x87,0x44,0,0x8d,0x3c,0x11};
    const BYTE newline[] = {0xe8,5,1,0xfe,0xff};
    if (memcmp(g_base+0xa64a,init,sizeof init) || memcmp(g_base+0xa66e,indent,sizeof indent) ||
        memcmp(g_base+0x2a446,newline,sizeof newline) ||
        mem<DWORD>(0x40a78f) != 0x87880d8b || mem<DWORD>(0x40a7ba) != 0xfeee8c0f ||
        mem<WORD>(0x40a7c5) != 0xe803) return false;

    // ESI = block, EDI/EBP = pen. Keep the engine's draw and voice buttons.
    BYTE loop[0x40a7c7 - 0x40a78f] = {
        0x55,0x57,0x89,0xe2,0x89,0xf1,       // Pen on stack, edx=&pen, ecx=block
        0xff,0x74,0x24,0x1c,                  // current ([original esp+14h])
        0xe8,0,0,0,0,0x5f,0x5d,              // Next, restore updated pen
        0x85,0xc0,0x89,0x44,0x24,0x14,       // test and store next
        0x0f,0x85,0,0,0,0,                   // jnz draw glyph
        0xa1,0x8c,0x87,0x44,0                // eax = line height for outer loop
    };
    int call = int((BYTE*)Next - (g_base+0xa78f+15));
    int back = 0x40a6ae - (0x40a78f+29);
    memcpy(loop+11,&call,4);
    memcpy(loop+25,&back,4);
    memset(loop+34,0x90,sizeof loop-34);
    const BYTE left[] = {0x8b,0x3d,0x78,0x87,0x44,0}; // initialize EDI once per page
    BYTE nop[sizeof indent];
    memset(nop,0x90,sizeof nop);
    return PatchBytes(0x40a64a,left,sizeof left) && PatchBytes(0x40a66e,nop,sizeof nop)
        && PatchBytes(0x40a78f,loop,sizeof loop)
        && PatchBytes(0x42a446,nop,sizeof newline); // handled in Advance
}
}

static bool Bounds(BYTE* dst, int pitch, int& w, int& h) {
    // Surface global pointers in asita.exe (skip dataPak 0x6b96ec)
    for (unsigned a = 0x6b96e8; a <= 0x6b9740; a += 4) {
        if (a == 0x6b96ec) continue;
        BYTE* obj = mem<BYTE*>(a);
        if (!obj) continue;
        MEMORY_BASIC_INFORMATION mb = {};
        if (!VirtualQuery(obj, &mb, sizeof mb) || mb.State != MEM_COMMIT ||
            (mb.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || (BYTE*)mb.BaseAddress + mb.RegionSize < obj + 0x78) continue;
        if (*(BYTE**)(obj + 0x30) == dst && *(int*)(obj + 0x64) == pitch) {
            w = *(int*)(obj + 0x5c);
            h = *(int*)(obj + 0x60);
            int bpp = *(int*)(obj + 0x74);
            int bytes = bpp / 8;
            return bytes > 0 && w > 0 && w <= pitch / bytes && h > 0 && h < 32768;
        }
    }
    return false;
}

// 8-argument TEXTOUT. Its native indexed blit has no coverage channel
// for the outline: non-zero samples replace the background completely.
// Accumulate fill coverage for the full row, then composite it once.
namespace Choice {
constexpr int X = 56, W = 688, H = 36;
static int row = -1;
static BYTE ink[H][W];
static void add(const Glyph& g, int x, int y, int left, int top) {
    if (x == X || row != y) {
        memset(ink, 0, sizeof ink);
        row = y;
    }
    if (g.pixels.empty()) return;
    for (unsigned j=0; j<g.gm.gmBlackBoxY; ++j) {
        int yy = top + int(j) - y;
        if (yy < 0 || yy >= H) continue;
        for (unsigned i=0; i<g.gm.gmBlackBoxX; ++i) {
            int xx = left + int(i) - X;
            if (xx < 0 || xx >= W) continue;
            unsigned a = g.pixels[j*g.stride+i];
            ink[yy][xx] = std::max(ink[yy][xx], BYTE(std::min(255u, (a*255+32)/64)));
        }
    }
}
static int at(int x,int y) {
    return x>=0 && x<W && y>=0 && y<H ? ink[y][x] : 0;
}
using Blit = void (__attribute__((thiscall)) *)(void*, BYTE*,int,int,int,int,int,int,int,
                                                const BYTE*,int,int,int,int,int,int);
static void __attribute__((fastcall)) compose(void* self,void*,BYTE* dst,int pitch,
    int dx,int dy,int width,int height,int sx,int sy,const BYTE* bg,int stride,
    int red,int green,int blue,int dim,int outline) {
    int y0 = row;
    row = -1;
    auto native = reinterpret_cast<Blit>(g_base + 0x76d0);
    if (y0 < 0 || !dst || !bg || dst==bg || width!=800 || height!=600 ||
        dx || dy || sx || sy || stride<width*4 || pitch<width*4 || !outline || dim) {
        native(self,dst,pitch,dx,dy,width,height,sx,sy,bg,stride,red,green,blue,dim,outline);
        return;
    }
    // Each state starts at Y=32, followed by 1 or 3 more lines.
    // The original full-screen blit would replace earlier outlines.
    if (y0==32) for (int i=0;i<height;++i)
        memcpy(dst+i*pitch,bg+i*stride,width*4);
    const int fill[3] = {blue&255,green&255,red&255};
    for (int y=0; y<H; ++y) for (int x=0; x<W; ++x) {
        // Circular dilation of the antialiased silhouette. The soft
        // offset shadow is underneath the border, never on top of ink.
        int edge=0, shade=0;
        for (int j=-2;j<=2;++j) for (int i=-2;i<=2;++i) {
            const int dist=i*i+j*j;
            const int weight=dist<=1 ? 255 : dist==2 ? 218 : dist==4 ? 85 : dist==5 ? 38 : 0;
            edge=std::max(edge,at(x+i,y+j)*weight);
            shade+=at(x+i-1,y+j-2);
        }
        int a=at(x,y);
        int opacity=(edge+127)/255;
        int transmission=(255-opacity)*(255-shade/70)/255;
        BYTE* out=dst+(y0+y)*pitch+(X+x)*4;
        const BYTE* src=bg+(y0+y)*stride+(X+x)*4;
        for (int k=0;k<3;++k) {
            int under=(src[k]*transmission+127)/255;
            out[k]=BYTE((fill[k]*a+under*(255-a)+127)/255);
        }
    }
}
static bool install() {
    // Only the eight-argument TEXTOUT call in this build of Asita.
    const BYTE expected[]={0xe8,0xe9,0x27,0xfe,0xff};
    if (memcmp(g_base+0x24ee2,expected,sizeof expected)) return false;
    int displacement=int((BYTE*)compose-(g_base+0x24ee7));
    return PatchBytes(0x424ee3,&displacement,sizeof displacement);
}
}

static int __attribute__((fastcall)) Draw(void* self, void*, BYTE* dst, int x, int y, int pitch, int bpp,
                                          unsigned short c, int clear, int mode,
                                          unsigned b, unsigned green, unsigned r, void* outline) {
    int w, h;
    if ((bpp != 32 && bpp != 8) || !dst || !Bounds(dst, pitch, w, h))
        return g_origDraw(self, dst, x, y, pitch, bpp, c, clear, mode, b, green, r, outline);
    Glyph g;
    // Scenario SELECT_PARAM rows, as opposed to the dialogue/history
    // masks and the music list. Only TEXTOUT uses this grid.
    BYTE* textMask = mem<BYTE*>(0x6b970c);
    const bool choice = bpp == 8 && mode == 1 && clear && outline &&
        textMask && dst == *(BYTE**)(textMask + 0x30) &&
        w == 800 && h == 600 && x >= 56 && y >= 32 && y <= 146 &&
        (y - 32) % 38 == 0;
    if (!GetGlyph(self, c, g, true, choice))
        return g_origDraw(self, dst, x, y, pitch, bpp, c, clear, mode, b, green, r, outline);
    int left = x + g.gm.gmptGlyphOrigin.x;
    int top = y + g.tm.tmAscent - g.gm.gmptGlyphOrigin.y;
    if (choice) {
        // The first glyph may have a negative bearing. Keep its stroke
        // inside the button. Keep two neighbouring outlines separate.
        left += 2;
        top += (36 - int(g.tm.tmHeight)) / 2;
        if (c != 0x8140 && c != 0x20)
            g.advance = std::max(g.advance + 1,
                int(g.gm.gmptGlyphOrigin.x) + int(g.gm.gmBlackBoxX) + 3);
        Choice::add(g,x,y,left,top);
    }
    mem<int>(0x448788) = g.advance;
    b &= 255; green &= 255; r &= 255;

    auto paint = [&](int px, int py, unsigned alpha, bool black) {
        if (px < 0 || py < 0 || px >= w || py >= h || !alpha) return;
        if (bpp == 8) {
            BYTE* p = dst + py * pitch + px;
            unsigned value = black ? 3 : std::max(4u, alpha * 255 / 256);
            *p = (BYTE)std::max((unsigned)*p, value);
            return;
        }
        BYTE* p = dst + py * pitch + px * 4;
        p[0] = black ? 0 : (BYTE)(b * alpha / 255);
        p[1] = black ? 0 : (BYTE)(green * alpha / 255);
        p[2] = black ? 0 : (BYTE)(r * alpha / 255);
        p[3] = (BYTE)std::max((unsigned)p[3], alpha);
    };

    for (int pass = outline ? 0 : 1; !g.pixels.empty() && pass < 2; pass++) {
        for (unsigned gy = 0; gy < g.gm.gmBlackBoxY; gy++) {
            for (unsigned gx = 0; gx < g.gm.gmBlackBoxX; gx++) {
                unsigned alpha = std::min(255u, (unsigned)g.pixels[gy * g.stride + gx] * 255 / 64);
                if (!pass) {
                    for (int dy = -1; dy <= 1; dy++)
                        for (int dx = -1; dx <= 1; dx++)
                            paint(left + gx + dx, top + gy + dy, alpha, true);
                } else {
                    paint(left + gx, top + gy, alpha, false);
                }
            }
        }
    }

    int* rect = (int*)((BYTE*)self + 0x60);
    rect[0] = std::max(0, left - 1);
    rect[1] = std::max(0, top - 1);
    rect[2] = std::min(w, std::max(left + (int)g.gm.gmBlackBoxX + 1, x + g.advance));
    rect[3] = std::min(h, top + (int)g.gm.gmBlackBoxY + 1);
    return 1;
}

// ============================================================================
// 3. Runtime Win32 UI Translator
// ============================================================================
struct TransEntry {
    const wchar_t* jp;
    const wchar_t* ru;
};

static const TransEntry g_Translations[] = {
    { L"ﾌｧｲﾙ(&F)", L"Файл(&F)" },
    { L"ｹﾞｰﾑ画面(&W)", L"Экран(&W)" },
    { L"ﾌｫﾝﾄ(&T)", L"Шрифт(&T)" },
    { L"フォント(&T)", L"Шрифт(&T)" },
    { L"設定(&C)", L"Настройки(&C)" },
    { L"画面表示", L"Экран" },
    { L"既読ﾒｯｾｰｼﾞｽｷｯﾌﾟ(&S)", L"Пропуск прочитанного(&S)" },
    { L"ﾒｯｾｰｼﾞｽｷｯﾌﾟ(&S)", L"Пропуск текста(&S)" },
    { L"ﾒｯｾｰｼﾞｽｷｯﾌﾟ停止(&S)", L"Остановить пропуск(&S)" },
    { L"ロード(&L)", L"Загрузить(&L)" },
    { L"セーブ(&S)", L"Сохранить(&S)" },
    { L"ひとつ前の選択肢に戻る", L"Назад к выбору" },
    { L"ﾀｲﾄﾙに戻る", L"В главное меню" },
    { L"シナリオ回想モードに戻る", L"В режим воспоминаний" },
    { L"ﾊﾞｰｼﾞｮﾝ情報", L"О программе" },
    { L"ｹﾞｰﾑの終了(&X)", L"Выход(&X)" },
    { L"フルスクリーン", L"Полный экран" },
    { L"ウィンドウ", L"Оконный режим" },
    { L"環境設定", L"Настройки" },
    { L"音声", L"Голос" },
    { L"効果音", L"Звуки" },
    { L"音楽", L"Музыка" },
    { L"自動送り", L"Авточтение" },
    { L"画面ｴﾌｪｸﾄ", L"Эффекты экрана" },
    { L"遅い", L"Медленно" },
    { L"通常", L"Обычно" },
    { L"速い", L"Быстро" },
    { L"瞬間", L"Мгновенно" },
    { L"OFF", L"Выкл" },
    { L"ON", L"Вкл" },
    { L"確認", L"Подтверждение" },
    { L"エラー", L"Ошибка" },
    { L"強制終了します", L"Принудительное завершение" },
    { L"終了してもよろしいですか？", L"Вы действительно хотите выйти?" },
    { L"タイトル画面に戻ってもよろしいですか？", L"Вернуться в главное меню?" },
    { L"ひとつ前の選択肢に戻ってもよろしいですか？", L"Вернуться к предыдущему выбору?" },
    { L"回想モードに戻ってもよろしいですか？", L"Вернуться в режим воспоминаний?" },
    { L"シナリオ回想モードに戻ってもよろしいですか？", L"Вернуться в режим воспоминаний?" },
    { L"ロードデータの読込に失敗", L"Ошибка загрузки данных сохранения." },
    { L"セーブデータの書込に失敗しました", L"Не удалось записать файл сохранения." },
    { L"環境設定保存ファイルが古いバージョンです。\n環境設定は初期化されます。",
      L"Файл настроек устарел.\nНастройки будут сброшены." },
    { L"表示速度", L"Скорость" },
    { L"フォント", L"Шрифт" },
    { L"サウンド", L"Звук" },
    { L"その他", L"Прочее" },
    { L"メッセージ表示速度", L"Скорость текста" },
    { L"既読メッセージを瞬間表示する", L"Мгновенный вывод прочитанного" },
    { L"既読メッセージはページ単位で瞬間表示する", L"Сразу показывать прочитанные страницы целиком" },
    { L"自動送り待ち時間", L"Пауза авточтения" },
    { L"画面切替速度", L"Скорость эффектов" },
    { L"遅く", L"Медленно" },
    { L"名前", L"Имя" },
    { L"太文字", L"Жирный" },
    { L"影付き文字", L"Тень" },
    { L"縁取り", L"Обводка" },
    { L"グラデーション", L"Градиент" },
    { L"リセット", L"Сброс" },
    { L"文字色", L"Цвет текста" },
    { L"フォント名", L"Шрифт" },
    { L"ムービーを再生する", L"Воспроизводить видео" },
    { L"BGM", L"Музыка" },
    { L"MAX", L"Макс" },
    { L"音声のON/OFF", L"Озвучка персонажей" },
    { L"ON/OFF", L"Вкл." },
    { L"早苗", L"Санаэ" },
    { L"冬香", L"Фуюка" },
    { L"倫", L"Рин" },
    { L"美里", L"Мисато" },
    { L"薫", L"Каору" },
    { L"水穂", L"Мидзухо" },
    { L"理佳", L"Рика" },
    { L"男性キャラ", L"Мужские голоса" },
    { L"効果音再生", L"Эффекты" },
    { L"ボイス再生", L"Озвучка" },
    { L"[Ctrl]キー押下時にメッセージスキップする", L"Пропуск текста по удержанию [Ctrl]" },
    { L"マウスホイールを利用する", L"Использовать колесо мыши" },
    { L"選択肢表示時にマウス位置を自動的合わせる", L"Наводить курсор на варианты выбора" },
    { L"ジョイスティックを利用する", L"Использовать геймпад" },
    { L"ジョイパッドの振動機能を利用する", L"Вибрация геймпада" },
    { L"MMXを利用する", L"Использовать MMX" },
    { L"DirectDrawを利用する", L"Использовать DirectDraw" },
    { L"非アクティブ時でもゲームの動作を続行する", L"Продолжать работу в фоновом окне" },
    { L"セーブ", L"Сохранение" },
    { L"ロード", L"Загрузка" },
    { L"セーブデータリスト", L"Список сохранений" },
    { L"ｷｬﾝｾﾙ", L"Отмена" },
    { L"キャンセル", L"Отмена" },
    { L"全ﾃﾞｰﾀ削除", L"Удалить всё" },
    { L"ロードしてもよろしいですか？", L"Загрузить это сохранение?" },
    { L"上書きしてもよろしいですか？", L"Перезаписать это сохранение?" },
    { L"削除", L"Удалить" },
    { L"上書き時に確認する", L"Подтверждать перезапись" },
    { L"最新セーブデータに自動的にカーソルが移動", L"Перемещать курсор к последнему сохранению" },
};

static constexpr int ID_SKIP_UNREAD = 23001;
static bool g_skipUnread = false;
static std::wstring g_iniPath;

// Only relax skip decisions. The engine still stores the actual read flag
// at 0x6fdf50 and uses it for instant display and the read log.
static bool SetSkipUnread(bool enabled) {
    struct Branch { unsigned va; WORD normal, all; };
    // Little-endian short branches, or two NOPs to fall through.
    static const Branch branches[] = {
        {0x4240c6, 0x3e75, 0x3eeb}, // keep menu skip on the next unread message
        {0x41eb7a, 0x0d75, 0x0deb}, // Ctrl key handling
        {0x4283a7, 0x1374, 0x9090}, // Ctrl during waits
        {0x42a189, 0x1874, 0x9090}, // Ctrl during character display
    };
    for (const auto& b : branches) {
        if (mem<WORD>(b.va) != (g_skipUnread ? b.all : b.normal)) return false;
    }
    if (enabled == g_skipUnread) return true;
    for (const auto& b : branches) {
        if (!PatchBytes(b.va, enabled ? &b.all : &b.normal, sizeof(WORD))) {
            for (const auto& prev : branches) {
                if (prev.va == b.va) break;
                PatchBytes(prev.va, g_skipUnread ? &prev.all : &prev.normal, sizeof(WORD));
            }
            return false;
        }
    }
    g_skipUnread = enabled;
    return true;
}

static const int g_TransCount = (int)(sizeof(g_Translations) / sizeof(g_Translations[0]));

static BOOL TranslateWideString(const wchar_t* src, wchar_t* dst, int dstCap) {
    if (!src || !src[0] || dstCap <= 1) return FALSE;
    for (int i = 0; i < g_TransCount; ++i) {
        if (wcscmp(src, g_Translations[i].jp) == 0) {
            const wchar_t* label = g_Translations[i].ru;
            if (g_skipUnread && !wcscmp(src, L"既読ﾒｯｾｰｼﾞｽｷｯﾌﾟ(&S)"))
                label = L"Пропуск всего текста(&S)";
            wcsncpy(dst, label, dstCap - 1);
            dst[dstCap - 1] = L'\0';
            return TRUE;
        }
    }
    return FALSE;
}

// Both DrawTextA calls in asita.exe are in the owner-drawn save list.
// Format the two rows here so existing save files remain byte-for-byte intact.
static int WINAPI DrawSaveRow(HDC dc, LPCSTR bytes, int len, LPRECT rect, UINT flags) {
    wchar_t text[512] = {}, formatted[560] = {};
    if (!MultiByteToWideChar(932, 0, bytes, len, text, 511))
        return DrawTextA(dc, bytes, len, rect, flags);
    int year, month, day, hour, minute, second;
    if (swscanf(text, L"%d年%d月%d日%d時%d分%d秒", &year, &month, &day, &hour, &minute, &second) == 6) {
        swprintf(formatted, 560, L"%02d.%02d.%04d   %02d:%02d:%02d",
                 day, month, year, hour, minute, second);
    } else {
        for (wchar_t* p = text; *p; ++p) {
            if (*p == 0x3000) *p = L' ';
            else if (*p >= 0xff01 && *p <= 0xff5e) *p -= 0xfee0;
        }
        wchar_t* end = nullptr;
        long slot = wcstol(text, &end, 10);
        if (end != text && *end == L':') {
            ++end;
            while (*end == L' ') ++end;
            swprintf(formatted, 560, L"%02ld.  %ls", slot, wcsstr(end, L"未使用") ? L"Пусто" : end);
        } else {
            lstrcpynW(formatted, text, 560);
        }
    }
    return DrawTextW(dc, formatted, -1, rect, (flags & ~DT_WORDBREAK) |
                     DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
}

static BOOL Cp932ToTranslatedW(const char* srcA, wchar_t* dstW, int dstCap) {
    if (!srcA || !srcA[0]) return FALSE;
    wchar_t wbuf[1024];
    int n = MultiByteToWideChar(932, 0, srcA, -1, wbuf, 1024);
    if (n <= 0) return FALSE;
    return TranslateWideString(wbuf, dstW, dstCap);
}

static void TranslateWindowText(HWND hWnd) {
    if (!hWnd || !IsWindow(hWnd)) return;
    wchar_t cur[1024];
    if (GetWindowTextW(hWnd, cur, 1024) <= 0) return;
    wchar_t tr[1024];
    if (TranslateWideString(cur, tr, 1024)) SetWindowTextW(hWnd, tr);
}

static void TranslateTabControl(HWND hTab) {
    if (!hTab || !IsWindow(hTab)) return;
    int count = (int)SendMessageW(hTab, TCM_GETITEMCOUNT, 0, 0);
    for (int i = 0; i < count; ++i) {
        wchar_t text[256] = {0};
        TCITEMW tci;
        ZeroMemory(&tci, sizeof(tci));
        tci.mask = TCIF_TEXT;
        tci.pszText = text;
        tci.cchTextMax = 256;
        if (SendMessageW(hTab, TCM_GETITEMW, (WPARAM)i, (LPARAM)&tci)) {
            wchar_t tr[256];
            if (TranslateWideString(text, tr, 256)) {
                tci.pszText = tr;
                SendMessageW(hTab, TCM_SETITEMW, (WPARAM)i, (LPARAM)&tci);
            }
        }
    }
}

static void TranslateComboBox(HWND hCb) {
    int count = (int)SendMessageW(hCb, CB_GETCOUNT, 0, 0);
    if (count <= 0) return;
    int sel = (int)SendMessageW(hCb, CB_GETCURSEL, 0, 0);
    BOOL anyChanged = FALSE;
    for (int i = 0; i < count; ++i) {
        wchar_t text[256] = {0};
        if (SendMessageW(hCb, CB_GETLBTEXTLEN, (WPARAM)i, 0) < 255) {
            SendMessageW(hCb, CB_GETLBTEXT, (WPARAM)i, (LPARAM)text);
            wchar_t tr[256];
            if (TranslateWideString(text, tr, 256)) {
                LRESULT itemData = SendMessageW(hCb, CB_GETITEMDATA, (WPARAM)i, 0);
                SendMessageW(hCb, CB_DELETESTRING, (WPARAM)i, 0);
                SendMessageW(hCb, CB_INSERTSTRING, (WPARAM)i, (LPARAM)tr);
                SendMessageW(hCb, CB_SETITEMDATA, (WPARAM)i, itemData);
                anyChanged = TRUE;
            }
        }
    }
    if (anyChanged && sel != CB_ERR) SendMessageW(hCb, CB_SETCURSEL, (WPARAM)sel, 0);
}

static BOOL CALLBACK EnumChildTranslateProc(HWND hChild, LPARAM) {
    wchar_t cls[64] = {0};
    GetClassNameW(hChild, cls, 64);
    {
        HFONT hFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
        if (hFont) SendMessageW(hChild, WM_SETFONT, (WPARAM)hFont, TRUE);
    }
    TranslateWindowText(hChild);
    if (_wcsicmp(cls, L"SysTabControl32") == 0) TranslateTabControl(hChild);
    else if (_wcsicmp(cls, L"ComboBox") == 0) TranslateComboBox(hChild);
    return TRUE;
}

static void AddSkipOption(HWND page) {
    if (GetDlgItem(page, ID_SKIP_UNREAD)) return;
    HWND anchor = GetDlgItem(page, 1009);
    if (!anchor) return;
    RECT r;
    GetWindowRect(anchor, &r);
    MapWindowPoints(NULL, page, (POINT*)&r, 2);
    int height = r.bottom - r.top;
    HWND box = CreateWindowExW(0, L"BUTTON", L"Пропускать непрочитанный текст",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX,
        r.left, r.top - height, r.right - r.left, height, page,
        (HMENU)ID_SKIP_UNREAD, GetModuleHandleW(NULL), NULL);
    if (!box) return;
    SendMessageW(box, WM_SETFONT, SendMessageW(anchor, WM_GETFONT, 0, 0), TRUE);
    SendMessageW(box, BM_SETCHECK, g_skipUnread ? BST_CHECKED : BST_UNCHECKED, 0);
}

static BOOL CALLBACK FindSkipOption(HWND child, LPARAM data) {
    if (GetDlgCtrlID(child) != ID_SKIP_UNREAD) return TRUE;
    *reinterpret_cast<HWND*>(data) = child;
    return FALSE;
}

static void SaveSkipOption(HWND dialog) {
    HWND box = NULL;
    EnumChildWindows(dialog, FindSkipOption, (LPARAM)&box);
    if (!box) return;
    bool enabled = SendMessageW(box, BM_GETCHECK, 0, 0) == BST_CHECKED;
    if (enabled == g_skipUnread) return;
    if (!SetSkipUnread(enabled)) {
        MessageBoxW(dialog, L"Не удалось изменить режим пропуска.", L"Настройки", MB_ICONERROR);
        return;
    }
    if (!WritePrivateProfileStringW(L"Text", L"SkipUnread", enabled ? L"1" : L"0", g_iniPath.c_str()))
        MessageBoxW(dialog, L"Не удалось записать asita_ru.ini. Настройка действует до выхода из игры.",
                    L"Настройки", MB_ICONWARNING);

    // Menu state 2 is reserved for scenes where skipping is locked.
    HMENU menu = mem<HMENU>(0x6ba9c8);
    if (!IsMenu(menu) || mem<int>(0x6ba9dc) == 2) return;
    if (!mem<int>(0x6fdf50) && mem<int>(0x6fdf4c)) {
        auto setMenuState = reinterpret_cast<void (__cdecl*)(int)>(&mem<BYTE>(0x421bf0));
        setMenuState(enabled ? 0 : 1);
        if (!enabled) mem<int>(0x44c160) = 1;
    }
    if (mem<int>(0x44c160)) {
        ModifyMenuW(menu, 3, MF_BYCOMMAND | MF_STRING | (GetMenuState(menu, 3, MF_BYCOMMAND) & MF_DISABLED),
                    3, enabled ? L"Пропуск всего текста(&S)" : L"Пропуск прочитанного(&S)");
        DrawMenuBar(mem<HWND>(0x705d60));
    }
}

static void FitSettingsPage(HWND page) {
    RECT client;
    GetClientRect(page, &client);
    // Horizontal positions in the original dialog units, preserving native Y and DPI.
    auto place = [&](HWND h, int x, int width, int units) {
        RECT r;
        GetWindowRect(h, &r);
        MapWindowPoints(NULL, page, (POINT*)&r, 2);
        SetWindowPos(h, NULL, MulDiv(client.right, x, units), r.top,
                     MulDiv(client.right, width, units), r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    };
    bool speed = GetDlgItem(page, 1004) && GetDlgItem(page, 1005) && GetDlgItem(page, 1006);
    if (speed) AddSkipOption(page);
    bool sound = GetDlgItem(page, 1024) && GetDlgItem(page, 1039);
    bool font = GetDlgItem(page, 1036) && GetDlgItem(page, 1011);
    if (!speed && !sound && !font) return;
    for (HWND h = GetWindow(page, GW_CHILD); h; h = GetWindow(h, GW_HWNDNEXT)) {
        int id = GetDlgCtrlID(h);
        wchar_t label[128] = {};
        GetWindowTextW(h, label, 128);
        if (speed) {
            if (id >= 1004 && id <= 1006) place(h, 105, 85, 234);
            else if (!wcscmp(label, L"Медленно")) place(h, 71, 34, 234);
            else if (!wcscmp(label, L"Быстро") || !wcscmp(label, L"Мгновенно"))
                place(h, 191, 42, 234);
            else if (id == -1 || id == 65535) place(h, 5, 65, 234);
        } else if (sound) {
            if (id == 1024) {
                SendMessageW(h, CB_SETDROPPEDWIDTH, MulDiv(client.right, 96, 232), 0);
                if (!GetPropW(h, L"AsitaVoiceWidth")) {
                    RECT drop;
                    if (SendMessageW(h, CB_GETDROPPEDCONTROLRECT, 0, (LPARAM)&drop)) {
                        SetWindowPos(h, NULL, 0, 0, MulDiv(client.right, 78, 232),
                                     drop.bottom - drop.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                        SetPropW(h, L"AsitaVoiceWidth", (HANDLE)1);
                    }
                }
            } else if (id == 1025) place(h, 106, 35, 232);
            else if (!wcscmp(label, L"Макс")) place(h, 211, 20, 232);
        } else if (!wcscmp(label, L"Цвет текста")) place(h, 55, 42, 233);
    }
}

static void TranslateDialogTree(HWND hDlg) {
    if (!hDlg || !IsWindow(hDlg)) return;
    TranslateWindowText(hDlg);
    EnumChildWindows(hDlg, EnumChildTranslateProc, 0);
    FitSettingsPage(hDlg);
}

static BOOL TranslateMenuRecursive(HMENU hMenu) {
    if (!hMenu || !IsMenu(hMenu)) return FALSE;
    BOOL changed = FALSE;
    int count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; ++i) {
        wchar_t text[256] = {0};
        if (GetMenuStringW(hMenu, (UINT)i, text, 256, MF_BYPOSITION) > 0) {
            wchar_t tr[256];
            if (TranslateWideString(text, tr, 256)) {
                MENUITEMINFOW mii;
                ZeroMemory(&mii, sizeof(mii));
                mii.cbSize = sizeof(mii);
                mii.fMask = MIIM_STRING;
                mii.dwTypeData = tr;
                if (SetMenuItemInfoW(hMenu, (UINT)i, TRUE, &mii)) changed = TRUE;
            }
        }
        HMENU hSub = GetSubMenu(hMenu, i);
        if (hSub && TranslateMenuRecursive(hSub)) changed = TRUE;
    }
    return changed;
}

typedef BOOL (WINAPI *PFN_AppendMenuA)(HMENU, UINT, UINT_PTR, LPCSTR);
typedef BOOL (WINAPI *PFN_ModifyMenuA)(HMENU, UINT, UINT, UINT_PTR, LPCSTR);
typedef BOOL (WINAPI *PFN_SetWindowTextA)(HWND, LPCSTR);
typedef BOOL (WINAPI *PFN_SetDlgItemTextA)(HWND, int, LPCSTR);
typedef LRESULT (WINAPI *PFN_SendMessageA)(HWND, UINT, WPARAM, LPARAM);
typedef LRESULT (WINAPI *PFN_SendDlgItemMessageA)(HWND, int, UINT, WPARAM, LPARAM);
typedef int (WINAPI *PFN_MessageBoxA)(HWND, LPCSTR, LPCSTR, UINT);

static PFN_AppendMenuA         Real_AppendMenuA = NULL;
static PFN_ModifyMenuA         Real_ModifyMenuA = NULL;
static PFN_SetWindowTextA      Real_SetWindowTextA = NULL;
static PFN_SetDlgItemTextA     Real_SetDlgItemTextA = NULL;
static PFN_SendMessageA        Real_SendMessageA = NULL;
static PFN_SendDlgItemMessageA Real_SendDlgItemMessageA = NULL;
static PFN_MessageBoxA         Real_MessageBoxA = NULL;

static BOOL WINAPI Hook_AppendMenuA(HMENU hMenu, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem) {
    if (!(uFlags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)) && lpNewItem) {
        wchar_t tr[512];
        if (Cp932ToTranslatedW(lpNewItem, tr, 512)) return AppendMenuW(hMenu, uFlags, uIDNewItem, tr);
    }
    return Real_AppendMenuA ? Real_AppendMenuA(hMenu, uFlags, uIDNewItem, lpNewItem) : AppendMenuA(hMenu, uFlags, uIDNewItem, lpNewItem);
}

static BOOL WINAPI Hook_ModifyMenuA(HMENU hMenu, UINT uPosition, UINT uFlags, UINT_PTR uIDNewItem, LPCSTR lpNewItem) {
    if (!(uFlags & (MF_BITMAP | MF_OWNERDRAW | MF_SEPARATOR)) && lpNewItem) {
        wchar_t tr[512];
        if (Cp932ToTranslatedW(lpNewItem, tr, 512)) return ModifyMenuW(hMenu, uPosition, uFlags, uIDNewItem, tr);
    }
    return Real_ModifyMenuA ? Real_ModifyMenuA(hMenu, uPosition, uFlags, uIDNewItem, lpNewItem) : ModifyMenuA(hMenu, uPosition, uFlags, uIDNewItem, lpNewItem);
}

static BOOL WINAPI Hook_SetWindowTextA(HWND hWnd, LPCSTR lpString) {
    wchar_t tr[1024];
    if (Cp932ToTranslatedW(lpString, tr, 1024)) return SetWindowTextW(hWnd, tr);
    return Real_SetWindowTextA ? Real_SetWindowTextA(hWnd, lpString) : SetWindowTextA(hWnd, lpString);
}

static BOOL WINAPI Hook_SetDlgItemTextA(HWND hDlg, int nIDDlgItem, LPCSTR lpString) {
    wchar_t tr[1024];
    if (Cp932ToTranslatedW(lpString, tr, 1024)) return SetDlgItemTextW(hDlg, nIDDlgItem, tr);
    return Real_SetDlgItemTextA ? Real_SetDlgItemTextA(hDlg, nIDDlgItem, lpString) : SetDlgItemTextA(hDlg, nIDDlgItem, lpString);
}

static LRESULT WINAPI Hook_SendMessageA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam) {
    if ((Msg == CB_ADDSTRING || Msg == CB_INSERTSTRING || Msg == LB_ADDSTRING || Msg == LB_INSERTSTRING || Msg == WM_SETTEXT) && lParam) {
        wchar_t tr[1024];
        if (Cp932ToTranslatedW((LPCSTR)lParam, tr, 1024)) return SendMessageW(hWnd, Msg, wParam, (LPARAM)tr);
    }
    return Real_SendMessageA ? Real_SendMessageA(hWnd, Msg, wParam, lParam) : SendMessageA(hWnd, Msg, wParam, lParam);
}

static LRESULT WINAPI Hook_SendDlgItemMessageA(HWND hDlg, int nIDDlgItem, UINT Msg, WPARAM wParam, LPARAM lParam) {
    if ((Msg == CB_ADDSTRING || Msg == CB_INSERTSTRING || Msg == LB_ADDSTRING || Msg == LB_INSERTSTRING || Msg == WM_SETTEXT) && lParam) {
        wchar_t tr[1024];
        if (Cp932ToTranslatedW((LPCSTR)lParam, tr, 1024)) return SendDlgItemMessageW(hDlg, nIDDlgItem, Msg, wParam, (LPARAM)tr);
    }
    return Real_SendDlgItemMessageA ? Real_SendDlgItemMessageA(hDlg, nIDDlgItem, Msg, wParam, lParam) : SendDlgItemMessageA(hDlg, nIDDlgItem, Msg, wParam, lParam);
}

static int WINAPI Hook_MessageBoxA(HWND hWnd, LPCSTR lpText, LPCSTR lpCaption, UINT uType) {
    wchar_t trText[1024], trCap[256];
    BOOL hasT = Cp932ToTranslatedW(lpText, trText, 1024);
    BOOL hasC = Cp932ToTranslatedW(lpCaption, trCap, 256);
    if (hasT || hasC) {
        if (!hasT) { if (lpText) MultiByteToWideChar(932, 0, lpText, -1, trText, 1024); else trText[0] = L'\0'; }
        if (!hasC) { if (lpCaption) MultiByteToWideChar(932, 0, lpCaption, -1, trCap, 256); else trCap[0] = L'\0'; }
        return MessageBoxW(hWnd, lpText ? trText : NULL, lpCaption ? trCap : NULL, uType);
    }
    return Real_MessageBoxA ? Real_MessageBoxA(hWnd, lpText, lpCaption, uType) : MessageBoxA(hWnd, lpText, lpCaption, uType);
}

static void* HookIAT(HMODULE hMod, const char* targetDll, const char* funcName, void* newFunc) {
    if (!hMod) return NULL;
    BYTE* pBase = (BYTE*)hMod;
    IMAGE_DOS_HEADER* pDos = (IMAGE_DOS_HEADER*)pBase;
    if (pDos->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    IMAGE_NT_HEADERS* pNt = (IMAGE_NT_HEADERS*)(pBase + pDos->e_lfanew);
    if (pNt->Signature != IMAGE_NT_SIGNATURE) return NULL;
    IMAGE_DATA_DIRECTORY* pDataDir = &pNt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!pDataDir->VirtualAddress || !pDataDir->Size) return NULL;
    IMAGE_IMPORT_DESCRIPTOR* pImport = (IMAGE_IMPORT_DESCRIPTOR*)(pBase + pDataDir->VirtualAddress);
    for (; pImport->Name; pImport++) {
        char* modName = (char*)(pBase + pImport->Name);
        if (_stricmp(modName, targetDll) == 0) {
            IMAGE_THUNK_DATA* pThunk = (IMAGE_THUNK_DATA*)(pBase + pImport->FirstThunk);
            IMAGE_THUNK_DATA* pOrigThunk = pImport->OriginalFirstThunk ?
                (IMAGE_THUNK_DATA*)(pBase + pImport->OriginalFirstThunk) : pThunk;
            for (; pOrigThunk->u1.AddressOfData; pOrigThunk++, pThunk++) {
                if (!(pOrigThunk->u1.Ordinal & IMAGE_ORDINAL_FLAG)) {
                    IMAGE_IMPORT_BY_NAME* pName = (IMAGE_IMPORT_BY_NAME*)(pBase + pOrigThunk->u1.AddressOfData);
                    if (strcmp((char*)pName->Name, funcName) == 0) {
                        void* prev = (void*)pThunk->u1.Function;
                        if (prev == newFunc) return prev;
                        DWORD oldProtect;
                        if (!VirtualProtect(&pThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProtect)) return NULL;
                        InterlockedExchange((volatile LONG*)&pThunk->u1.Function, (LONG)newFunc);
                        VirtualProtect(&pThunk->u1.Function, sizeof(void*), oldProtect, &oldProtect);
                        return prev;
                    }
                }
            }
        }
    }
    return NULL;
}

static constexpr UINT ID_FONT_PICKER_CMD = 0x7F01;
static constexpr UINT ID_FP_SEARCH       = 1001;
static constexpr UINT ID_FP_LIST         = 1002;
static constexpr UINT ID_FP_PREVIEW      = 1003;
static constexpr UINT ID_FP_OK           = IDOK;
static constexpr UINT ID_FP_CANCEL       = IDCANCEL;
static constexpr unsigned FONT_MENU_PTR_VA = 0x6ba9d4;
static constexpr unsigned FONT_COUNT_VA    = 0x6ba9d8;
static constexpr int FONT_ID_BASE          = 90;

struct FontPickerState {
    HWND hOwner = NULL;
    HWND hSearch = NULL;
    HWND hList = NULL;
    HWND hPreview = NULL;
    HFONT hPreviewFont = NULL;
    int selectedIdx = -1;
    bool accepted = false;
    bool done = false;
};

static FontPickerState* g_fp = NULL;
static HWND g_subclassedMain = NULL;
static WNDPROC g_origMainWndProc = NULL;
static HMENU g_detachedFontMenu = NULL;

static void FpUpdatePreview(FontPickerState* st) {
    int sel = (int)SendMessageW(st->hList, LB_GETCURSEL, 0, 0);
    if (sel == LB_ERR) return;
    int idx = (int)SendMessageW(st->hList, LB_GETITEMDATA, (WPARAM)sel, 0);
    int count = mem<int>(FONT_COUNT_VA);
    if (idx < 0 || idx >= count) return;
    wchar_t wface[LF_FACESIZE] = {0};
    MultiByteToWideChar(932, 0, g_fontNames[idx], -1, wface, LF_FACESIZE);
    HFONT nf = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                           RUSSIAN_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, wface);
    if (nf) {
        if (st->hPreviewFont) DeleteObject(st->hPreviewFont);
        st->hPreviewFont = nf;
        SendMessageW(st->hPreview, WM_SETFONT, (WPARAM)nf, TRUE);
    }
    InvalidateRect(st->hPreview, NULL, TRUE);
}

static void FpPopulateList(FontPickerState* st, const wchar_t* filter, int preselectIdx) {
    SendMessageW(st->hList, WM_SETREDRAW, FALSE, 0);
    SendMessageW(st->hList, LB_RESETCONTENT, 0, 0);
    wchar_t fltLow[128] = {0};
    if (filter && filter[0]) {
        wcsncpy(fltLow, filter, 127);
        CharLowerW(fltLow);
    }
    int count = mem<int>(FONT_COUNT_VA);
    if (count > FontLimit) count = FontLimit;
    int selectPos = -1;
    for (int i = 0; i < count; ++i) {
        wchar_t wface[LF_FACESIZE] = {0};
        MultiByteToWideChar(932, 0, g_fontNames[i], -1, wface, LF_FACESIZE);
        if (fltLow[0]) {
            wchar_t low[LF_FACESIZE] = {0};
            wcsncpy(low, wface, LF_FACESIZE - 1);
            CharLowerW(low);
            if (!wcsstr(low, fltLow)) continue;
        }
        int pos = (int)SendMessageW(st->hList, LB_ADDSTRING, 0, (LPARAM)wface);
        if (pos >= 0) {
            SendMessageW(st->hList, LB_SETITEMDATA, (WPARAM)pos, (LPARAM)i);
            if (i == preselectIdx) selectPos = pos;
        }
    }
    if (selectPos < 0 && SendMessageW(st->hList, LB_GETCOUNT, 0, 0) > 0) selectPos = 0;
    if (selectPos >= 0) SendMessageW(st->hList, LB_SETCURSEL, (WPARAM)selectPos, 0);
    SendMessageW(st->hList, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(st->hList, NULL, TRUE);
    FpUpdatePreview(st);
}

static LRESULT CALLBACK FontPickerWndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    FontPickerState* st = g_fp;
    switch (msg) {
        case WM_COMMAND: {
            UINT id = LOWORD(wParam);
            UINT code = HIWORD(wParam);
            if (st && id == ID_FP_SEARCH && code == EN_CHANGE) {
                wchar_t buf[128] = {0};
                GetWindowTextW(st->hSearch, buf, 128);
                int curSel = (int)SendMessageW(st->hList, LB_GETCURSEL, 0, 0);
                int curIdx = (curSel != LB_ERR) ? (int)SendMessageW(st->hList, LB_GETITEMDATA, (WPARAM)curSel, 0) : -1;
                FpPopulateList(st, buf, curIdx);
                return 0;
            }
            if (st && id == ID_FP_LIST && code == LBN_SELCHANGE) {
                FpUpdatePreview(st);
                return 0;
            }
            if (st && ((id == ID_FP_LIST && code == LBN_DBLCLK) || id == ID_FP_OK)) {
                int sel = (int)SendMessageW(st->hList, LB_GETCURSEL, 0, 0);
                if (sel != LB_ERR) {
                    st->selectedIdx = (int)SendMessageW(st->hList, LB_GETITEMDATA, (WPARAM)sel, 0);
                    st->accepted = true;
                }
                st->done = true;
                DestroyWindow(hWnd);
                return 0;
            }
            if (st && id == ID_FP_CANCEL) {
                st->done = true;
                DestroyWindow(hWnd);
                return 0;
            }
            break;
        }
        case WM_CLOSE:
            if (st) st->done = true;
            DestroyWindow(hWnd);
            return 0;
        case WM_DESTROY:
            if (st && st->hPreviewFont) {
                DeleteObject(st->hPreviewFont);
                st->hPreviewFont = NULL;
            }
            return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

static void ShowFontPicker(HWND hOwner) {
    if (g_fp) return;
    static bool clsReg = false;
    const wchar_t* clsName = L"MtsFontPickerWnd";
    if (!clsReg) {
        WNDCLASSW wc = {};
        wc.lpfnWndProc = FontPickerWndProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = clsName;
        if (!RegisterClassW(&wc)) return;
        clsReg = true;
    }

    int curChecked = -1;
    HMENU hFontMenu = g_detachedFontMenu ? g_detachedFontMenu : mem<HMENU>(FONT_MENU_PTR_VA);
    int count = mem<int>(FONT_COUNT_VA);
    if (hFontMenu && IsMenu(hFontMenu)) {
        for (int i = 0; i < count && i < FontLimit; ++i) {
            UINT state = GetMenuState(hFontMenu, (UINT)(i + FONT_ID_BASE), MF_BYCOMMAND);
            if (state != (UINT)-1 && (state & MF_CHECKED)) {
                curChecked = i;
                break;
            }
        }
    }

    for (int i = 0; i < count && i < FontLimit; ++i) {
        if (!lstrcmpiA(g_fontNames[i], (const char*)(g_base + 0x2ba98c))) {
            curChecked = i;
            break;
        }
    }
    int dlgW = 360, dlgH = 445;
    RECT rc = {};
    if (hOwner && GetWindowRect(hOwner, &rc)) {
        int x = rc.left + ((rc.right - rc.left) - dlgW) / 2;
        int y = rc.top + ((rc.bottom - rc.top) - dlgH) / 2;
        rc.left = x; rc.top = y;
    } else {
        rc.left = (GetSystemMetrics(SM_CXSCREEN) - dlgW) / 2;
        rc.top  = (GetSystemMetrics(SM_CYSCREEN) - dlgH) / 2;
    }

    FontPickerState st;
    st.hOwner = hOwner;
    g_fp = &st;

    HWND hDlg = CreateWindowExW(
        WS_EX_DLGMODALFRAME, clsName, L"Выбор шрифта",
        WS_POPUP | WS_CAPTION | WS_SYSMENU,
        rc.left, rc.top, dlgW, dlgH,
        hOwner, NULL, GetModuleHandleW(NULL), NULL);
    if (!hDlg) { g_fp = NULL; return; }

    HFONT uiFont = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    auto setUi = [&](HWND h) { if (h && uiFont) SendMessageW(h, WM_SETFONT, (WPARAM)uiFont, FALSE); };

    HWND hLbl = CreateWindowExW(0, L"STATIC", L"Поиск шрифта:",
                                WS_CHILD | WS_VISIBLE, 12, 10, 328, 18, hDlg, NULL, NULL, NULL);
    st.hSearch = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                                 12, 30, 328, 24, hDlg, (HMENU)(UINT_PTR)ID_FP_SEARCH, NULL, NULL);
    st.hList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", NULL,
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                               12, 62, 328, 260, hDlg, (HMENU)(UINT_PTR)ID_FP_LIST, NULL, NULL);
    st.hPreview = CreateWindowExW(WS_EX_CLIENTEDGE, L"STATIC", L"АаБбВвЁё «Привет!» AaBb 123",
                                  WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
                                  12, 330, 328, 38, hDlg, (HMENU)(UINT_PTR)ID_FP_PREVIEW, NULL, NULL);
    HWND hOk = CreateWindowExW(0, L"BUTTON", L"Применить",
                               WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
                               154, 376, 90, 26, hDlg, (HMENU)(UINT_PTR)ID_FP_OK, NULL, NULL);
    HWND hCancel = CreateWindowExW(0, L"BUTTON", L"Отмена",
                                   WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
                                   250, 376, 90, 26, hDlg, (HMENU)(UINT_PTR)ID_FP_CANCEL, NULL, NULL);
    setUi(hLbl); setUi(st.hSearch); setUi(st.hList); setUi(st.hPreview); setUi(hOk); setUi(hCancel);

    FpPopulateList(&st, L"", curChecked);

    if (hOwner) EnableWindow(hOwner, FALSE);
    ShowWindow(hDlg, SW_SHOW);
    UpdateWindow(hDlg);
    SetFocus(st.hList);

    MSG msg;
    while (!st.done && GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (msg.message == WM_KEYDOWN) {
            if (msg.wParam == VK_ESCAPE) {
                PostMessageW(hDlg, WM_COMMAND, ID_FP_CANCEL, 0);
                continue;
            }
            if (msg.wParam == VK_RETURN) {
                PostMessageW(hDlg, WM_COMMAND, ID_FP_OK, 0);
                continue;
            }
        }
        if (!IsDialogMessageW(hDlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    if (hOwner) {
        EnableWindow(hOwner, TRUE);
        SetActiveWindow(hOwner);
    }
    bool accepted = st.accepted;
    int chosenIdx = st.selectedIdx;
    g_fp = NULL;

    if (accepted && chosenIdx >= 0 && chosenIdx < FontLimit && hOwner) {
        PostMessageW(hOwner, WM_COMMAND, MAKEWPARAM((WORD)(chosenIdx + FONT_ID_BASE), 0), 0);
    }
}

static LRESULT CALLBACK MainWndSubclassProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_COMMAND && LOWORD(wParam) == ID_FONT_PICKER_CMD) {
        ShowFontPicker(hWnd);
        return 0;
    }
    return CallWindowProcA(g_origMainWndProc, hWnd, msg, wParam, lParam);
}

static void PatchFontMenuBarItem(HWND hWnd) {
    HMENU hMenu = GetMenu(hWnd);
    if (!hMenu) return;
    if (g_subclassedMain != hWnd) {
        WNDPROC prev = (WNDPROC)SetWindowLongA(hWnd, GWL_WNDPROC, (LONG)MainWndSubclassProc);
        if (prev && prev != MainWndSubclassProc) {
            g_origMainWndProc = prev;
            g_subclassedMain = hWnd;
        }
    }
    HMENU hEngineFontMenu = mem<HMENU>(FONT_MENU_PTR_VA);
    if (!hEngineFontMenu) return;
    int count = GetMenuItemCount(hMenu);
    for (int i = 0; i < count; ++i) {
        HMENU sub = GetSubMenu(hMenu, i);
        if (sub == hEngineFontMenu) {
            g_detachedFontMenu = sub;
            RemoveMenu(hMenu, (UINT)i, MF_BYPOSITION);
            InsertMenuW(hMenu, (UINT)i, MF_BYPOSITION | MF_STRING, ID_FONT_PICKER_CMD, L"Шрифт(&T)");
            DrawMenuBar(hWnd);
            Log("Scrollable font picker hooked into menu bar (pos=%d)\n", i);
            break;
        }
    }
}

static HHOOK g_hCallWndHook = NULL;

static LRESULT CALLBACK CallWndProcHook(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode >= 0 && lParam) {
        const CWPSTRUCT* cwp = (const CWPSTRUCT*)lParam;
        if (cwp->message == WM_COMMAND && LOWORD(cwp->wParam) == IDOK && GetDlgItem(cwp->hwnd, 1008)) {
            SaveSkipOption(cwp->hwnd);
        } else if (cwp->message == WM_INITDIALOG || cwp->message == WM_SHOWWINDOW) {
            wchar_t cls[64] = {0};
            GetClassNameW(cwp->hwnd, cls, 64);
            if (_wcsicmp(cls, L"#32770") == 0) TranslateDialogTree(cwp->hwnd);
        } else if (cwp->message == WM_INITMENU || cwp->message == WM_INITMENUPOPUP) {
            TranslateMenuRecursive((HMENU)cwp->wParam);
        } else if (cwp->message == WM_ACTIVATE && LOWORD(cwp->wParam) != WA_INACTIVE) {
            HMENU hMenu = GetMenu(cwp->hwnd);
            if (hMenu) {
                PatchFontMenuBarItem(cwp->hwnd);
                if (TranslateMenuRecursive(hMenu)) DrawMenuBar(cwp->hwnd);
            }
        }
    }
    return CallNextHookEx(g_hCallWndHook, nCode, wParam, lParam);
}

// ============================================================================
// 4. Runtime Patches for asita.exe
// ============================================================================
static bool InstallVoiceTrigger() {
    // #VOICE sets the pending filename, cleared at 0x42a7c6. Translated
    // quotes (EE FC) don't match either Japanese opening quote.
    constexpr unsigned start = 0x429802;
    const BYTE expected[] = {
        0xa1,0x68,0x21,0x6c,0, 0x83,0xc4,8, 0x66,0x3d,0x81,0x75,
        0xc7,5,0x98,0xdf,0x6f,0,0x68,0x21,0x6c,0,
        0x89,0x2d,0x2c,0x97,0x6b,0,
        0x74,0x0a, 0x66,0x3d,0x81,0x77, 0x0f,0x85,0x93,0,0,0
    };
    if (memcmp(&mem<BYTE>(start), expected, sizeof expected)) return false;
    BYTE code[sizeof expected];
    memcpy(code, expected, sizeof code);
    // Keep both MOV stores (they preserve flags) and the native playback
    // checks. Skip to 0x4298bd only when the filename is empty.
    const BYTE check[] = {0x83,0xc4,8, 0x80,0x3d,0xa0,0x74,0x6b,0,0, 0x90,0x90};
    memcpy(code, check, sizeof check);
    memset(code + (0x42981e - start), 0x90, 6);
    code[0x429825 - start] = 0x84; // JNE -> JE
    return PatchBytes(start, code, sizeof code);
}

static void ApplyRuntimeExePatches() {
    if (!InstallVoiceTrigger()) Log("ERROR: voice trigger patch failed\n");
    else Log("Voice trigger installed\n");
    // 1. Default font name (0x4481e0 -> "MS Gothic")
    char fontBuf[16] = {};
    lstrcpynA(fontBuf, "MS Gothic", 16);
    PatchBytes(0x4481e0, fontBuf, sizeof(fontBuf));

    // 2. Quote indent (0x42a1b8: 0x81 0x77 -> 0x81 0x67)
    const BYTE indent[2] = { 0x81, 0x67 };
    PatchBytes(0x42a1b8, indent, sizeof(indent));

    // 3. Font menu: allow proportional fonts & DEFAULT_CHARSET
    const BYTE nops2[2] = { 0x90, 0x90 };
    PatchBytes(0x421f5d, nops2, 2);
    const BYTE defCharset = DEFAULT_CHARSET;
    PatchBytes(0x421fd5, &defCharset, 1);

    // 4. Redirect settings dialog font list pointer to our 1000-entry table
    uintptr_t tablePtr = (uintptr_t)g_fontNames;
    PatchBytes(0x41ca79, &tablePtr, 4);

    Log("Runtime EXE patches applied (font, quote indent, proportional fonts)\n");
}

static void Init() {
    HMODULE hExe = GetModuleHandleW(NULL);
    g_base = (BYTE*)hExe;

    GetModuleFileNameW(NULL, g_exeDir, MAX_PATH);
    wchar_t* slash = wcsrchr(g_exeDir, L'\\');
    if (slash) *slash = L'\0';

    wchar_t logPath[MAX_PATH] = {0};
    _snwprintf(logPath, MAX_PATH - 1, L"%ls\\asita_ru.log", g_exeDir);
    g_logFile = _wfopen(logPath, L"w");
    Log("asita_ru.dll initialized (base=%p)\n", g_base);

    // Verify expected asita.exe (2003-05-18) 32-bit binary signatures
    if (mem<WORD>(0x400000) != 0x5a4d ||
        mem<DWORD>(0x405930) != 0x8b0cec83 || mem<BYTE>(0x405934) != 0x44 ||
        mem<BYTE>(0x40a4b0) != 0x57 ||
        mem<DWORD>(0x42a010) != 0x6fdf98a1 || mem<BYTE>(0x42a014) != 0 ||
        mem<WORD>(0x421f5d) != 0x3b74 || mem<BYTE>(0x421fd5) != 0x80 ||
        mem<DWORD>(0x421f40) != 0x0c24448b || mem<BYTE>(0x421f44) != 0x56 ||
        mem<DWORD>(0x406830) != 0x8b57c18b || mem<WORD>(0x406834) != 0x3078 ||
        mem<DWORD>(0x41ca79) != 0x6b9790 ||
        mem<DWORD>(0x40aa40) != 0x0424448b || mem<WORD>(0x40aa44) != 0xec81) {
        Log("ERROR: Unsupported asita.exe signature; hooks disabled\n");
        return;
    }

    InitializeCriticalSection(&g_pakLock);
    g_pakLockInit = true;

    g_iniPath = std::wstring(g_exeDir) + L"\\asita_ru.ini";
    if (!SetSkipUnread(GetPrivateProfileIntW(L"Text", L"SkipUnread", 0, g_iniPath.c_str()) == 1))
        Log("Skip mode signature mismatch or patch failure\n");
    ApplyRuntimeExePatches();
    if (!HookIAT(hExe, "USER32.dll", "DrawTextA", (void*)DrawSaveRow))
        Log("ERROR: save list hook unavailable\n");
    if (!HookIAT(hExe, "GDI32.dll", "CreateFontIndirectA", (void*)CreateGameFont))
        Log("ERROR: game font hook unavailable\n");

    if (!Choice::install()) Log("Native choice compositor retained\n");
    bool ok = InstallDialogueParser()
           && History::Install()
           && Jump(0x405930, (void*)Draw, 7, (void**)&g_origDraw)
           && Jump(0x40a4b0, (void*)Record, 5, (void**)&g_origRecord)
           && Jump(0x40a110, (void*)Advance, 5, NULL)
           && Jump(0x42a010, (void*)BeginLine, 5, (void**)&g_origLine)
           && Jump(0x406830, (void*)ObserveClear, 6, (void**)&g_origClear)
           && Jump(0x421f40, (void*)UniqueFont, 5, (void**)&g_origFontEnum)
           && Jump(0x40aa40, (void*)HookOpenPak, 10, (void**)&g_origOpenPak);

    Log("Engine & patch loader hooks: %s\n", ok ? "OK" : "FAILED");

    Real_AppendMenuA         = (PFN_AppendMenuA)HookIAT(hExe, "USER32.dll", "AppendMenuA", (void*)Hook_AppendMenuA);
    Real_ModifyMenuA         = (PFN_ModifyMenuA)HookIAT(hExe, "USER32.dll", "ModifyMenuA", (void*)Hook_ModifyMenuA);
    Real_SetWindowTextA      = (PFN_SetWindowTextA)HookIAT(hExe, "USER32.dll", "SetWindowTextA", (void*)Hook_SetWindowTextA);
    Real_SetDlgItemTextA     = (PFN_SetDlgItemTextA)HookIAT(hExe, "USER32.dll", "SetDlgItemTextA", (void*)Hook_SetDlgItemTextA);
    Real_SendMessageA        = (PFN_SendMessageA)HookIAT(hExe, "USER32.dll", "SendMessageA", (void*)Hook_SendMessageA);
    Real_SendDlgItemMessageA = (PFN_SendDlgItemMessageA)HookIAT(hExe, "USER32.dll", "SendDlgItemMessageA", (void*)Hook_SendDlgItemMessageA);
    Real_MessageBoxA         = (PFN_MessageBoxA)HookIAT(hExe, "USER32.dll", "MessageBoxA", (void*)Hook_MessageBoxA);

    if (!g_hCallWndHook) {
        g_hCallWndHook = SetWindowsHookExW(WH_CALLWNDPROC, CallWndProcHook, NULL, GetCurrentThreadId());
    }
    Log("UI translation hooks installed (CallWndProc=%p)\n", g_hCallWndHook);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        Init();
    } else if (fdwReason == DLL_PROCESS_DETACH) {
        if (g_hCallWndHook) {
            UnhookWindowsHookEx(g_hCallWndHook);
            g_hCallWndHook = NULL;
        }
        if (g_updPakFile != INVALID_HANDLE_VALUE) {
            CloseHandle(g_updPakFile);
            g_updPakFile = INVALID_HANDLE_VALUE;
        }
        if (g_pakLockInit) {
            DeleteCriticalSection(&g_pakLock);
            g_pakLockInit = false;
        }
        if (g_logFile) {
            fclose(g_logFile);
            g_logFile = NULL;
        }
    }
    return TRUE;
}
