// yabgu_win.c
// https://github.com/kyzenia
//
// Yabgu's window on Windows, made with Windows' own controls, so yabgu.exe
// is one file with nothing next to it. (Linux uses yabgu_gui.c, made with
// GTK 4.) It looks and works like the GTK window:
//   - choose a file (or drop it on the window, or on yabgu.exe)
//   - seed and key fields that hide what you type (the eye button shows it)
//   - Encrypt and Decrypt, which run on a worker thread, with a progress bar
//     and a Cancel button
// The new file goes next to the original (encrypting adds ".yabgu",
// decrypting takes it off), and the original is deleted once the new file
// is safely on the disk. The cipher itself is in yabgu_core.c.
//
// Safety choices:
//   - Nothing goes over the network.
//   - The seed and key can't be copied out of their fields while hidden. A
//     seed or key copied once shown is kept out of clipboard history (Win+V)
//     and cloud sync, and cleared from the clipboard after 30 seconds (and
//     when Yabgu closes) unless something else was copied since.
//   - The fields keep no undo copy of what was typed before.
//   - Every copy of the seed and key that Yabgu itself makes is wiped before
//     it's freed. (The fields' own memory belongs to Windows.)
//   - The file dialog doesn't add the file to Windows' recent files.
//   - Error messages never depend on whether the seed or key is right.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601        // Windows 7 headers; newer calls are looked up at run time
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <process.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "yabgu_core.h"

#define CLEAR_SECONDS 30
#define WIDE2(s) L##s
#define WIDE(s) WIDE2(s)

#define SEED_HELP L"The seed must be a whole number of up to 4,000 digits, with an optional minus sign."
#define KEY_HELP L"The key must be numbers with single dots between them, like 987.1.242 " \
                 L"(up to 256 numbers of up to 18 digits)."

enum {
    ID_CHOOSE = 101, ID_SEED_LABEL, ID_SEED, ID_SEED_EYE, ID_KEY_LABEL, ID_KEY, ID_KEY_EYE,
    ID_ENCRYPT, ID_DECRYPT, ID_CANCEL, ID_NAME, ID_INFO, ID_STATUS, ID_NOTE,
};
enum { IDM_ABOUT = 0x0010 };                 // in the window's system menu
enum { TIMER_PROGRESS = 1, TIMER_CLEAR = 2 };
#define WM_JOB_DONE (WM_APP + 1)

/* ---------- GDI+, for smooth rounded shapes (part of every Windows) ---------- */

typedef float REAL;
typedef struct {
    UINT32 version;
    void *debugCallback;
    BOOL noBackgroundThread, noExternalCodecs;
} GdiplusStartupInput;
// GDI+ isn't linked in: its functions are looked up in Windows' own copy
// (see loadSystemDlls), so a gdiplus.dll planted next to the .exe, say in
// Downloads, is never loaded.
#define GDIPLUS_FUNCTIONS(X) \
    X(int, GdiplusStartup, (ULONG_PTR *token, const GdiplusStartupInput *input, void *output)) \
    X(void, GdiplusShutdown, (ULONG_PTR token)) \
    X(int, GdipCreateFromHDC, (HDC dc, void **graphics)) \
    X(int, GdipDeleteGraphics, (void *graphics)) \
    X(int, GdipSetSmoothingMode, (void *graphics, int mode)) \
    X(int, GdipSetPixelOffsetMode, (void *graphics, int mode)) \
    X(int, GdipCreatePath, (int fillMode, void **path)) \
    X(int, GdipDeletePath, (void *path)) \
    X(int, GdipStartPathFigure, (void *path)) \
    X(int, GdipClosePathFigure, (void *path)) \
    X(int, GdipAddPathArc, (void *path, REAL x, REAL y, REAL w, REAL h, REAL start, REAL sweep)) \
    X(int, GdipAddPathLine, (void *path, REAL x1, REAL y1, REAL x2, REAL y2)) \
    X(int, GdipAddPathBezier, (void *path, REAL x1, REAL y1, REAL x2, REAL y2, REAL x3, REAL y3, REAL x4, REAL y4)) \
    X(int, GdipCreateSolidFill, (DWORD argb, void **brush)) \
    X(int, GdipDeleteBrush, (void *brush)) \
    X(int, GdipFillPath, (void *graphics, void *brush, void *path)) \
    X(int, GdipFillEllipse, (void *graphics, void *brush, REAL x, REAL y, REAL w, REAL h)) \
    X(int, GdipCreatePen1, (DWORD argb, REAL width, int unit, void **pen)) \
    X(int, GdipDeletePen, (void *pen)) \
    X(int, GdipSetPenDashStyle, (void *pen, int style)) \
    X(int, GdipSetPenLineJoin, (void *pen, int join)) \
    X(int, GdipSetPenStartCap, (void *pen, int cap)) \
    X(int, GdipSetPenEndCap, (void *pen, int cap)) \
    X(int, GdipDrawPath, (void *graphics, void *pen, void *path)) \

#define DECLARE(ret, name, args) typedef ret(WINAPI *name##Fn) args; static name##Fn p##name;
GDIPLUS_FUNCTIONS(DECLARE)
#undef DECLARE
#define GdiplusStartup pGdiplusStartup
#define GdiplusShutdown pGdiplusShutdown
#define GdipCreateFromHDC pGdipCreateFromHDC
#define GdipDeleteGraphics pGdipDeleteGraphics
#define GdipSetSmoothingMode pGdipSetSmoothingMode
#define GdipSetPixelOffsetMode pGdipSetPixelOffsetMode
#define GdipCreatePath pGdipCreatePath
#define GdipDeletePath pGdipDeletePath
#define GdipStartPathFigure pGdipStartPathFigure
#define GdipClosePathFigure pGdipClosePathFigure
#define GdipAddPathArc pGdipAddPathArc
#define GdipAddPathLine pGdipAddPathLine
#define GdipAddPathBezier pGdipAddPathBezier
#define GdipCreateSolidFill pGdipCreateSolidFill
#define GdipDeleteBrush pGdipDeleteBrush
#define GdipFillPath pGdipFillPath
#define GdipFillEllipse pGdipFillEllipse
#define GdipCreatePen1 pGdipCreatePen1
#define GdipDeletePen pGdipDeletePen
#define GdipSetPenDashStyle pGdipSetPenDashStyle
#define GdipSetPenLineJoin pGdipSetPenLineJoin
#define GdipSetPenStartCap pGdipSetPenStartCap
#define GdipSetPenEndCap pGdipSetPenEndCap
#define GdipDrawPath pGdipDrawPath
#define SMOOTHING_ANTIALIAS 4
#define PIXEL_OFFSET_HALF 4
#define UNIT_PIXEL 2
#define DASH_DASH 1
#define JOIN_ROUND 2
#define CAP_ROUND 2

/* ---------- Windows DLLs that aren't linked in ---------- */

// Windows looks for the DLLs a program is linked to in the program's own
// folder first. For most system DLLs it doesn't (they're "known DLLs"), but
// for GDI+, dwmapi and uxtheme it does, so a file with one of those names
// left next to the .exe (in Downloads, say) would run inside the app. So
// they aren't linked in: they're loaded by their full path in System32.
static HMODULE systemDll(const wchar_t *name) {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (n == 0 || n + 1 + wcslen(name) >= MAX_PATH) return NULL;
    path[n] = L'\\';
    wcscpy(path + n + 1, name);
    return LoadLibraryW(path);
}

