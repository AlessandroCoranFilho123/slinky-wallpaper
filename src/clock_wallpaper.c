/*
 * horizon-clock.exe - SlinkyWallpaper's Horizon Clock
 * ---------------------------------------------------------------------------
 * Native, single-purpose renderer for the "Minimalist Glass Clock" wallpaper
 * (reference/index.html + reference/project.json, local copies). Replaces the
 * WebView2/Chromium runtime with plain Win32 GDI drawing embedded behind
 * desktop icons (WorkerW/Progman).
 *
 * Behaviour replicated from the original index.html:
 *   - background #090d14
 *   - centered radial accent glow (54vmax circle, blur 90px, opacity 0.22,
 *     radial-gradient(circle, accent, transparent 70%))
 *   - time: clamp(64px, 11vw, 148px), weight ~250 (Segoe UI Light),
 *     letter-spacing 0.06em, color #f8fafc, tabular digits
 *   - date: clamp(14px, 1.6vw, 22px), letter-spacing 0.24em, uppercase,
 *     rgba(226,232,240,.68) over #090d14, locale long date (weekday, day, month)
 *   - properties: accent color, 24-hour toggle, show-seconds toggle
 *   - updates in real time (timer armed for the exact next second/minute boundary)
 *
 * Resource design:
 *   - No WebView2, no GPU context, no animation loop.
 *   - One timer wake per minute by default (per second if showSeconds=1).
 *   - Repaint only when the rendered time string actually changes.
 *   - Glow: 1-byte-per-radius profile (~1 KB) + one scanline buffer, painted at
 *     native resolution with SetDIBitsToDevice (no stretched bitmap).
 *   - BELOW_NORMAL priority + EcoQoS power throttling + working-set trim.
 *
 * Build: see build.ps1 (MinGW-w64 gcc, -mwindows -Os -s).
 */

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>
#include <shellapi.h>
#include <wchar.h>
#include <stdlib.h>
#include <math.h>

/* ------------------------------------------------------------------------- */
/* Constants                                                                  */
/* ------------------------------------------------------------------------- */

#define WALLPAPER_CLASS   L"MinimalHorizonClockWallpaper"
#define MSG_CLASS         L"MinimalHorizonClockHost"
#define MUTEX_NAME        L"Local\\MinimalHorizonClockWallpaper.SingleInstance"

#define GLOW_TAB_MAX      4096         /* max radial profile entries (device px) */
#define MAX_MONITORS      8

#define TIMER_TICK        1
#define TIMER_REBUILD     2
#define TIMER_RETRY       3

#define BG_R 9
#define BG_G 13
#define BG_B 20
#define TIME_R 248
#define TIME_G 250
#define TIME_B 252
#define DATE_R 157
#define DATE_G 162
#define DATE_B 170

#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1

typedef struct {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
} MH_POWER_THROTTLING_STATE;

/* ------------------------------------------------------------------------- */
/* State                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    HWND  hwnd;
    RECT  rc;              /* monitor bounds in virtual-screen pixels */
    UINT  dpi;             /* 96 = 100% */
    int   w, h;            /* physical pixels */
    int   timePx, datePx;  /* physical font sizes currently selected */
    HFONT fontTime;
    HFONT fontDate;
    unsigned char *glowTab; /* alpha(r) radial profile, one entry per device px */
    int   glowTabLen;
} MonitorWin;

static MonitorWin g_mons[MAX_MONITORS];
static int        g_monCount = 0;

static HWND g_msgWnd = NULL;
static HWND g_desktopParent = NULL;
static HWND g_insertAfter = NULL;   /* SHELLDLL_DefView on Raised Desktop */
static int  g_raisedMode = 0;
static int  g_destroying = 0;
static int  g_debugDupMonitors = 0; /* --debug-dup-monitors: simulate a 2nd display */

/* Config (defaults mirror ../project.json + current user overrides) */
static float g_accentR = 0.23f;
static float g_accentG = 0.51f;
static float g_accentB = 0.96f;
static int   g_use24h = 1;
static int   g_showSeconds = 0;
static int   g_trimWorkingSet = 1;

/* Rendered strings */
static wchar_t g_timeStr[32] = L"";
static wchar_t g_dateStr[256] = L"";
static wchar_t g_datePattern[192] = L"";
static SYSTEMTIME g_dateStamp = {0};

/* Optional diagnostic log (--log <file>); disabled by default. */
static wchar_t g_logPath[MAX_PATH + 32] = L"";

static void log_line(const wchar_t *text) {
    if (!g_logPath[0]) return;
    HANDLE h = CreateFileW(g_logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char utf8[1024];
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, (int)sizeof(utf8), NULL, NULL);
    if (n > 1) {
        SetFilePointer(h, 0, NULL, FILE_END);
        DWORD written = 0;
        WriteFile(h, utf8, (DWORD)(n - 1), &written, NULL);
        const char nl[2] = {'\r', '\n'};
        WriteFile(h, nl, 2, &written, NULL);
    }
    CloseHandle(h);
}

static void log_event(const wchar_t *kind, const wchar_t *detail) {
    if (!g_logPath[0]) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t line[768];
    swprintf(line, 768, L"%04u-%02u-%02u %02u:%02u:%02u.%03u %ls %ls",
             (unsigned)st.wYear, (unsigned)st.wMonth, (unsigned)st.wDay,
             (unsigned)st.wHour, (unsigned)st.wMinute, (unsigned)st.wSecond,
             (unsigned)st.wMilliseconds, kind, detail ? detail : L"");
    log_line(line);
}

/* GDI resources */
static HBRUSH  g_bgBrush = NULL;
static unsigned char *g_rowBuf = NULL; /* reused scanline buffer (32bpp) */
static int     g_rowBufCap = 0;

/* Dynamic Win32 entry points (keeps static imports safe on Windows 10) */
typedef BOOL  (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef UINT  (WINAPI *PFN_GetDpiForWindow)(HWND);
typedef HRESULT (WINAPI *PFN_GetDpiForMonitor)(HMONITOR, int, UINT*, UINT*);

static PFN_SetProcessDpiAwarenessContext pSetProcessDpiAwarenessContext = NULL;
static PFN_GetDpiForWindow                 pGetDpiForWindow = NULL;
static PFN_GetDpiForMonitor                pGetDpiForMonitor = NULL;
static UINT g_taskbarCreatedMsg = 0;

static HINSTANCE g_hinst = NULL;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

static float clamp_f(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void trim_working_set(void) {
    if (!g_trimWorkingSet) return;
    /* Same idea as frame-rust's trim_process_working_set(): empty the
     * process working set after startup/paint so idle RAM stays minimal.
     * Private commit is what remains; pages fault back in once per minute. */
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);
}

static void get_module_dir(wchar_t *out, int cap) {
    DWORD n = GetModuleFileNameW(NULL, out, (DWORD)cap);
    if (n == 0 || n >= (DWORD)cap) { if (cap > 0) out[0] = 0; return; }
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) *slash = 0;
}