typedef HRESULT(WINAPI *DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT(WINAPI *SetWindowThemeFn)(HWND, LPCWSTR, LPCWSTR);
static DwmSetWindowAttributeFn dwmSetWindowAttribute;      // NULL if missing: no dark title bar
static SetWindowThemeFn setWindowTheme;                    // NULL if missing: light scroll bar

// Returns 0 if GDI+ is missing (it's part of every Windows since XP).
static int loadSystemDlls(void) {
    // Anything loaded later by name (by Windows itself too) comes from
    // System32 only, never from the program's folder or the current one.
    typedef BOOL(WINAPI * SetDefaultDllDirectoriesFn)(DWORD);
    SetDefaultDllDirectoriesFn setDirs = (SetDefaultDllDirectoriesFn)(void *)GetProcAddress(
        GetModuleHandleW(L"kernel32.dll"), "SetDefaultDllDirectories");
    if (setDirs) setDirs(0x00000800);       // LOAD_LIBRARY_SEARCH_SYSTEM32
    SetDllDirectoryW(L"");

    HMODULE dwm = systemDll(L"dwmapi.dll"), theme = systemDll(L"uxtheme.dll");
    if (dwm) dwmSetWindowAttribute = (DwmSetWindowAttributeFn)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    if (theme) setWindowTheme = (SetWindowThemeFn)(void *)GetProcAddress(theme, "SetWindowTheme");
    HMODULE gdiplus = systemDll(L"gdiplus.dll");
    if (!gdiplus) return 0;
#define LOOK_UP(ret, name, args) \
    if (!(p##name = (name##Fn)(void *)GetProcAddress(gdiplus, #name))) return 0;
    GDIPLUS_FUNCTIONS(LOOK_UP)
#undef LOOK_UP
    return 1;
}

/* ---------- colors: Bilge's steel gray, in a light and a dark set ---------- */

typedef struct {
    COLORREF bg, field, border, text, dim;
    COLORREF button, buttonHover, buttonPressed;
    COLORREF primary, primaryHover, primaryPressed, onPrimary;
    COLORREF tonal, tonalHover, tonalPressed, onTonal;
    COLORREF disabled, onDisabled, error, good, focus, dropBorder, dropActive, track;
} Theme;

static const Theme LIGHT = {
    RGB(0xF6, 0xF7, 0xF8), RGB(0xFF, 0xFF, 0xFF), RGB(0xC4, 0xCA, 0xCE), RGB(0x1D, 0x21, 0x24), RGB(0x5F, 0x68, 0x6D),
    RGB(0xE6, 0xE9, 0xEB), RGB(0xDC, 0xE0, 0xE3), RGB(0xD0, 0xD5, 0xD9),
    RGB(0x53, 0x60, 0x68), RGB(0x5E, 0x6B, 0x73), RGB(0x47, 0x54, 0x5C), RGB(0xFF, 0xFF, 0xFF),
    RGB(0xDC, 0xE4, 0xE9), RGB(0xD2, 0xDA, 0xDF), RGB(0xC6, 0xCE, 0xD3), RGB(0x40, 0x48, 0x4C),
    RGB(0xEB, 0xED, 0xEE), RGB(0xA3, 0xA9, 0xAD), RGB(0xBA, 0x1A, 0x1A), RGB(0x53, 0x60, 0x68),
    RGB(0x53, 0x60, 0x68), RGB(0xA9, 0xB0, 0xB5), RGB(0xE6, 0xEA, 0xEC), RGB(0xDC, 0xE1, 0xE4),
};

static const Theme DARK = {
    RGB(0x1E, 0x21, 0x23), RGB(0x2A, 0x2E, 0x31), RGB(0x4A, 0x52, 0x57), RGB(0xE1, 0xE4, 0xE6), RGB(0xA3, 0xAC, 0xB1),
    RGB(0x33, 0x39, 0x3C), RGB(0x3C, 0x43, 0x46), RGB(0x46, 0x4D, 0x51),
    RGB(0xBA, 0xC9, 0xD1), RGB(0xC6, 0xD3, 0xDA), RGB(0xA9, 0xB8, 0xC0), RGB(0x25, 0x32, 0x39),
    RGB(0x40, 0x48, 0x4C), RGB(0x4A, 0x52, 0x56), RGB(0x36, 0x3E, 0x42), RGB(0xDC, 0xE4, 0xE9),
    RGB(0x2A, 0x2F, 0x31), RGB(0x6B, 0x73, 0x77), RGB(0xFF, 0xB4, 0xAB), RGB(0xBA, 0xC9, 0xD1),
    RGB(0xBA, 0xC9, 0xD1), RGB(0x5A, 0x62, 0x67), RGB(0x2B, 0x31, 0x34), RGB(0x3A, 0x41, 0x45),
};

/* ---------- state ---------- */

typedef enum { NOTE, GOOD, BAD } Tone;

// One Encrypt or Decrypt, handed to the worker thread.
typedef struct {
    wchar_t *in, *out;              // the files, for messages
    char *in8, *out8;               // the same, in UTF-8 for the engine
    char *seed, *key;               // copies, wiped by jobFree()
    int decrypt;
    YabguResult result;
    int error, deleteError;
    volatile LONG stage, permille, cancel;   // shared with the worker thread
    HWND window;
} Job;

typedef struct {
    HWND window, choose, name, info, seedLabel, seed, seedEye, keyLabel, key, keyEye;
    HWND encrypt, decrypt, cancel, status, note;
    HWND hover;                     // the button under the mouse
    wchar_t *path;                  // the chosen file, or NULL
    Job *running;
    HANDLE thread;
    int closeWhenDone;
    UINT dpi;
    int dark;
    Theme c;
    HBRUSH bgBrush, fieldBrush;
    HFONT font, bold, small;
    HICON bigIcon, smallIcon, fileIcon;
    int seedShown, keyShown, seedError, keyError, seedFocus, keyFocus;
    Tone tone;
    int pulse;                      // the moving block while stretching
    wchar_t progressText[96];
    int permille, stretching;
    int copied;                     // a seed or key Yabgu put on the clipboard
    DWORD copiedSeq;
    RECT drop, icon, seedFrame, keyFrame, progress;
    ULONG_PTR gdiplus;
} App;

static App app;

/* ---------- small helpers ---------- */

static int S(int v) { return MulDiv(v, (int)app.dpi, 96); }

static DWORD argb(COLORREF c) {
    return 0xFF000000u | ((DWORD)GetRValue(c) << 16) | ((DWORD)GetGValue(c) << 8) | GetBValue(c);
}

static void wipe(void *p, size_t n) { if (p && n) yabgu_wipe(p, n); }

static void wipeFree(char *s) {
    if (!s) return;
    wipe(s, strlen(s));
    free(s);
}

static void wipeFreeW(wchar_t *s) {
    if (!s) return;
    wipe(s, wcslen(s) * sizeof(wchar_t));
    free(s);
}

static char *toUtf8(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    if (n <= 0) return NULL;
    char *s = malloc((size_t)n);
    if (s && WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL) <= 0) {
        free(s);
        s = NULL;
    }
    return s;
}

static wchar_t *fromUtf8(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = malloc((size_t)n * sizeof(wchar_t));
    if (w && MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n) <= 0) {
        free(w);
        w = NULL;
    }
    return w;
}

static wchar_t *copyW(const wchar_t *s) {
    size_t n = (wcslen(s) + 1) * sizeof(wchar_t);
    wchar_t *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

// The text of a control, in a new buffer (wipe it when done).
static int readingOwnText;      // see WM_GETTEXT in the fields' window procedure

static wchar_t *textOf(HWND control) {
    readingOwnText = 1;
    int n = GetWindowTextLengthW(control);
    wchar_t *w = calloc((size_t)n + 1, sizeof(wchar_t));
    if (w) GetWindowTextW(control, w, n + 1);
    readingOwnText = 0;
    return w;
}

static const wchar_t *nameOf(const wchar_t *path) { return PathFindFileNameW(path); }

static int isYabguFile(const wchar_t *path) {
    size_t len = wcslen(path), sfx = wcslen(WIDE(YABGU_SUFFIX));
    return len > sfx && wcscmp(path + len - sfx, WIDE(YABGU_SUFFIX)) == 0;
}

static int exists(const wchar_t *path) { return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES; }

static UINT dpiOf(HWND window) {
    typedef UINT(WINAPI * GetDpiForWindowFn)(HWND);
    static GetDpiForWindowFn fn;
    static int looked;
    if (!looked) {
        looked = 1;
        fn = (GetDpiForWindowFn)(void *)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    }
    if (fn && window) return fn(window);
    HDC dc = GetDC(NULL);
    UINT dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    return dpi;
}

// Windows' "app mode": light or dark.
static int systemDark(void) {
    DWORD value = 1, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &value, &size) != ERROR_SUCCESS)
        return 0;
    return value == 0;
}

static int textWidth(HFONT font, const wchar_t *text) {
    HDC dc = GetDC(app.window);
    HFONT old = SelectObject(dc, font);
    RECT r = {0, 0, 0, 0};
    DrawTextW(dc, text, -1, &r, DT_CALCRECT | DT_SINGLELINE);
    SelectObject(dc, old);
    ReleaseDC(app.window, dc);
    return r.right;
}

static int lineHeight(HFONT font) {
    HDC dc = GetDC(app.window);
    HFONT old = SelectObject(dc, font);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(app.window, dc);
    return tm.tmHeight;
}

// How tall a control's text is when wrapped to width.
static int wrappedHeight(HWND control, HFONT font, int width) {
    wchar_t *text = textOf(control);
    HDC dc = GetDC(app.window);
    HFONT old = SelectObject(dc, font);
    RECT r = {0, 0, width, 0};
    DrawTextW(dc, text && *text ? text : L" ", -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX | DT_EDITCONTROL);
    SelectObject(dc, old);
    ReleaseDC(app.window, dc);
    free(text);
    return r.bottom;
}

/* ---------- drawing ---------- */

static void *roundedPath(REAL x, REAL y, REAL w, REAL h, REAL r) {
    void *path = NULL;
    GdipCreatePath(0, &path);
    REAL d = 2 * r;
    if (d > w) d = w;
    if (d > h) d = h;
    GdipAddPathArc(path, x, y, d, d, 180, 90);
    GdipAddPathArc(path, x + w - d, y, d, d, 270, 90);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0, 90);
    GdipAddPathArc(path, x, y + h - d, d, d, 90, 90);
    GdipClosePathFigure(path);
    return path;
}

static void *smooth(HDC dc) {
    void *g = NULL;
    GdipCreateFromHDC(dc, &g);
    GdipSetSmoothingMode(g, SMOOTHING_ANTIALIAS);
    GdipSetPixelOffsetMode(g, PIXEL_OFFSET_HALF);
    return g;
}

static void fillRounded(void *g, RECT r, int radius, COLORREF color) {
    void *path = roundedPath((REAL)r.left, (REAL)r.top, (REAL)(r.right - r.left), (REAL)(r.bottom - r.top), (REAL)radius);
    void *brush = NULL;
    GdipCreateSolidFill(argb(color), &brush);
    GdipFillPath(g, brush, path);
    GdipDeleteBrush(brush);
    GdipDeletePath(path);
}

// An outline whose outer edge is r.
static void strokeRounded(void *g, RECT r, int radius, REAL width, COLORREF color, int dashed) {
    REAL half = width / 2;
    void *path = roundedPath(r.left + half, r.top + half, r.right - r.left - width, r.bottom - r.top - width, radius - half);
    void *pen = NULL;
    GdipCreatePen1(argb(color), width, UNIT_PIXEL, &pen);
    if (dashed) GdipSetPenDashStyle(pen, DASH_DASH);
    GdipDrawPath(g, pen, path);
    GdipDeletePen(pen);
    GdipDeletePath(path);
}

static void *roundPen(COLORREF color, REAL width) {
    void *pen = NULL;
    GdipCreatePen1(argb(color), width, UNIT_PIXEL, &pen);
    GdipSetPenLineJoin(pen, JOIN_ROUND);
    GdipSetPenStartCap(pen, CAP_ROUND);
    GdipSetPenEndCap(pen, CAP_ROUND);
    return pen;
}

// A plain document outline (a file that isn't Yabgu's, or no file yet).
static void drawDocument(void *g, RECT r, COLORREF color) {
    REAL s = (REAL)(r.right - r.left), x = (REAL)r.left, y = (REAL)r.top;
    REAL left = x + s * 0.22f, right = x + s * 0.78f, top = y + s * 0.08f, bottom = y + s * 0.92f, fold = s * 0.2f;
    void *pen = roundPen(color, s * 0.075f);
    void *path = NULL;
    GdipCreatePath(0, &path);
    GdipAddPathLine(path, left, top, right - fold, top);
    GdipAddPathLine(path, right - fold, top, right, top + fold);
    GdipAddPathLine(path, right, top + fold, right, bottom);
    GdipAddPathLine(path, right, bottom, left, bottom);
    GdipClosePathFigure(path);
    GdipStartPathFigure(path);
    GdipAddPathLine(path, right - fold, top, right - fold, top + fold);
    GdipAddPathLine(path, right - fold, top + fold, right, top + fold);
    GdipDrawPath(g, pen, path);
    GdipDeletePath(path);
    GdipDeletePen(pen);
}

// The eye on the seed and key fields; crossed out while the text is shown.
static void drawEye(void *g, RECT r, COLORREF color, int crossed) {
    REAL cx = (r.left + r.right) / 2.0f, cy = (r.top + r.bottom) / 2.0f, s = (REAL)S(18);
    void *pen = roundPen(color, (REAL)S(15) / 10);
    void *path = NULL;
    GdipCreatePath(0, &path);
    GdipAddPathBezier(path, cx - s * 0.47f, cy, cx - s * 0.22f, cy - s * 0.4f, cx + s * 0.22f, cy - s * 0.4f, cx + s * 0.47f, cy);
    GdipAddPathBezier(path, cx + s * 0.47f, cy, cx + s * 0.22f, cy + s * 0.4f, cx - s * 0.22f, cy + s * 0.4f, cx - s * 0.47f, cy);
    GdipClosePathFigure(path);
    GdipDrawPath(g, pen, path);
    void *brush = NULL;
    GdipCreateSolidFill(argb(color), &brush);
    REAL p = s * 0.15f;
    GdipFillEllipse(g, brush, cx - p, cy - p, 2 * p, 2 * p);
    GdipDeleteBrush(brush);
    if (crossed) {
        GdipDeletePath(path);
        GdipCreatePath(0, &path);
        GdipAddPathLine(path, cx - s * 0.42f, cy + s * 0.42f, cx + s * 0.42f, cy - s * 0.42f);
        GdipDrawPath(g, pen, path);
    }
    GdipDeletePath(path);
    GdipDeletePen(pen);
}

typedef struct {
    HDC dc, target;
    HBITMAP bitmap, old;
    RECT r;
} Buffer;

static void bufferStart(Buffer *b, HDC target, RECT r) {
    b->target = target;
    b->r = r;
    b->dc = CreateCompatibleDC(target);
    b->bitmap = CreateCompatibleBitmap(target, r.right - r.left, r.bottom - r.top);
    b->old = SelectObject(b->dc, b->bitmap);
    SetWindowOrgEx(b->dc, r.left, r.top, NULL);
}

static void bufferEnd(Buffer *b) {
    SetWindowOrgEx(b->dc, 0, 0, NULL);
    BitBlt(b->target, b->r.left, b->r.top, b->r.right - b->r.left, b->r.bottom - b->r.top, b->dc, 0, 0, SRCCOPY);
    SelectObject(b->dc, b->old);
    DeleteObject(b->bitmap);
    DeleteDC(b->dc);
}

static void paintWindow(HDC target) {
    RECT client;
    GetClientRect(app.window, &client);
    Buffer b;
    bufferStart(&b, target, client);
    HDC dc = b.dc;
    FillRect(dc, &client, app.bgBrush);
    void *g = smooth(dc);

    // The drop area, with the file's icon.
    strokeRounded(g, app.drop, S(12), (REAL)S(2), app.c.dropBorder, 1);
    if (app.path && isYabguFile(app.path) && app.fileIcon) {
        DrawIconEx(dc, app.icon.left, app.icon.top, app.fileIcon, app.icon.right - app.icon.left,
                   app.icon.bottom - app.icon.top, 0, NULL, DI_NORMAL);
    } else {
        drawDocument(g, app.icon, app.c.dim);
    }

    // The seed and key fields' frames (the text boxes sit inside).
    RECT *frames[] = {&app.seedFrame, &app.keyFrame};
    int focus[] = {app.seedFocus, app.keyFocus}, error[] = {app.seedError, app.keyError};
    int enabled = !app.running;
    for (int i = 0; i < 2; i++) {
        fillRounded(g, *frames[i], S(6), enabled ? app.c.field : app.c.disabled);
        if (error[i]) strokeRounded(g, *frames[i], S(6), (REAL)S(2), app.c.error, 0);
        else if (focus[i]) strokeRounded(g, *frames[i], S(6), (REAL)S(2), app.c.focus, 0);
        else strokeRounded(g, *frames[i], S(6), (REAL)S(1), app.c.border, 0);
    }

    // The progress bar, while a job runs: its words above, the bar below.
    if (app.running) {
        RECT bar = app.progress;
        bar.top = bar.bottom - S(6);
        bar.bottom = bar.top + S(6);
        fillRounded(g, bar, S(3), app.c.track);
        RECT fill = bar;
        int width = bar.right - bar.left;
        if (app.stretching) {
            int block = width / 4, travel = width - block;
            int step = app.pulse % 40, at = step < 20 ? step : 40 - step;
            fill.left = bar.left + travel * at / 20;
            fill.right = fill.left + block;
        } else {
            fill.right = bar.left + width * app.permille / 1000;
        }
        if (fill.right - fill.left >= S(6)) fillRounded(g, fill, S(3), app.c.primary);
        GdipDeleteGraphics(g);
        g = NULL;
        RECT words = app.progress;
        words.bottom = bar.top - S(2);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, app.c.dim);
        HFONT old = SelectObject(dc, app.small);
        DrawTextW(dc, app.progressText, -1, &words, DT_CENTER | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(dc, old);
    }
    if (g) GdipDeleteGraphics(g);
    bufferEnd(&b);
}