/* Reads a small text file (UTF-8 / UTF-8 BOM / UTF-16LE BOM / ASCII) into a
 * NUL-terminated wide buffer. Avoids CRT stdio/locale state. */
static int read_text_file(const wchar_t *path, wchar_t *out, int cap) {
    if (cap <= 0) return 0;
    out[0] = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE || size > 64 * 1024) { CloseHandle(h); return 0; }
    char *raw = (char *)HeapAlloc(GetProcessHeap(), 0, size + 2);
    if (!raw) { CloseHandle(h); return 0; }
    DWORD got = 0;
    BOOL ok = ReadFile(h, raw, size, &got, NULL);
    CloseHandle(h);
    if (!ok) { HeapFree(GetProcessHeap(), 0, raw); return 0; }
    raw[got] = 0;
    raw[got + 1] = 0;

    int written = 0;
    if (got >= 2 && (unsigned char)raw[0] == 0xFF && (unsigned char)raw[1] == 0xFE) {
        int chars = (int)((got - 2) / 2);
        if (chars > cap - 1) chars = cap - 1;
        memcpy(out, raw + 2, (size_t)chars * 2);
        out[chars] = 0;
        written = 1;
    } else {
        int off = 0;
        if (got >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB &&
            (unsigned char)raw[2] == 0xBF) {
            off = 3;
        }
        int w = MultiByteToWideChar(CP_UTF8, 0, raw + off, (int)got - off, out, cap - 1);
        if (w < 0) w = 0;
        out[w] = 0;
        written = 1;
    }
    HeapFree(GetProcessHeap(), 0, raw);
    return written;
}

/* ------------------------------------------------------------------------- */
/* Config (clock.ini next to the exe; keys mirror project.json properties)    */
/* ------------------------------------------------------------------------- */

static wchar_t *trim_ws(wchar_t *s) {
    while (*s == L' ' || *s == L'\t' || *s == L'\r' || *s == L'\n') ++s;
    wchar_t *e = s + wcslen(s);
    while (e > s && (e[-1] == L' ' || e[-1] == L'\t' || e[-1] == L'\r' || e[-1] == L'\n')) --e;
    *e = 0;
    return s;
}

static int parse_bool_value(const wchar_t *v) {
    if (!_wcsicmp(v, L"1") || !_wcsicmp(v, L"true") || !_wcsicmp(v, L"yes") || !_wcsicmp(v, L"on"))
        return 1;
    if (!_wcsicmp(v, L"0") || !_wcsicmp(v, L"false") || !_wcsicmp(v, L"no") || !_wcsicmp(v, L"off"))
        return 0;
    return _wtoi(v) != 0;
}