typedef enum { PLAIN, FILLED, TONAL, EYE } Look;

static Look lookOf(HWND button) {
    if (button == app.seedEye || button == app.keyEye) return EYE;
    int dec = app.path && isYabguFile(app.path);
    if (button == app.encrypt) return dec ? TONAL : FILLED;
    if (button == app.decrypt) return dec ? FILLED : TONAL;
    return PLAIN;
}

static void drawButton(const DRAWITEMSTRUCT *d) {
    HWND button = d->hwndItem;
    RECT r = d->rcItem;
    Buffer b;
    bufferStart(&b, d->hDC, r);
    HDC dc = b.dc;
    Look look = lookOf(button);
    int disabled = (d->itemState & ODS_DISABLED) != 0, pressed = (d->itemState & ODS_SELECTED) != 0;
    int hover = app.hover == button && !disabled;
    int focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    int fieldEnabled = !app.running;

    COLORREF under = look == EYE ? (fieldEnabled ? app.c.field : app.c.disabled) : app.c.bg;
    HBRUSH underBrush = CreateSolidBrush(under);
    FillRect(dc, &r, underBrush);
    DeleteObject(underBrush);
    void *g = smooth(dc);

    COLORREF fill = app.c.button, ink = app.c.text;
    switch (look) {
    case FILLED:
        fill = pressed ? app.c.primaryPressed : hover ? app.c.primaryHover : app.c.primary;
        ink = app.c.onPrimary;
        break;
    case TONAL:
        fill = pressed ? app.c.tonalPressed : hover ? app.c.tonalHover : app.c.tonal;
        ink = app.c.onTonal;
        break;
    case PLAIN:
        fill = pressed ? app.c.buttonPressed : hover ? app.c.buttonHover : app.c.button;
        ink = app.c.text;
        break;
    case EYE:
        fill = pressed ? app.c.buttonPressed : hover ? app.c.buttonHover : under;
        ink = hover ? app.c.text : app.c.dim;
        break;
    }
    if (disabled) {
        fill = look == EYE ? under : app.c.disabled;
        ink = app.c.onDisabled;
    }
    fillRounded(g, r, S(6), fill);
    if (focus) {
        RECT ring = r;
        InflateRect(&ring, -S(2), -S(2));
        strokeRounded(g, ring, S(5), (REAL)S(2), look == FILLED ? app.c.onPrimary : app.c.focus, 0);
    }
    if (look == EYE) {
        int shown = button == app.seedEye ? app.seedShown : app.keyShown;
        drawEye(g, r, ink, shown);
        GdipDeleteGraphics(g);
    } else {
        GdipDeleteGraphics(g);
        wchar_t label[64];
        GetWindowTextW(button, label, 64);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, ink);
        HFONT old = SelectObject(dc, app.font);
        UINT flags = DT_CENTER | DT_VCENTER | DT_SINGLELINE;
        if (d->itemState & ODS_NOACCEL) flags |= DT_HIDEPREFIX;
        DrawTextW(dc, label, -1, &r, flags);
        SelectObject(dc, old);
    }
    bufferEnd(&b);
}

/* ---------- layout ---------- */

// Moves a control, and has it redrawn in full if it moved (copying its old
// pixels along, as Windows does by default, can leave bits of old text).
static void place(HWND control, int x, int y, int w, int h) {
    RECT now;
    GetWindowRect(control, &now);
    MapWindowPoints(NULL, app.window, (POINT *)&now, 2);
    if (now.left == x && now.top == y && now.right - now.left == w && now.bottom - now.top == h) return;
    SetWindowPos(control, NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS);
    InvalidateRect(control, NULL, TRUE);
}

static void layout(void) {
    if (!app.window) return;
    RECT client;
    GetClientRect(app.window, &client);
    int W = client.right, H = client.bottom, margin = S(18), gap = S(12);
    int x = margin, w = W - 2 * margin, rowH = S(36), buttonH = S(36);
    if (w < S(200)) w = S(200);

    int statusH = wrappedHeight(app.status, app.font, w);
    int noteH = wrappedHeight(app.note, app.small, w);
    int fixed = rowH + S(8) + rowH + gap + buttonH + (app.running ? gap + rowH : 0) + gap + statusH + gap + noteH;
    int dropH = H - 2 * margin - gap - fixed;
    if (dropH < S(170)) dropH = S(170);

    int y = margin;
    SetRect(&app.drop, x, y, x + w, y + dropH);
    int iconSize = S(48), nameH = lineHeight(app.bold), infoH = lineHeight(app.font), chooseH = S(34);
    int contentH = iconSize + S(10) + nameH + S(2) + infoH + S(14) + chooseH;
    int cy = y + (dropH - contentH) / 2;
    SetRect(&app.icon, W / 2 - iconSize / 2, cy, W / 2 - iconSize / 2 + iconSize, cy + iconSize);
    cy += iconSize + S(10);
    place(app.name, x + S(12), cy, w - S(24), nameH);
    cy += nameH + S(2);
    place(app.info, x + S(12), cy, w - S(24), infoH);
    cy += infoH + S(14);
    wchar_t label[64];
    GetWindowTextW(app.choose, label, 64);
    int chooseW = textWidth(app.font, label) + S(36);
    place(app.choose, W / 2 - chooseW / 2, cy, chooseW, chooseH);
    y += dropH + gap;

    // Seed and key: a label, then a frame with the text box and the eye.
    int labelW = textWidth(app.font, L"Seed");
    int keyW = textWidth(app.font, L"Key");
    if (keyW > labelW) labelW = keyW;
    int textH = lineHeight(app.font), fieldX = x + labelW + S(12), eyeW = S(32), eyeH = S(28);
    HWND labels[] = {app.seedLabel, app.keyLabel}, edits[] = {app.seed, app.key}, eyes[] = {app.seedEye, app.keyEye};
    RECT *frames[] = {&app.seedFrame, &app.keyFrame};
    for (int i = 0; i < 2; i++) {
        place(labels[i], x, y + (rowH - textH) / 2, labelW, textH);
        SetRect(frames[i], fieldX, y, x + w, y + rowH);
        place(edits[i], fieldX + S(10), y + (rowH - textH) / 2, x + w - fieldX - S(10) - eyeW - S(8), textH);
        place(eyes[i], x + w - S(4) - eyeW, y + (rowH - eyeH) / 2, eyeW, eyeH);
        y += rowH + (i == 0 ? S(8) : gap);
    }

    // Encrypt and Decrypt, side by side.
    int half = (w - gap) / 2;
    place(app.encrypt, x, y, half, buttonH);
    place(app.decrypt, x + w - half, y, half, buttonH);
    y += buttonH;

    // The progress bar and Cancel, while a job runs.
    if (app.running) {
        y += gap;
        int cancelW = textWidth(app.font, L"Cancel") + S(36);
        SetRect(&app.progress, x, y, x + w - cancelW - gap, y + rowH - S(6));
        place(app.cancel, x + w - cancelW, y, cancelW, S(34));
        y += rowH;
    }
    ShowWindow(app.cancel, app.running ? SW_SHOWNA : SW_HIDE);

    y += gap;
    place(app.status, x, y, w, statusH);
    y += statusH + gap;
    place(app.note, x, y, w, noteH);
    InvalidateRect(app.window, NULL, FALSE);
}

/* ---------- messages ---------- */

static void status(Tone tone, const wchar_t *format, ...) {
    wchar_t text[1024];
    va_list args;
    va_start(args, format);
    _vsnwprintf(text, 1023, format, args);
    va_end(args);
    text[1023] = 0;
    app.tone = tone;
    SetWindowTextW(app.status, text);
    layout();
    InvalidateRect(app.status, NULL, TRUE);
}

static const wchar_t *why(int error) {
    const wchar_t *text = error ? _wcserror(error) : NULL;
    return text ? text : L"unknown error";
}

/* ---------- the chosen file ---------- */

static void showFile(void) {
    if (!app.path) {
        SetWindowTextW(app.name, L"Drop a file here");
        SetWindowTextW(app.info, L"or choose one");
        SetWindowTextW(app.choose, L"&Choose File…");
    } else {
        SetWindowTextW(app.name, nameOf(app.path));
        wchar_t size[64] = L"?", info[MAX_PATH + 128];
        WIN32_FILE_ATTRIBUTE_DATA data;
        if (GetFileAttributesExW(app.path, GetFileExInfoStandard, &data)) {
            ULONGLONG bytes = ((ULONGLONG)data.nFileSizeHigh << 32) | data.nFileSizeLow;
            StrFormatByteSizeW((LONGLONG)bytes, size, 64);
        }
        wchar_t *folder = copyW(app.path);
        if (folder) PathRemoveFileSpecW(folder);
        _snwprintf(info, MAX_PATH + 127, L"%ls, in %ls", size, folder ? folder : L"?");
        info[MAX_PATH + 127] = 0;
        free(folder);
        SetWindowTextW(app.info, info);
        SetWindowTextW(app.choose, L"&Choose Another File…");
    }
    layout();
    InvalidateRect(app.encrypt, NULL, FALSE);
    InvalidateRect(app.decrypt, NULL, FALSE);
    InvalidateRect(app.name, NULL, TRUE);
    InvalidateRect(app.info, NULL, TRUE);
}

static void setFile(const wchar_t *path) {
    wchar_t *copy = path ? copyW(path) : NULL;
    free(app.path);
    app.path = copy;
    showFile();
}

// Takes a file the user picked or dropped.
static int takeFile(const wchar_t *given) {
    wchar_t full[32768];
    DWORD n = GetFullPathNameW(given, 32768, full, NULL);
    const wchar_t *path = (n > 0 && n < 32768) ? full : given;
    DWORD attributes = GetFileAttributesW(path);
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        status(BAD, L"Couldn’t open “%ls” (%ls).", nameOf(path), why(ENOENT));
        return 0;
    }
    if (attributes & FILE_ATTRIBUTE_DIRECTORY) {
        status(BAD, L"“%ls” isn’t a file. Choose a file, not a folder.", nameOf(path));
        return 0;
    }
    setFile(path);
    status(NOTE, L"");
    return 1;
}

static void choose(void) {
    wchar_t file[32768] = L"", *folder = NULL;
    if (app.path) {
        folder = copyW(app.path);
        if (folder) PathRemoveFileSpecW(folder);
    }
    OPENFILENAMEW o;
    memset(&o, 0, sizeof(o));
    o.lStructSize = sizeof(o);
    o.hwndOwner = app.window;
    o.lpstrFilter = L"All files\0*.*\0Yabgu files (*.yabgu)\0*.yabgu\0";
    o.lpstrFile = file;
    o.nMaxFile = 32768;
    o.lpstrInitialDir = folder;
    o.lpstrTitle = L"Choose a File to Encrypt or Decrypt";
    o.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_DONTADDTORECENT |
              OFN_HIDEREADONLY | OFN_LONGNAMES;
    if (GetOpenFileNameW(&o) && !app.running && takeFile(file)) SetFocus(app.seed);
    free(folder);
}

/* ---------- the clipboard (a seed or key, copied while shown) ---------- */

static void forgetCopied(void) {
    KillTimer(app.window, TIMER_CLEAR);
    app.copied = 0;
}

// Clears a seed or key that Yabgu copied, if nothing else was copied since.
// Returns whether it did.
static int clearCopied(void) {
    int cleared = 0;
    if (app.copied && GetClipboardSequenceNumber() == app.copiedSeq && OpenClipboard(app.window)) {
        EmptyClipboard();
        CloseClipboard();
        cleared = 1;
    }
    forgetCopied();
    return cleared;
}

static void mark(const wchar_t *format) {
    UINT id = RegisterClipboardFormatW(format);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (!id || !h) {
        if (h) GlobalFree(h);
        return;
    }
    DWORD *value = GlobalLock(h);
    *value = 0;
    GlobalUnlock(h);
    if (!SetClipboardData(id, h)) GlobalFree(h);
}

// Puts a seed or key on the clipboard, out of clipboard history (Win+V) and
// cloud sync, and clears it again after CLEAR_SECONDS.
static int putOnClipboard(const wchar_t *text, size_t length) {
    if (!OpenClipboard(app.window)) return 0;
    EmptyClipboard();
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, (length + 1) * sizeof(wchar_t));
    if (h) {
        wchar_t *copy = GlobalLock(h);
        memcpy(copy, text, length * sizeof(wchar_t));
        copy[length] = 0;
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    mark(L"ExcludeClipboardContentFromMonitorProcessing");
    mark(L"CanIncludeInClipboardHistory");
    mark(L"CanUploadToCloudClipboard");
    CloseClipboard();
    app.copied = 1;
    app.copiedSeq = GetClipboardSequenceNumber();
    SetTimer(app.window, TIMER_CLEAR, CLEAR_SECONDS * 1000, NULL);
    return 1;
}

// Ctrl+C, Ctrl+X or the right-click menu in the seed or key field. While a
// field is hidden nothing is copied; once shown, a copy gets the care above.
static void copyField(HWND edit, int cut) {
    int shown = edit == app.seed ? app.seedShown : app.keyShown;
    if (!shown) return;
    DWORD start = 0, end = 0;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&start, (LPARAM)&end);
    if (end <= start) return;
    wchar_t *text = textOf(edit);
    if (!text) return;
    size_t length = wcslen(text);
    if (end > length) end = (DWORD)length;
    if (start < end && putOnClipboard(text + start, end - start)) {
        status(NOTE, L"Copied. Yabgu clears it from the clipboard in %d seconds.", CLEAR_SECONDS);
        if (cut) SendMessageW(edit, EM_REPLACESEL, FALSE, (LPARAM)L"");
    }
    wipeFreeW(text);
}

/* ---------- encrypting and decrypting ---------- */

static void jobFree(Job *job) {
    free(job->in);
    free(job->out);
    free(job->in8);
    free(job->out8);
    wipeFree(job->seed);
    wipeFree(job->key);
    wipe(job, sizeof(*job));
    free(job);
}

// Runs on the worker thread, about once per megabyte.
static int onProgress(void *user, YabguStage stage, double fraction) {
    Job *job = user;
    InterlockedExchange(&job->stage, (LONG)stage);
    InterlockedExchange(&job->permille, (LONG)(fraction * 1000));
    return InterlockedCompareExchange(&job->cancel, 0, 0) != 0;
}

static unsigned __stdcall jobRun(void *data) {
    Job *job = data;
    job->result = yabgu_crypt_file(job->in8, job->out8, job->seed, job->key, job->decrypt, onProgress, job,
                                   &job->error, &job->deleteError);
    PostMessageW(job->window, WM_JOB_DONE, 0, (LPARAM)job);
    return 0;
}

static void setBusy(int on) {
    HWND controls[] = {app.choose, app.encrypt, app.decrypt, app.seed, app.key, app.seedEye, app.keyEye};
    if (on) {
        ShowWindow(app.cancel, SW_SHOWNA);
        EnableWindow(app.cancel, TRUE);
        SetFocus(app.cancel);
    }
    for (size_t i = 0; i < sizeof(controls) / sizeof(controls[0]); i++) EnableWindow(controls[i], !on);
    if (!on) SetFocus(app.seed);
    layout();
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ALLCHILDREN);
}