static int hex_nibble(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

static void parse_accent_value(wchar_t *v) {
    if (v[0] == L'#') {
        int h[6];
        for (int i = 0; i < 6; ++i) {
            h[i] = hex_nibble(v[1 + i]);
            if (h[i] < 0) return;
        }
        g_accentR = (float)((h[0] << 4) | h[1]) / 255.0f;
        g_accentG = (float)((h[2] << 4) | h[3]) / 255.0f;
        g_accentB = (float)((h[4] << 4) | h[5]) / 255.0f;
        return;
    }
    for (wchar_t *p = v; *p; ++p) {
        if (*p == L',') *p = L' ';
    }
    wchar_t *e1 = NULL, *e2 = NULL, *e3 = NULL;
    double r = wcstod(v, &e1);
    if (!e1 || e1 == v) return;
    double g = wcstod(e1, &e2);
    if (!e2 || e2 == e1) return;
    double b = wcstod(e2, &e3);
    if (!e3 || e3 == e2) return;
    (void)b;
    g_accentR = clamp_f((float)r, 0.0f, 1.0f);
    g_accentG = clamp_f((float)g, 0.0f, 1.0f);
    g_accentB = clamp_f((float)b, 0.0f, 1.0f);
}

static void load_config(void) {
    wchar_t dir[MAX_PATH];
    wchar_t path[MAX_PATH + 32];
    get_module_dir(dir, MAX_PATH);
    swprintf(path, MAX_PATH + 32, L"%ls\\clock.ini", dir);

    wchar_t buf[4096];
    if (!read_text_file(path, buf, 4096)) return;

    wchar_t *line = buf;
    while (line && *line) {
        wchar_t *next = wcschr(line, L'\n');
        if (next) *next++ = 0;
        wchar_t *s = trim_ws(line);
        if (*s && *s != L'#' && *s != L';' && *s != L'[') {
            wchar_t *eq = wcschr(s, L'=');
            if (eq) {
                *eq = 0;
                wchar_t *key = trim_ws(s);
                wchar_t *val = trim_ws(eq + 1);
                if (!_wcsicmp(key, L"accent") || !_wcsicmp(key, L"schemecolor")) {
                    parse_accent_value(val);
                } else if (!_wcsicmp(key, L"use24h")) {
                    g_use24h = parse_bool_value(val);
                } else if (!_wcsicmp(key, L"showseconds")) {
                    g_showSeconds = parse_bool_value(val);
                } else if (!_wcsicmp(key, L"trim")) {
                    g_trimWorkingSet = parse_bool_value(val);
                }
            }
        }
        line = next;
    }
}

/* ------------------------------------------------------------------------- */
/* Time + locale date formatting                                              */
/* ------------------------------------------------------------------------- */

static void format_time_value(const SYSTEMTIME *st, wchar_t *out) {
    int h = st->wHour;
    const wchar_t *suffix = L"";
    if (!g_use24h) {
        suffix = (h >= 12) ? L" PM" : L" AM";
        h %= 12;
        if (h == 0) h = 12;
    }
    int p = 0;
    out[p++] = (wchar_t)(L'0' + (h / 10));
    out[p++] = (wchar_t)(L'0' + (h % 10));
    out[p++] = L':';
    out[p++] = (wchar_t)(L'0' + (st->wMinute / 10));
    out[p++] = (wchar_t)(L'0' + (st->wMinute % 10));
    if (g_showSeconds) {
        out[p++] = L':';
        out[p++] = (wchar_t)(L'0' + (st->wSecond / 10));
        out[p++] = (wchar_t)(L'0' + (st->wSecond % 10));
    }
    while (*suffix) out[p++] = *suffix++;
    out[p] = 0;
}

/* Tokenizer for Windows long-date picture strings. */
typedef struct {
    int start;
    int len;
    int isField;
    wchar_t fieldChar;
} DateTok;

static int is_ascii_alpha(wchar_t c) {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

static int literal_is_connector(const wchar_t *pat, int start, int len) {
    wchar_t tmp[32];
    int n = 0;
    for (int i = start; i < start + len && n < 31; ++i) {
        wchar_t c = pat[i];
        if (c == L'\'' || c == L' ' || c == L'\t') continue;
        tmp[n++] = c;
    }
    tmp[n] = 0;
    if (n == 0) return 1;
    if (wcscmp(tmp, L",") == 0) return 1;
    if (wcscmp(tmp, L".") == 0) return 1;
    if (wcscmp(tmp, L"/") == 0) return 1;
    if (wcscmp(tmp, L"-") == 0) return 1;
    if (_wcsicmp(tmp, L"de") == 0) return 1;
    return 0;
}

/* Builds a GetDateFormatEx picture from LOCALE_SLONGDATE with the year removed
 * and the long weekday guaranteed, e.g. pt-BR "dddd, d' de 'MMMM' de 'yyyy'"
 * -> "dddd', 'd' de 'MMMM" ("segunda-feira, 21 de dezembro"). */
static void build_date_pattern(void) {
    wchar_t longDate[160];
    longDate[0] = 0;
    if (!GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SLONGDATE, longDate, 160)) {
        wcscpy(g_datePattern, L"dddd', 'd' de 'MMMM");
        return;
    }

    DateTok toks[64];
    int nt = 0;
    int i = 0;
    while (longDate[i] && nt < 64) {
        wchar_t c = longDate[i];
        if (c == L'\'') {
            int start = i++;
            while (longDate[i]) {
                if (longDate[i] == L'\'') {
                    if (longDate[i + 1] == L'\'') { i += 2; continue; }
                    ++i;
                    break;
                }
                ++i;
            }
            toks[nt].start = start;
            toks[nt].len = i - start;
            toks[nt].isField = 0;
            toks[nt].fieldChar = 0;
            ++nt;
        } else if (is_ascii_alpha(c)) {
            int start = i;
            while (longDate[i] == c) ++i;
            toks[nt].start = start;
            toks[nt].len = i - start;
            toks[nt].isField = 1;
            toks[nt].fieldChar = c;
            ++nt;
        } else {
            int start = i;
            while (longDate[i] && longDate[i] != L'\'' && !is_ascii_alpha(longDate[i])) ++i;
            toks[nt].start = start;
            toks[nt].len = i - start;
            toks[nt].isField = 0;
            toks[nt].fieldChar = 0;
            ++nt;
        }
    }

    int keep[64];
    int hasLongWeekday = 0;
    for (int t = 0; t < nt; ++t) keep[t] = 1;
    for (int t = 0; t < nt; ++t) {
        if (toks[t].isField && (toks[t].fieldChar == L'y' || toks[t].fieldChar == L'g')) {
            keep[t] = 0;
            if (t > 0 && !toks[t - 1].isField &&
                literal_is_connector(longDate, toks[t - 1].start, toks[t - 1].len)) {
                keep[t - 1] = 0;
            }
        }
    }
    for (int t = 0; t < nt; ++t) {
        if (keep[t] && toks[t].isField && toks[t].fieldChar == L'd' && toks[t].len >= 4) {
            hasLongWeekday = 1;
        }
    }

    wchar_t pat[192];
    int p = 0;
    if (!hasLongWeekday) {
        const wchar_t *prefix = L"dddd', '";
        while (*prefix && p < 190) pat[p++] = *prefix++;
    }
    for (int t = 0; t < nt; ++t) {
        if (!keep[t]) continue;
        for (int k = 0; k < toks[t].len && p < 190; ++k) {
            pat[p++] = longDate[toks[t].start + k];
        }
    }
    pat[p] = 0;

    /* Trim trailing separator leftovers (e.g. trailing quoted comma/space). */
    for (;;) {
        int n = (int)wcslen(pat);
        if (n >= 3 && pat[n - 1] == L'\'') {
            int q = n - 2;
            while (q >= 0 && pat[q] != L'\'') --q;
            if (q >= 0 && literal_is_connector(pat, q, n - q)) {
                pat[q] = 0;
                continue;
            }
        }
        break;
    }
    wcscpy(g_datePattern, p > 0 ? pat : L"dddd', 'd' de 'MMMM");
}

static void format_date_value(const SYSTEMTIME *st, wchar_t *out, int cap) {
    if (!g_datePattern[0]) build_date_pattern();
    wchar_t tmp[256];
    tmp[0] = 0;
    if (!GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, st, g_datePattern, tmp, 256, NULL)) {
        swprintf(out, (size_t)cap, L"%02u/%02u", (unsigned)st->wDay, (unsigned)st->wMonth);
        return;
    }
    if (!LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_UPPERCASE, tmp, -1, out, cap, NULL, NULL, 0)) {
        wcsncpy(out, tmp, (size_t)cap - 1);
        out[cap - 1] = 0;
    }
}

/* Recomputes the time/date strings. Returns 1 if anything changed. */
static int update_strings(int force) {
    SYSTEMTIME st;
    GetLocalTime(&st);

    wchar_t newTime[32];
    format_time_value(&st, newTime);
    int changed = force || wcscmp(newTime, g_timeStr) != 0;
    if (changed) wcscpy(g_timeStr, newTime);

    if (force || g_dateStr[0] == 0 ||
        st.wYear != g_dateStamp.wYear || st.wMonth != g_dateStamp.wMonth ||
        st.wDay != g_dateStamp.wDay) {
        wchar_t newDate[256];
        format_date_value(&st, newDate, 256);
        if (force || wcscmp(newDate, g_dateStr) != 0) {
            wcscpy(g_dateStr, newDate);
            changed = 1;
        }
        g_dateStamp = st;
    }
    return changed;
}

/* ------------------------------------------------------------------------- */
/* Glow: native-resolution radial profile (CSS #glow + blur(90px), op .22)   */
/* ------------------------------------------------------------------------- */

/* The CSS element is a 54vmax circle (border-radius: 50%) filled with
 * radial-gradient(circle, accent, transparent 70%): for a square box the
 * farthest-corner gradient ends at half*sqrt(2), so g(r) = 1 - r/(0.7*half*sqrt2)
 * clipped by the circular element edge at half = 0.27*vmax. The element is then
 * blurred with sigma = 90 CSS px and multiplied by opacity .22.
 *
 * Instead of stretching a small bitmap (which showed GDI's halftone dithering
 * as speckle in the outer skirt), we precompute alpha(r) as a 1-entry-per-pixel
 * byte table and paint each scanline at native resolution with
 * SetDIBitsToDevice. Memory: ~1 KB table + one scanline buffer. */