// The progress bar follows the worker, ten times a second.
static void showProgress(void) {
    Job *job = app.running;
    if (!job) return;
    app.stretching = 0;
    if (InterlockedCompareExchange(&job->cancel, 0, 0)) {
        wcscpy(app.progressText, L"Cancelling…");
    } else if (InterlockedCompareExchange(&job->stage, 0, 0) == YABGU_STRETCHING) {
        wcscpy(app.progressText, L"Stretching your seed and key…");
        app.stretching = 1;
        app.pulse++;
    } else {
        app.permille = (int)InterlockedCompareExchange(&job->permille, 0, 0);
        _snwprintf(app.progressText, 95, L"%ls… %d%%", job->decrypt ? L"Decrypting" : L"Encrypting",
                   app.permille / 10);
        app.progressText[95] = 0;
    }
    RECT r = app.progress;
    InvalidateRect(app.window, &r, FALSE);
}

static void fieldError(HWND field, const wchar_t *help) {
    if (field == app.seed) app.seedError = 1;
    else app.keyError = 1;
    SetFocus(field);
    SendMessageW(field, EM_SETSEL, 0, -1);
    status(BAD, L"%ls", help);
}

static void jobDone(Job *job) {
    WaitForSingleObject(app.thread, INFINITE);
    CloseHandle(app.thread);
    app.thread = NULL;
    app.running = NULL;
    KillTimer(app.window, TIMER_PROGRESS);
    setBusy(0);
    if (app.closeWhenDone) {
        jobFree(job);
        DestroyWindow(app.window);
        return;
    }

    const wchar_t *in = nameOf(job->in), *out = nameOf(job->out);
    switch (job->result) {
    case YABGU_OK:
        setFile(job->out);              // the new file, ready for the next step
        if (job->deleteError) {
            status(BAD, L"%ls and saved as “%ls”, but the original “%ls” couldn’t be deleted (%ls). "
                   L"Please delete it yourself.", job->decrypt ? L"Decrypted" : L"Encrypted", out, in,
                   why(job->deleteError));
        } else if (job->decrypt) {
            status(GOOD, L"Decrypted and saved as “%ls”; “%ls” was deleted. If it’s garbage, the "
                   L"seed or key was wrong: encrypt it with the same ones to get “%ls” back.", out, in, in);
        } else {
            status(GOOD, L"Encrypted and saved as “%ls”; the original was deleted.", out);
        }
        break;
    case YABGU_BAD_SEED:
        fieldError(app.seed, SEED_HELP);
        break;
    case YABGU_BAD_KEY:
        fieldError(app.key, KEY_HELP);
        break;
    case YABGU_NOT_YABGU:
        status(BAD, L"Only files whose names end with “.yabgu” can be decrypted.");
        break;
    case YABGU_NO_INPUT:
        status(BAD, L"Couldn’t open “%ls” (%ls).", in, why(job->error));
        break;
    case YABGU_NOT_A_FILE:
        status(BAD, L"“%ls” isn’t a regular file. If it’s a link, choose the file it points to.", in);
        break;
    case YABGU_OUTPUT_EXISTS:
        status(BAD, L"“%ls” already exists. Move or rename it first.", out);
        break;
    case YABGU_NO_OUTPUT:
        status(BAD, L"Couldn’t create “%ls” (%ls). Nothing was changed.", out, why(job->error));
        break;
    case YABGU_READ_FAILED:
        status(BAD, L"Couldn’t read “%ls” (%ls). Nothing was changed.", in, why(job->error));
        break;
    case YABGU_WRITE_FAILED:
        status(BAD, L"Couldn’t write “%ls” (%ls). It was removed, and “%ls” was left as it was.", out,
               why(job->error), in);
        break;
    case YABGU_NO_MEMORY:
        status(BAD, L"Not enough free memory. Yabgu needs about 350 MB. Close some apps and try again.");
        break;
    case YABGU_KDF_FAILED:
        status(BAD, L"Argon2id failed, so nothing was changed. Try again.");
        break;
    case YABGU_CANCELLED:
        status(NOTE, L"Cancelled. Nothing was changed.");
        break;
    }
    jobFree(job);
}

// The seed or key as the engine wants it (UTF-8), or NULL.
static char *fieldText(HWND field) {
    wchar_t *w = textOf(field);
    if (!w) return NULL;
    char *s = toUtf8(w);
    wipeFreeW(w);
    return s;
}

static void startJob(int decrypt) {
    if (app.running) return;
    if (!app.path) {
        status(NOTE, L"Choose a file first.");
        SetFocus(app.choose);
        return;
    }
    app.seedError = app.keyError = 0;
    InvalidateRect(app.window, NULL, FALSE);

    char *in8 = toUtf8(app.path), *out8 = NULL;
    if (!in8 || yabgu_output_name(in8, decrypt, &out8) != YABGU_OK) {
        if (decrypt) status(BAD, L"Only files whose names end with “.yabgu” can be decrypted.");
        else status(BAD, L"Not enough free memory.");
        free(in8);
        return;
    }
    wchar_t *out = fromUtf8(out8);
    if (!out) {
        free(in8);
        free(out8);
        return;
    }
    if (exists(out)) {
        status(BAD, L"“%ls” already exists. Move or rename it first.", nameOf(out));
        free(in8);
        free(out8);
        free(out);
        return;
    }

    // The same checks the engine makes, but before the slow part.
    char *seed = fieldText(app.seed), *key = fieldText(app.key);
    int seedOk = seed && yabgu_check_seed(seed) == YABGU_OK;
    int keyOk = key && yabgu_check_key(key) == YABGU_OK;
    if (!seedOk || !keyOk) {
        if (!seedOk) fieldError(app.seed, SEED_HELP);
        else fieldError(app.key, KEY_HELP);
        wipeFree(seed);
        wipeFree(key);
        free(in8);
        free(out8);
        free(out);
        return;
    }

    Job *job = calloc(1, sizeof(Job));
    if (!job) {
        wipeFree(seed);
        wipeFree(key);
        free(in8);
        free(out8);
        free(out);
        return;
    }
    job->in = copyW(app.path);
    job->out = out;
    job->in8 = in8;
    job->out8 = out8;
    job->seed = seed;
    job->key = key;
    job->decrypt = decrypt;
    job->stage = YABGU_STRETCHING;
    job->window = app.window;

    app.running = job;
    app.permille = 0;
    app.pulse = 0;
    status(NOTE, L"");
    setBusy(1);
    showProgress();
    SetTimer(app.window, TIMER_PROGRESS, 100, NULL);
    app.thread = (HANDLE)_beginthreadex(NULL, 0, jobRun, job, 0, NULL);
    if (!app.thread) {
        app.running = NULL;
        KillTimer(app.window, TIMER_PROGRESS);
        setBusy(0);
        status(BAD, L"Couldn’t start the work. Nothing was changed.");
        jobFree(job);
    }
}

static void cancelJob(void) {
    if (!app.running) return;
    InterlockedExchange(&app.running->cancel, 1);
    EnableWindow(app.cancel, FALSE);
    showProgress();
}

/* ---------- about ---------- */

static HRESULT CALLBACK onAboutLink(HWND dialog, UINT note, WPARAM w, LPARAM l, LONG_PTR data) {
    (void)w;
    (void)data;
    if (note == TDN_HYPERLINK_CLICKED) ShellExecuteW(dialog, L"open", (const wchar_t *)l, NULL, NULL, SW_SHOWNORMAL);
    return S_OK;
}

static void about(void) {
    static const wchar_t *text =
        L"File encryption with your own seed and key. Nothing leaves your computer.\n\n"
        L"<a href=\"https://github.com/kyzenia/arc-yabgu\">Source code</a>\n\n"
        L"© 2026 kyzenia. MIT License.";
    static const wchar_t *credits =
        L"Argon2 reference code by Daniel Dinu, Dmitry Khovratovich, Jean-Philippe Aumasson and Samuel Neves "
        L"(CC0 / Apache 2.0).\n"
        L"BLAKE2b by Jean-Philippe Aumasson, Samuel Neves, Zooko Wilcox-O'Hearn and Christian Winnerlein.\n"
        L"xoshiro256** and splitmix64 by David Blackman and Sebastiano Vigna.";
    typedef HRESULT(WINAPI * TaskDialogFn)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    TaskDialogFn taskDialog = (TaskDialogFn)(void *)GetProcAddress(GetModuleHandleW(L"comctl32.dll"), "TaskDialogIndirect");
    if (taskDialog) {
        TASKDIALOGCONFIG c;
        memset(&c, 0, sizeof(c));
        c.cbSize = sizeof(c);
        c.hwndParent = app.window;
        c.dwFlags = TDF_ENABLE_HYPERLINKS | TDF_ALLOW_DIALOG_CANCELLATION | TDF_USE_HICON_MAIN |
                    TDF_POSITION_RELATIVE_TO_WINDOW;
        c.dwCommonButtons = TDCBF_CLOSE_BUTTON;
        c.pszWindowTitle = L"About Yabgu";
        c.hMainIcon = app.bigIcon;
        c.pszMainInstruction = L"Yabgu " WIDE(YABGU_VERSION);
        c.pszContent = text;
        c.pszExpandedInformation = credits;
        c.pszCollapsedControlText = L"Built with";
        c.pszExpandedControlText = L"Built with";
        c.pfCallback = onAboutLink;
        if (SUCCEEDED(taskDialog(&c, NULL, NULL, NULL))) return;
    }
    MessageBoxW(app.window,
                L"Yabgu " WIDE(YABGU_VERSION) L"\n\nFile encryption with your own seed and key. Nothing leaves your "
                L"computer.\n\nhttps://github.com/kyzenia/arc-yabgu\n© 2026 kyzenia. MIT License.",
                L"About Yabgu", MB_OK | MB_ICONINFORMATION);
}

/* ---------- looks: colors, fonts, icons ---------- */