static const int g_bayer4[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

static void ensure_glow(MonitorWin *m) {
    if (m->glowTab) return;

    const float scale = (float)m->dpi / 96.0f;
    const float vmax = (float)(m->w > m->h ? m->w : m->h);
    const float half = 0.27f * vmax;                 /* element radius, device px */
    const float gradEnd = 0.7f * 1.41421356f * half; /* farthest-corner end */
    const float sigma = 90.0f * scale;               /* blur(90px) */
    int maxR = (int)(half + 4.0f * sigma + 0.5f);
    if (maxR < 8) maxR = 8;
    if (maxR > GLOW_TAB_MAX - 2) maxR = GLOW_TAB_MAX - 2;

    unsigned char *tab = (unsigned char *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY,
                                                    (size_t)maxR + 2);
    if (!tab) return;

    const int PHI = 32;
    const float dphi = 6.2831853f / (float)PHI;
    const float inv2s2 = 1.0f / (2.0f * sigma * sigma);
    const float norm = 1.0f / (6.2831853f * sigma * sigma);
    const float dRho = 3.0f;

    float h0 = 0.0f;
    float prevH = 0.0f;
    for (int r = 0; r <= maxR; r += 3) {
        float h = 0.0f;
        for (float rho = dRho * 0.5f; rho < half; rho += dRho) {
            float gsrc = 1.0f - rho / gradEnd;
            if (gsrc <= 0.0f) break;
            float inner = 0.0f;
            for (int k = 0; k < PHI; ++k) {
                float c = cosf(dphi * (float)k);
                float d2 = (float)r * (float)r + rho * rho - 2.0f * (float)r * rho * c;
                inner += expf(-d2 * inv2s2);
            }
            h += gsrc * rho * inner;
        }
        h *= norm * dphi * dRho;
        if (r == 0) h0 = h;
        if (h0 > 0.0f) {
            float a0 = 0.22f * prevH / h0;
            float a1 = 0.22f * h / h0;
            for (int i = 1; i <= 3; ++i) {
                int idx = r - 3 + i;
                if (idx < 0 || idx > maxR) continue;
                float a = a0 + (a1 - a0) * (float)i / 3.0f;
                if (a < 0.0f) a = 0.0f;
                if (a > 1.0f) a = 1.0f;
                tab[idx] = (unsigned char)(a * 255.0f + 0.5f);
            }
        }
        prevH = h;
    }

    m->glowTab = tab;
    m->glowTabLen = maxR + 1;
}

static void paint_glow(HDC hdc, MonitorWin *m, int w, int h) {
    if (!m->glowTab || m->glowTabLen <= 1) return;
    const int cx = w / 2;
    const int cy = h / 2;
    const int maxR = m->glowTabLen - 1;

    int need = w * 4;
    if (g_rowBufCap < need) {
        if (g_rowBuf) HeapFree(GetProcessHeap(), 0, g_rowBuf);
        g_rowBuf = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, (size_t)need);
        g_rowBufCap = g_rowBuf ? need : 0;
        if (!g_rowBuf) return;
    }

    const int ar = (int)(g_accentR * 255.0f + 0.5f);
    const int ag = (int)(g_accentG * 255.0f + 0.5f);
    const int ab = (int)(g_accentB * 255.0f + 0.5f);
    const int dr = ar - BG_R, dg = ag - BG_G, db = ab - BG_B;

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = 1; /* single scanline */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    int y0 = cy - maxR; if (y0 < 0) y0 = 0;
    int y1 = cy + maxR; if (y1 > h - 1) y1 = h - 1;
    for (int y = y0; y <= y1; ++y) {
        int dy = y - cy;
        int dy2 = dy * dy;
        int span2 = maxR * maxR - dy2;
        if (span2 <= 0) continue;
        int span = (int)(sqrtf((float)span2) + 0.5f);
        int x0 = cx - span; if (x0 < 0) x0 = 0;
        int x1 = cx + span; if (x1 > w - 1) x1 = w - 1;
        unsigned char *row = g_rowBuf;
        const int *bayerRow = &g_bayer4[(y & 3) * 4];
        for (int x = x0; x <= x1; ++x) {
            int dx = x - cx;
            int r = (int)(sqrtf((float)(dx * dx + dy2)) + 0.5f);
            int a = (r <= maxR) ? m->glowTab[r] : 0;
            int av = a * 16 + bayerRow[x & 3]; /* 16x oversampled + ordered dither */
            row[x * 4 + 0] = (unsigned char)(BG_B + (db * av + (db >= 0 ? 2040 : -2040)) / 4080);
            row[x * 4 + 1] = (unsigned char)(BG_G + (dg * av + (dg >= 0 ? 2040 : -2040)) / 4080);
            row[x * 4 + 2] = (unsigned char)(BG_R + (dr * av + (dr >= 0 ? 2040 : -2040)) / 4080);
            row[x * 4 + 3] = 0;
        }
        SetDIBitsToDevice(hdc, x0, y, (DWORD)(x1 - x0 + 1), 1, x0, 0, 0, 1,
                          row, &bmi, DIB_RGB_COLORS);
    }
}

/* ------------------------------------------------------------------------- */
/* Painting                                                                   */
/* ------------------------------------------------------------------------- */

static MonitorWin *find_monitor(HWND hwnd) {
    for (int i = 0; i < g_monCount; ++i) {
        if (g_mons[i].hwnd == hwnd) return &g_mons[i];
    }
    return NULL;
}