static void applyTheme(void) {
    app.dark = systemDark();
    app.c = app.dark ? DARK : LIGHT;
    if (app.bgBrush) DeleteObject(app.bgBrush);
    if (app.fieldBrush) DeleteObject(app.fieldBrush);
    app.bgBrush = CreateSolidBrush(app.c.bg);
    app.fieldBrush = CreateSolidBrush(app.c.field);
    // A dark title bar to match (Windows 10 2004 and later; older ones ignore it).
    BOOL dark = app.dark;
    if (dwmSetWindowAttribute && FAILED(dwmSetWindowAttribute(app.window, 20, &dark, sizeof(dark))))
        dwmSetWindowAttribute(app.window, 19, &dark, sizeof(dark));
    RedrawWindow(app.window, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

static HICON loadIcon(int size) {
    return LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, size, size, LR_DEFAULTCOLOR);
}

static void applyDpi(void) {
    HFONT old[] = {app.font, app.bold, app.small};
    NONCLIENTMETRICSW metrics;
    memset(&metrics, 0, sizeof(metrics));
    metrics.cbSize = sizeof(metrics);
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
    LOGFONTW lf = metrics.lfMessageFont;     // Segoe UI, Windows' own text
    lf.lfHeight = -MulDiv(10, (int)app.dpi, 72);
    lf.lfWeight = FW_NORMAL;
    app.font = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(23, (int)app.dpi, 144);
    lf.lfWeight = FW_SEMIBOLD;
    app.bold = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(9, (int)app.dpi, 72);
    lf.lfWeight = FW_NORMAL;
    app.small = CreateFontIndirectW(&lf);

    HWND normal[] = {app.choose, app.info, app.seedLabel, app.seed, app.keyLabel, app.key,
                     app.encrypt, app.decrypt, app.cancel, app.status};
    for (size_t i = 0; i < sizeof(normal) / sizeof(normal[0]); i++) SendMessageW(normal[i], WM_SETFONT, (WPARAM)app.font, FALSE);
    SendMessageW(app.name, WM_SETFONT, (WPARAM)app.bold, FALSE);
    SendMessageW(app.note, WM_SETFONT, (WPARAM)app.small, FALSE);
    for (size_t i = 0; i < 3; i++)
        if (old[i]) DeleteObject(old[i]);

    HICON icons[] = {app.bigIcon, app.smallIcon, app.fileIcon};
    app.bigIcon = loadIcon(S(32));
    app.smallIcon = loadIcon(S(16));
    app.fileIcon = loadIcon(S(48));
    SendMessageW(app.window, WM_SETICON, ICON_BIG, (LPARAM)app.bigIcon);
    SendMessageW(app.window, WM_SETICON, ICON_SMALL, (LPARAM)app.smallIcon);
    for (size_t i = 0; i < 3; i++)
        if (icons[i]) DestroyIcon(icons[i]);
    layout();
}

/* ---------- the window ---------- */

static LRESULT CALLBACK buttonProc(HWND button, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
    (void)id;
    (void)data;
    switch (message) {
    case WM_MOUSEMOVE:
        if (app.hover != button) {
            HWND before = app.hover;
            app.hover = button;
            TRACKMOUSEEVENT t = {sizeof(t), TME_LEAVE, button, 0};
            TrackMouseEvent(&t);
            InvalidateRect(button, NULL, FALSE);
            if (before) InvalidateRect(before, NULL, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        if (app.hover == button) {
            app.hover = NULL;
            InvalidateRect(button, NULL, FALSE);
        }
        break;
    case WM_LBUTTONDBLCLK:      // a quick second click is just another click
        return DefSubclassProc(button, WM_LBUTTONDOWN, w, l);
    case WM_ERASEBKGND:
        return 1;
    }
    return DefSubclassProc(button, message, w, l);
}

// Whether a seed or key field is hiding its text. Yabgu's own flag, not the
// field's password character, which another program could change.
static int isHidden(HWND edit) {
    return (edit == app.seed && !app.seedShown) || (edit == app.key && !app.keyShown);
}

static LRESULT CALLBACK fieldProc(HWND edit, UINT message, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data) {
    (void)id;
    (void)data;
    switch (message) {
    case WM_COPY:
        copyField(edit, 0);
        return 0;
    case WM_CUT:
        copyField(edit, 1);
        return 0;
    case EM_UNDO:
    case WM_UNDO:               // there's nothing to undo: no old seed or key is kept
        return 0;
    case WM_GETTEXT:
    case WM_GETTEXTLENGTH:
    case EM_GETLINE:
        // Only Yabgu itself reads a hidden seed or key: other programs get
        // nothing (Windows' own password fields do the same; Wine's don't).
        if (!readingOwnText && isHidden(edit)) {
            if (message == WM_GETTEXT && w > 0) ((wchar_t *)l)[0] = 0;
            return 0;
        }
        break;
    }
    return DefSubclassProc(edit, message, w, l);
}

static HWND control(const wchar_t *type, const wchar_t *text, DWORD style, int id) {
    HWND h = CreateWindowExW(0, type, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, app.window,
                             (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    return h;
}

static HWND button(const wchar_t *text, int id, DWORD more) {
    HWND h = control(L"BUTTON", text, BS_OWNERDRAW | more, id);
    SetWindowSubclass(h, buttonProc, 1, 0);
    return h;
}

static HWND field(int id, const wchar_t *placeholder) {
    HWND h = control(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL | ES_PASSWORD, id);
    SendMessageW(h, EM_SETPASSWORDCHAR, 0x25CF, 0);
    SendMessageW(h, EM_SETCUEBANNER, FALSE, (LPARAM)placeholder);
    SendMessageW(h, EM_SETLIMITTEXT, 8000, 0);
    SetWindowSubclass(h, fieldProc, 1, 0);
    return h;
}

static void build(void) {
    app.choose = button(L"&Choose File…", ID_CHOOSE, WS_TABSTOP);
    app.name = control(L"STATIC", L"", SS_CENTER | SS_NOPREFIX | SS_ENDELLIPSIS, ID_NAME);
    app.info = control(L"STATIC", L"", SS_CENTER | SS_NOPREFIX | SS_PATHELLIPSIS, ID_INFO);
    app.seedLabel = control(L"STATIC", L"&Seed", SS_RIGHT, ID_SEED_LABEL);
    app.seed = field(ID_SEED, L"A whole number");
    app.seedEye = button(L"Show the seed", ID_SEED_EYE, 0);
    app.keyLabel = control(L"STATIC", L"&Key", SS_RIGHT, ID_KEY_LABEL);
    app.key = field(ID_KEY, L"Like 987.1.242");
    app.keyEye = button(L"Show the key", ID_KEY_EYE, 0);
    app.encrypt = button(L"&Encrypt", ID_ENCRYPT, WS_TABSTOP);
    app.decrypt = button(L"&Decrypt", ID_DECRYPT, WS_TABSTOP);
    app.cancel = button(L"C&ancel", ID_CANCEL, WS_TABSTOP);
    ShowWindow(app.cancel, SW_HIDE);
    app.status = control(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, ID_STATUS);
    app.note = control(L"STATIC",
                       L"The new file is saved next to the original, and the original is deleted once the new "
                       L"file is safely saved.", SS_LEFT | SS_NOPREFIX, ID_NOTE);

    HMENU menu = GetSystemMenu(app.window, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_ABOUT, L"&About Yabgu");
    DragAcceptFiles(app.window, TRUE);
}

static void toggleShown(HWND edit) {
    int *shown = edit == app.seed ? &app.seedShown : &app.keyShown;
    HWND eye = edit == app.seed ? app.seedEye : app.keyEye;
    *shown = !*shown;
    SendMessageW(edit, EM_SETPASSWORDCHAR, *shown ? 0 : 0x25CF, 0);
    SetWindowTextW(eye, *shown ? (edit == app.seed ? L"Hide the seed" : L"Hide the key")
                               : (edit == app.seed ? L"Show the seed" : L"Show the key"));
    InvalidateRect(edit, NULL, TRUE);
    InvalidateRect(eye, NULL, FALSE);
}

static void onCommand(int id, int code, HWND from) {
    switch (id) {
    case ID_CHOOSE:
        if (!app.running) choose();
        break;
    case ID_ENCRYPT:
        startJob(0);
        break;
    case ID_DECRYPT:
        startJob(1);
        break;
    case ID_CANCEL:
    case IDCANCEL:              // Escape
        cancelJob();
        break;
    case ID_SEED_EYE:
        toggleShown(app.seed);
        break;
    case ID_KEY_EYE:
        toggleShown(app.key);
        break;
    case IDOK: {                // Enter: the focused button, else the suggested one
        HWND focus = GetFocus();
        if (focus == app.choose || focus == app.encrypt || focus == app.decrypt || focus == app.cancel) {
            SendMessageW(focus, BM_CLICK, 0, 0);
        } else if (!app.running) {
            startJob(app.path && isYabguFile(app.path));
        }
        break;
    }
    case ID_SEED:
    case ID_KEY:
        if (code == EN_CHANGE) {
            SendMessageW(from, EM_EMPTYUNDOBUFFER, 0, 0);
            if (id == ID_SEED) app.seedError = 0;
            else app.keyError = 0;
            InvalidateRect(app.window, id == ID_SEED ? &app.seedFrame : &app.keyFrame, FALSE);
        } else if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
            int on = code == EN_SETFOCUS;
            if (id == ID_SEED) app.seedFocus = on;
            else app.keyFocus = on;
            InvalidateRect(app.window, id == ID_SEED ? &app.seedFrame : &app.keyFrame, FALSE);
        }
        break;
    }
}

static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_CREATE:
        app.window = window;
        app.dpi = dpiOf(window);
        applyTheme();
        build();
        applyDpi();
        showFile();
        return 0;
    case WM_SIZE:
        layout();
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m = (MINMAXINFO *)l;
        if (app.dpi) {
            m->ptMinTrackSize.x = S(440);
            m->ptMinTrackSize.y = S(520);
        }
        return 0;
    }
    case WM_DPICHANGED: {
        app.dpi = HIWORD(w);
        const RECT *r = (const RECT *)l;
        applyDpi();
        SetWindowPos(window, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (l && wcscmp((const wchar_t *)l, L"ImmersiveColorSet") == 0) applyTheme();
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(window, &ps);
        paintWindow(dc);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        HWND from = (HWND)l;
        if (from == app.seed || from == app.key) {          // a disabled field
            SetTextColor(dc, app.c.onDisabled);
            SetBkColor(dc, app.c.disabled);
            static HBRUSH disabled;
            static COLORREF made = (COLORREF)-1;
            if (made != app.c.disabled) {
                if (disabled) DeleteObject(disabled);
                disabled = CreateSolidBrush(app.c.disabled);
                made = app.c.disabled;
            }
            return (LRESULT)disabled;
        }
        COLORREF ink = app.c.text;
        if (from == app.info || from == app.note) ink = app.c.dim;
        if (from == app.status) ink = app.tone == BAD ? app.c.error : app.tone == GOOD ? app.c.good : app.c.dim;
        SetTextColor(dc, ink);
        SetBkColor(dc, app.c.bg);
        return (LRESULT)app.bgBrush;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor((HDC)w, app.c.text);
        SetBkColor((HDC)w, app.c.field);
        return (LRESULT)app.fieldBrush;
    case WM_DRAWITEM:
        drawButton((const DRAWITEMSTRUCT *)l);
        return TRUE;
    case WM_COMMAND:
        onCommand(LOWORD(w), HIWORD(w), (HWND)l);
        return 0;
    case WM_SYSCOMMAND:
        if ((w & 0xFFF0) == IDM_ABOUT) {
            about();
            return 0;
        }
        break;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)w;
        UINT count = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        if (!app.running && count > 0) {
            UINT n = DragQueryFileW(drop, 0, NULL, 0);
            wchar_t *path = calloc((size_t)n + 1, sizeof(wchar_t));
            if (path) {
                DragQueryFileW(drop, 0, path, n + 1);
                if (takeFile(path)) {
                    SetForegroundWindow(window);
                    SetFocus(app.seed);
                    if (count > 1) status(NOTE, L"Yabgu takes one file at a time, so it took the first one.");
                }
                free(path);
            }
        }
        DragFinish(drop);
        return 0;
    }
    case WM_TIMER:
        if (w == TIMER_PROGRESS) {
            showProgress();
        } else if (w == TIMER_CLEAR) {
            if (clearCopied() && !app.running) status(NOTE, L"Yabgu cleared the copied text from the clipboard.");
        }
        return 0;
    case WM_JOB_DONE:
        jobDone((Job *)l);
        return 0;
    case WM_CLOSE:
        if (app.running) {      // stop the job first: it deletes its half-made file
            app.closeWhenDone = 1;
            cancelJob();
            return 0;
        }
        clearCopied();          // a copied seed or key doesn't outlive Yabgu
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR commandLine, int show) {
    (void)previous;
    (void)commandLine;
    INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    if (!loadSystemDlls()) {
        MessageBoxW(NULL, L"Yabgu couldn’t load GDI+, which is part of Windows.", L"Yabgu", MB_OK | MB_ICONERROR);
        return 1;
    }
    GdiplusStartupInput gdiplus = {1, NULL, FALSE, FALSE};
    GdiplusStartup(&app.gdiplus, &gdiplus, NULL);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.hIcon = LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                          GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    wc.hIconSm = LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                            GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.lpszClassName = L"io.github.kyzenia.Yabgu";
    RegisterClassExW(&wc);

    HWND window = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, L"Yabgu",
                                  WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 600, 600,
                                  NULL, NULL, instance, NULL);
    if (!window) return 1;
    RECT size = {0, 0, S(560), S(560)};
    AdjustWindowRectEx(&size, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_CONTROLPARENT);
    SetWindowPos(window, NULL, 0, 0, size.right - size.left, size.bottom - size.top, SWP_NOMOVE | SWP_NOZORDER);

    // "yabgu.exe FILE", "Open with", or a file dropped on yabgu.exe.
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1 && takeFile(argv[1])) {
        if (argc > 2) status(NOTE, L"Yabgu takes one file at a time, so it took the first one.");
    }
    if (argv) LocalFree(argv);

    ShowWindow(window, show);
    UpdateWindow(window);
    SetFocus(app.path ? app.seed : app.choose);
    SendMessageW(window, WM_CHANGEUISTATE, MAKEWPARAM(UIS_INITIALIZE, 0), 0);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(window, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    forgetCopied();
    free(app.path);
    GdiplusShutdown(app.gdiplus);
    return (int)msg.wParam;
}