static void ensure_fonts(MonitorWin *m) {
    float s = (float)m->dpi / 96.0f;
    float cssW = (float)m->w * 96.0f / (float)m->dpi;
    float timeCss = clamp_f(cssW * 0.11f, 64.0f, 148.0f);
    float dateCss = clamp_f(cssW * 0.016f, 14.0f, 22.0f);
    int timePx = (int)(timeCss * s + 0.5f);
    int datePx = (int)(dateCss * s + 0.5f);
    if (timePx < 10) timePx = 10;
    if (datePx < 8) datePx = 8;

    if (m->fontTime && m->fontDate && m->timePx == timePx && m->datePx == datePx) return;

    if (m->fontTime) DeleteObject(m->fontTime);
    if (m->fontDate) DeleteObject(m->fontDate);

    m->timePx = timePx;
    m->datePx = datePx;
    m->fontTime = CreateFontW(-timePx, 0, 0, 0, FW_LIGHT, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    m->fontDate = CreateFontW(-datePx, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                              DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static void paint_to_dc(MonitorWin *m, HDC hdc, int w, int h) {
    if (w <= 0 || h <= 0) return;
    ensure_fonts(m);

    RECT full;
    full.left = 0;
    full.top = 0;
    full.right = w;
    full.bottom = h;
    FillRect(hdc, &full, g_bgBrush);

    /* Centered glow: 54vmax CSS circle, blurred, opacity .22, at native
     * resolution (no stretching; see ensure_glow/paint_glow). */
    ensure_glow(m);
    paint_glow(hdc, m, w, h);

    float s = (float)m->dpi / 96.0f;
    int margin = (int)(16.0f * s + 0.5f);
    int dateLineH = (int)((float)m->datePx * 1.33f + 0.5f);
    int totalH = m->timePx + margin + dateLineH;
    int top = (h - totalH) / 2;

    int saved = SaveDC(hdc);
    SetBkMode(hdc, TRANSPARENT);

    /* Time. Note: GetTextExtentPoint32W includes the letter-spacing after
     * every character (including the last), so subtract one extra to center
     * the visible glyph run optically. */
    SelectObject(hdc, m->fontTime);
    TEXTMETRICW tm;
    GetTextMetricsW(hdc, &tm);
    SetTextColor(hdc, RGB(TIME_R, TIME_G, TIME_B));
    int timeExtra = (int)(0.06f * (float)m->timePx + 0.5f);
    SetTextCharacterExtra(hdc, timeExtra);
    SIZE tsz;
    if (GetTextExtentPoint32W(hdc, g_timeStr, (int)wcslen(g_timeStr), &tsz)) {
        int tx = (w - (tsz.cx - timeExtra)) / 2;
        int ty = top + (m->timePx - tm.tmHeight) / 2;
        TextOutW(hdc, tx, ty, g_timeStr, (int)wcslen(g_timeStr));
    }

    /* Date */
    SelectObject(hdc, m->fontDate);
    GetTextMetricsW(hdc, &tm);
    SetTextColor(hdc, RGB(DATE_R, DATE_G, DATE_B));
    int dateExtra = (int)(0.24f * (float)m->datePx + 0.5f);
    SetTextCharacterExtra(hdc, dateExtra);
    SIZE dsz;
    if (GetTextExtentPoint32W(hdc, g_dateStr, (int)wcslen(g_dateStr), &dsz)) {
        int dx = (w - (dsz.cx - dateExtra)) / 2;
        int dy = top + m->timePx + margin + (dateLineH - tm.tmHeight) / 2;
        TextOutW(hdc, dx, dy, g_dateStr, (int)wcslen(g_dateStr));
    }

    RestoreDC(hdc, saved);
}

/* ------------------------------------------------------------------------- */
/* Window procedures                                                          */
/* ------------------------------------------------------------------------- */

static LRESULT CALLBACK wallpaper_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATEANDEAT;
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        MonitorWin *m = find_monitor(hwnd);
        if (m) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            paint_to_dc(m, hdc, rc.right - rc.left, rc.bottom - rc.top);
            if (g_logPath[0]) {
                wchar_t detail[320];
                swprintf(detail, 320, L"time=%ls date=%ls %dx%d", g_timeStr, g_dateStr, m->w, m->h);
                log_event(L"paint", detail);
            }
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {
        MonitorWin *m = find_monitor(hwnd);
        if (m) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            paint_to_dc(m, (HDC)wp, rc.right - rc.left, rc.bottom - rc.top);
        }
        return 0;
    }
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS *wpos = (WINDOWPOS *)lp;
        if (wpos) wpos->flags |= SWP_NOACTIVATE;
        return 0;
    }
    case WM_DPICHANGED: {
        MonitorWin *m = find_monitor(hwnd);
        if (m) {
            UINT dpi = HIWORD(wp);
            if (dpi < 96) dpi = 96;
            if (m->dpi != dpi) {
                m->dpi = dpi;
                ensure_fonts(m);
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    }
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------------- */
/* Desktop embedding (mirrors crates/desktop-host/src/embed.rs)               */
/* ------------------------------------------------------------------------- */

typedef struct {
    HWND parent;
    HWND insertAfter;
    int  raised;
} DesktopTarget;

typedef struct {
    HWND owner;
    HWND siblingWorkerW;
} EnumSearch;

static BOOL CALLBACK find_defview_owner_proc(HWND hwnd, LPARAM lp) {
    EnumSearch *st = (EnumSearch *)lp;
    if (!st->owner) {
        HWND dv = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
        if (dv) {
            st->owner = hwnd;
            HWND w = FindWindowExW(NULL, hwnd, L"WorkerW", NULL);
            if (w) st->siblingWorkerW = w;
            return FALSE;
        }
    }
    return TRUE;
}

static int probe_desktop_target(DesktopTarget *t) {
    memset(t, 0, sizeof(*t));
    HWND progman = FindWindowW(L"Progman", NULL);
    if (!progman) return 0;

    DWORD_PTR res = 0;
    SendMessageTimeoutW(progman, 0x052C, 0xD, 0x1, SMTO_NORMAL, 1000, &res);

    LONG_PTR ex = GetWindowLongPtrW(progman, GWL_EXSTYLE);
    int noRedir = (ex & WS_EX_NOREDIRECTIONBITMAP) != 0;
    HWND defview = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
    HWND childWorkerW = FindWindowExW(progman, NULL, L"WorkerW", NULL);

    if (!defview && !childWorkerW) {
        SendMessageTimeoutW(progman, 0x052C, 0, 0, SMTO_NORMAL, 1000, &res);
        ex = GetWindowLongPtrW(progman, GWL_EXSTYLE);
        noRedir = (ex & WS_EX_NOREDIRECTIONBITMAP) != 0;
        defview = FindWindowExW(progman, NULL, L"SHELLDLL_DefView", NULL);
        childWorkerW = FindWindowExW(progman, NULL, L"WorkerW", NULL);
    }

    EnumSearch es;
    es.owner = NULL;
    es.siblingWorkerW = NULL;
    EnumWindows(find_defview_owner_proc, (LPARAM)&es);
    HWND siblingWorkerW = es.siblingWorkerW;

    if (defview && (noRedir || childWorkerW)) {
        /* Windows 11 24H2+ Raised Desktop */
        t->parent = progman;
        t->insertAfter = defview;
        t->raised = 1;
        return 1;
    }
    if (siblingWorkerW) {
        /* Windows 10 / Windows 11 <= 23H2 classic WorkerW sibling */
        t->parent = siblingWorkerW;
        t->insertAfter = NULL;
        t->raised = 0;
        return 1;
    }
    if (childWorkerW) {
        /* Fallback: Progman child WorkerW */
        t->parent = childWorkerW;
        t->insertAfter = NULL;
        t->raised = 0;
        return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Monitor windows lifecycle                                                  */
/* ------------------------------------------------------------------------- */

typedef struct {
    RECT rc;
    UINT dpi;
    HMONITOR hmon;
} MonDesc;

static MonDesc g_desc[MAX_MONITORS];
static int g_descCount = 0;

static UINT query_monitor_dpi(HMONITOR hm, HWND fallbackHwnd) {
    UINT dpi = 96;
    if (pGetDpiForMonitor && hm) {
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(pGetDpiForMonitor(hm, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx >= 96) {
            dpi = dx;
            return dpi;
        }
    }
    if (pGetDpiForWindow && fallbackHwnd) {
        UINT d = pGetDpiForWindow(fallbackHwnd);
        if (d >= 96) return d;
    }
    return dpi;
}

static BOOL CALLBACK enum_monitors_proc(HMONITOR hm, HDC hdc, LPRECT rc, LPARAM lp) {
    (void)hdc;
    (void)lp;
    if (g_descCount >= MAX_MONITORS) return FALSE;
    MONITORINFO mi;
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;
    g_desc[g_descCount].rc = mi.rcMonitor;
    g_desc[g_descCount].dpi = 0; /* resolved after window creation */
    g_desc[g_descCount].hmon = hm;
    (void)rc;
    ++g_descCount;
    return TRUE;
}

static void destroy_monitor_windows(void) {
    g_destroying = 1;
    for (int i = 0; i < g_monCount; ++i) {
        MonitorWin *m = &g_mons[i];
        if (m->fontTime) { DeleteObject(m->fontTime); m->fontTime = NULL; }
        if (m->fontDate) { DeleteObject(m->fontDate); m->fontDate = NULL; }
        if (m->glowTab) { HeapFree(GetProcessHeap(), 0, m->glowTab); m->glowTab = NULL; }
        if (m->hwnd && IsWindow(m->hwnd)) {
            DestroyWindow(m->hwnd);
        }
    }
    memset(g_mons, 0, sizeof(g_mons));
    g_monCount = 0;
    g_destroying = 0;
    g_desktopParent = NULL;
    g_insertAfter = NULL;
    g_raisedMode = 0;
}

static void arm_tick_timer(void) {
    if (!g_msgWnd) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    DWORD period = g_showSeconds ? 1000u : 60000u;
    DWORD elapsed = g_showSeconds ? (DWORD)st.wMilliseconds
                                  : (DWORD)(st.wSecond * 1000u + st.wMilliseconds);
    DWORD delay = (elapsed < period) ? (period - elapsed) : 20u;
    if (delay < 20u) delay = 20u;
    SetTimer(g_msgWnd, TIMER_TICK, delay, NULL);
}

static int create_monitor_window(MonitorWin *m, const MonDesc *d) {
    memset(m, 0, sizeof(*m));
    int w = d->rc.right - d->rc.left;
    int h = d->rc.bottom - d->rc.top;
    if (w <= 0 || h <= 0) return 0;

    DWORD ex = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TRANSPARENT;
    if (g_raisedMode) ex |= WS_EX_LAYERED;
    DWORD style = WS_POPUP | WS_CLIPCHILDREN | WS_CLIPSIBLINGS | WS_VISIBLE;

    HWND hwnd = CreateWindowExW(ex, WALLPAPER_CLASS, L"Minimal Horizon Clock", style,
                                d->rc.left, d->rc.top, w, h, NULL, NULL, g_hinst, NULL);
    if (!hwnd) return 0;

    LONG_PTR st = GetWindowLongPtrW(hwnd, GWL_STYLE);
    st = (st & ~(LONG_PTR)(WS_POPUP | WS_CAPTION | WS_THICKFRAME)) | WS_CHILD;
    SetWindowLongPtrW(hwnd, GWL_STYLE, st);

    if (g_raisedMode) {
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
    }

    SetParent(hwnd, g_desktopParent);

    POINT pts[2];
    pts[0].x = d->rc.left;
    pts[0].y = d->rc.top;
    pts[1].x = d->rc.right;
    pts[1].y = d->rc.bottom;
    MapWindowPoints(NULL, g_desktopParent, pts, 2);
    int lw = pts[1].x - pts[0].x;
    int lh = pts[1].y - pts[0].y;

    UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW;
    HWND after = g_insertAfter;
    if (!after) flags |= SWP_NOZORDER;
    if (!SetWindowPos(hwnd, after, pts[0].x, pts[0].y, lw, lh, flags)) {
        DestroyWindow(hwnd);
        return 0;
    }

    m->hwnd = hwnd;
    m->rc = d->rc;
    m->w = lw;
    m->h = lh;
    m->dpi = query_monitor_dpi(d->hmon, hwnd);
    if (m->dpi < 96) m->dpi = 96;
    ensure_fonts(m);

    InvalidateRect(hwnd, NULL, FALSE);
    UpdateWindow(hwnd);
    return 1;
}

static void rebuild_all(void) {
    KillTimer(g_msgWnd, TIMER_TICK);
    KillTimer(g_msgWnd, TIMER_RETRY);
    destroy_monitor_windows();

    DesktopTarget t;
    if (!probe_desktop_target(&t)) {
        log_event(L"embed", L"probe-failed");
        SetTimer(g_msgWnd, TIMER_RETRY, 1000, NULL);
        return;
    }
    g_desktopParent = t.parent;
    g_insertAfter = t.insertAfter;
    g_raisedMode = t.raised;
    if (g_logPath[0]) {
        wchar_t cls[64] = L"?";
        GetClassNameW(t.parent, cls, 64);
        wchar_t detail[160];
        swprintf(detail, 160, L"parent=%ls raised=%d insertAfter=%d", cls, t.raised, t.insertAfter ? 1 : 0);
        log_event(L"embed", detail);
    }

    g_descCount = 0;
    EnumDisplayMonitors(NULL, NULL, enum_monitors_proc, 0);

    /* Diagnostic: pretend there is a second display to the right of the first
     * one, exercising the multi-monitor window path on single-monitor setups. */
    if (g_debugDupMonitors && g_descCount >= 1 && g_descCount < MAX_MONITORS) {
        MonDesc dup = g_desc[0];
        int shift = dup.rc.right - dup.rc.left;
        dup.rc.left += shift;
        dup.rc.right += shift;
        dup.hmon = NULL;
        g_desc[g_descCount++] = dup;
    }

    g_monCount = 0;
    for (int i = 0; i < g_descCount && g_monCount < MAX_MONITORS; ++i) {
        if (create_monitor_window(&g_mons[g_monCount], &g_desc[i])) {
            ++g_monCount;
        }
    }
    if (g_monCount == 0) {
        SetTimer(g_msgWnd, TIMER_RETRY, 1000, NULL);
        return;
    }

    update_strings(1);
    for (int i = 0; i < g_monCount; ++i) {
        InvalidateRect(g_mons[i].hwnd, NULL, FALSE);
        UpdateWindow(g_mons[i].hwnd);
    }
    trim_working_set();
    arm_tick_timer();
}

static void on_tick(void) {
    int changed = update_strings(0);
    if (g_logPath[0]) {
        wchar_t detail[320];
        swprintf(detail, 320, L"changed=%d time=%ls date=%ls", changed, g_timeStr, g_dateStr);
        log_event(L"tick", detail);
    }

    int needRebuild = 0;
    if (g_monCount == 0 || !g_desktopParent || !IsWindow(g_desktopParent)) {
        needRebuild = 1;
    } else {
        for (int i = 0; i < g_monCount; ++i) {
            HWND hwnd = g_mons[i].hwnd;
            if (!hwnd || !IsWindow(hwnd) || GetParent(hwnd) != g_desktopParent) {
                needRebuild = 1;
                break;
            }
        }
    }
    if (!needRebuild && g_insertAfter) {
        if (!IsWindow(g_insertAfter)) {
            needRebuild = 1;
        } else {
            for (int i = 0; i < g_monCount; ++i) {
                HWND hwnd = g_mons[i].hwnd;
                /* Re-pin strictly behind SHELLDLL_DefView if floated above it. */
                if (GetWindow(hwnd, GW_HWNDPREV) == NULL) {
                    SetWindowPos(hwnd, g_insertAfter, 0, 0, 0, 0,
                                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                }
            }
        }
    }

    if (needRebuild) {
        rebuild_all();
        return;
    }

    if (changed) {
        for (int i = 0; i < g_monCount; ++i) {
            InvalidateRect(g_mons[i].hwnd, NULL, FALSE);
            UpdateWindow(g_mons[i].hwnd);
        }
        trim_working_set();
    }
    arm_tick_timer();
}

static void schedule_rebuild(UINT delayMs) {
    if (!g_msgWnd) return;
    SetTimer(g_msgWnd, TIMER_REBUILD, delayMs, NULL);
}

static LRESULT CALLBACK msg_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_taskbarCreatedMsg && msg == g_taskbarCreatedMsg) {
        log_event(L"msg", L"taskbar-created");
        schedule_rebuild(200);
        return 0;
    }
    switch (msg) {
    case WM_TIMER:
        if (wp == TIMER_TICK) {
            KillTimer(hwnd, TIMER_TICK);
            on_tick();
        } else if (wp == TIMER_REBUILD) {
            KillTimer(hwnd, TIMER_REBUILD);
            log_event(L"msg", L"timer-rebuild");
            rebuild_all();
        } else if (wp == TIMER_RETRY) {
            KillTimer(hwnd, TIMER_RETRY);
            if (g_monCount == 0) rebuild_all();
        }
        return 0;
    case WM_DISPLAYCHANGE:
        log_event(L"msg", L"displaychange");
        schedule_rebuild(250);
        return 0;
    case WM_DPICHANGED:
        log_event(L"msg", L"dpichanged");
        schedule_rebuild(250);
        return 0;
    case WM_TIMECHANGE: {
        log_event(L"msg", L"timechange");
        update_strings(1);
        for (int i = 0; i < g_monCount; ++i) {
            InvalidateRect(g_mons[i].hwnd, NULL, FALSE);
            UpdateWindow(g_mons[i].hwnd);
        }
        arm_tick_timer();
        return 0;
    }
    case WM_POWERBROADCAST:
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND ||
            wp == PBT_APMQUERYSUSPEND) {
            log_event(L"msg", wp == PBT_APMQUERYSUSPEND ? L"power-suspend" : L"power-resume");
            update_strings(1);
            for (int i = 0; i < g_monCount; ++i) {
                InvalidateRect(g_mons[i].hwnd, NULL, FALSE);
                UpdateWindow(g_mons[i].hwnd);
            }
            arm_tick_timer();
        }
        return TRUE;
    case WM_SETTINGCHANGE:
        /* Locale / date-format changes: rebuild the date picture lazily. */
        g_datePattern[0] = 0;
        update_strings(1);
        for (int i = 0; i < g_monCount; ++i) {
            InvalidateRect(g_mons[i].hwnd, NULL, FALSE);
            UpdateWindow(g_mons[i].hwnd);
        }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_ENDSESSION:
        if (wp) PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

/* ------------------------------------------------------------------------- */
/* Diagnostic modes: --render <bmp> [w h] and --dump <txt>                    */
/* ------------------------------------------------------------------------- */

static int write_file_bytes(const wchar_t *path, const void *data, DWORD size) {
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD written = 0;
    BOOL ok = WriteFile(h, data, size, &written, NULL);
    CloseHandle(h);
    return ok && written == size;
}

static int render_bmp(const wchar_t *path, int w, int h) {
    if (w < 64 || h < 64 || w > 7680 || h > 4320) return 0;
    if (!g_bgBrush) g_bgBrush = CreateSolidBrush(RGB(BG_R, BG_G, BG_B));

    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; /* top-down */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void *bits = NULL;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bmp = CreateDIBSection(NULL, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!dc || !bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        return 0;
    }
    HGDIOBJ old = SelectObject(dc, bmp);

    MonitorWin m;
    memset(&m, 0, sizeof(m));
    m.dpi = 96;
    m.w = w;
    m.h = h;
    update_strings(1);
    paint_to_dc(&m, dc, w, h);
    GdiFlush();

    DWORD rowBytes = (DWORD)w * 4;
    DWORD imgBytes = rowBytes * (DWORD)h;
    BITMAPFILEHEADER fh;
    memset(&fh, 0, sizeof(fh));
    fh.bfType = 0x4D42; /* 'BM' */
    fh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    fh.bfSize = fh.bfOffBits + imgBytes;
    BITMAPINFOHEADER ih = bmi.bmiHeader;
    ih.biHeight = h; /* bottom-up file */
    ih.biSizeImage = imgBytes;

    unsigned char *out = (unsigned char *)HeapAlloc(GetProcessHeap(), 0,
                                                    (size_t)fh.bfOffBits + imgBytes);
    int ok = 0;
    if (out) {
        memcpy(out, &fh, sizeof(fh));
        memcpy(out + sizeof(fh), &ih, sizeof(ih));
        const unsigned char *src = (const unsigned char *)bits;
        unsigned char *dst = out + fh.bfOffBits;
        for (int y = 0; y < h; ++y) {
            memcpy(dst + (size_t)y * rowBytes, src + (size_t)(h - 1 - y) * rowBytes, rowBytes);
        }
        ok = write_file_bytes(path, out, fh.bfSize);
        HeapFree(GetProcessHeap(), 0, out);
    }

    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
    if (m.fontTime) DeleteObject(m.fontTime);
    if (m.fontDate) DeleteObject(m.fontDate);
    if (m.glowTab) HeapFree(GetProcessHeap(), 0, m.glowTab);
    return ok;
}

static int dump_info(const wchar_t *path) {
    if (!g_datePattern[0]) build_date_pattern();
    update_strings(1);
    SYSTEMTIME now;
    GetLocalTime(&now);
    wchar_t text[1024];
    swprintf(text, 1024,
             L"accent=%.3f %.3f %.3f\r\n"
             L"use24h=%d\r\n"
             L"showSeconds=%d\r\n"
             L"datePattern=%ls\r\n"
             L"time=%ls\r\n"
             L"date=%ls\r\n"
             L"now=%04u-%02u-%02u %02u:%02u:%02u\r\n",
             (double)g_accentR, (double)g_accentG, (double)g_accentB,
             g_use24h, g_showSeconds, g_datePattern, g_timeStr, g_dateStr,
             (unsigned)now.wYear, (unsigned)now.wMonth, (unsigned)now.wDay,
             (unsigned)now.wHour, (unsigned)now.wMinute, (unsigned)now.wSecond);
    char utf8[2048];
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, 2048, NULL, NULL);
    if (n <= 0) return 0;
    unsigned char buf[2050];
    buf[0] = 0xEF;
    buf[1] = 0xBB;
    buf[2] = 0xBF;
    memcpy(buf + 3, utf8, (size_t)n);
    return write_file_bytes(path, buf, (DWORD)n + 3);
}

/* ------------------------------------------------------------------------- */
/* Entry point                                                                */
/* ------------------------------------------------------------------------- */

static void resolve_dynamic_apis(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32) {
        pSetProcessDpiAwarenessContext = (PFN_SetProcessDpiAwarenessContext)(void *)
            GetProcAddress(user32, "SetProcessDpiAwarenessContext");
        pGetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(user32, "GetDpiForWindow");
    }
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        pGetDpiForMonitor = (PFN_GetDpiForMonitor)(void *)GetProcAddress(shcore, "GetDpiForMonitor");
        /* Intentionally keep shcore loaded for process lifetime (one tiny module). */
    }
}

static void enable_low_power_mode(void) {
    SetPriorityClass(GetCurrentProcess(), BELOW_NORMAL_PRIORITY_CLASS);
    MH_POWER_THROTTLING_STATE pts;
    pts.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pts.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    pts.StateMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    /* EcoQoS: let the scheduler keep this process on low-power cores/states. */
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &pts, sizeof(pts));
}

int WINAPI WinMain(HINSTANCE hinst, HINSTANCE prev, LPSTR cmd, int show) {
    (void)prev;
    (void)cmd;
    (void)show;
    g_hinst = hinst;

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 1;

    /* --quit: ask a running instance to exit cleanly. */
    for (int i = 1; i < argc; ++i) {
        if (!_wcsicmp(argv[i], L"--quit")) {
            HWND h = FindWindowW(MSG_CLASS, NULL);
            int ok = 0;
            if (h) {
                PostMessageW(h, WM_CLOSE, 0, 0);
                ok = 1;
            }
            LocalFree(argv);
            return ok ? 0 : 1;
        }
        if (!_wcsicmp(argv[i], L"--log") && i + 1 < argc) {
            wcsncpy(g_logPath, argv[i + 1], MAX_PATH + 31);
            g_logPath[MAX_PATH + 31] = 0;
            ++i;
        }
        if (!_wcsicmp(argv[i], L"--debug-dup-monitors")) {
            g_debugDupMonitors = 1;
        }
    }

    load_config();

    if (argc >= 3 && !_wcsicmp(argv[1], L"--dump")) {
        int ok = dump_info(argv[2]);
        LocalFree(argv);
        return ok ? 0 : 2;
    }
    if (argc >= 3 && !_wcsicmp(argv[1], L"--render")) {
        int w = 1600, h = 900;
        if (argc >= 5) {
            w = _wtoi(argv[3]);
            h = _wtoi(argv[4]);
        }
        g_bgBrush = CreateSolidBrush(RGB(BG_R, BG_G, BG_B));
        int ok = render_bmp(argv[2], w, h);
        LocalFree(argv);
        return ok ? 0 : 2;
    }

    LocalFree(argv);

    /* Single instance (per interactive session). */
    HANDLE mutex = CreateMutexW(NULL, FALSE, MUTEX_NAME);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }

    if (pSetProcessDpiAwarenessContext) {
        pSetProcessDpiAwarenessContext((HANDLE)-4); /* PER_MONITOR_AWARE_V2 */
    } else {
        SetProcessDPIAware();
    }
    resolve_dynamic_apis();
    enable_low_power_mode();

    g_bgBrush = CreateSolidBrush(RGB(BG_R, BG_G, BG_B));

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wallpaper_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = NULL;
    wc.hbrBackground = NULL;
    wc.lpszClassName = WALLPAPER_CLASS;
    if (!RegisterClassExW(&wc)) {
        return 3;
    }

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = msg_wnd_proc;
    wc.hInstance = hinst;
    wc.lpszClassName = MSG_CLASS;
    if (!RegisterClassExW(&wc)) {
        return 3;
    }

    g_taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    /* Hidden top-level (not message-only) window so Explorer broadcasts
     * (TaskbarCreated, WM_DISPLAYCHANGE, WM_SETTINGCHANGE) reach us. */
    g_msgWnd = CreateWindowExW(0, MSG_CLASS, L"Minimal Horizon Clock Host",
                               WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL, hinst, NULL);
    if (!g_msgWnd) {
        return 3;
    }

    rebuild_all();
    log_event(L"start", L"");

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    KillTimer(g_msgWnd, TIMER_TICK);
    KillTimer(g_msgWnd, TIMER_REBUILD);
    KillTimer(g_msgWnd, TIMER_RETRY);
    destroy_monitor_windows();
    if (g_msgWnd) DestroyWindow(g_msgWnd);
    if (g_rowBuf) HeapFree(GetProcessHeap(), 0, g_rowBuf);
    if (g_bgBrush) DeleteObject(g_bgBrush);
    if (mutex) CloseHandle(mutex);
    return 0;
}
