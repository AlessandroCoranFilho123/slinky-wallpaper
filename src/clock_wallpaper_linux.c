/*
 * SlinkyWallpaper - Slinky Wallpaper (Linux edition)
 * ---------------------------------------------------------------------------
 * X11 port of the Horizon Clock wallpaper: a native, single-purpose renderer
 * that draws behind desktop icons using an EWMH desktop-type window
 * (_NET_WM_WINDOW_TYPE_DESKTOP). Works on X11 sessions and under XWayland.
 *
 * Same visual spec and configuration keys as the Windows build:
 *   - background #090d14
 *   - centered radial accent glow (54vmax circle, blur 90px, opacity 0.22)
 *   - time: clamp(64px, 11vw, 148px), light weight, letter-spacing 0.06em
 *   - date: clamp(14px, 1.6vw, 22px), letter-spacing 0.24em, uppercase
 *   - clock.ini: accent, use24h, showseconds (trim is accepted for parity)
 *
 * Keeps the Windows build light: no browser, no GPU, no animation loop,
 * one timer wake per minute (per second with showSeconds=1), one scanline
 * buffer for the glow and repaint only when the rendered text changes.
 *
 * Build: make (see Makefile). Dependencies: libX11, libXext, libXrandr,
 * Cairo, Pango/PangoCairo.
 */

#define _GNU_SOURCE

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/shape.h>
#include <cairo/cairo-xlib.h>
#include <cairo/cairo.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <pango/pango.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

/* ------------------------------------------------------------------------- */
/* Constants                                                                  */
/* ------------------------------------------------------------------------- */

#define WINDOW_TITLE      "Slinky Wallpaper"
#define WM_CLASS_NAME     "slinky-wallpaper"
#define WM_CLASS_CLASS    "SlinkyWallpaper"
#define MUTEX_FILE        "slinky-wallpaper.lock"

#define GLOW_TAB_MAX      4096
#define MAX_MONITORS      8
#define PATH_CAP          4096
#define CONFIG_CAP        65536

#define BG_R 9
#define BG_G 13
#define BG_B 20
#define TIME_R 248
#define TIME_G 250
#define TIME_B 252
#define DATE_R 157
#define DATE_G 162
#define DATE_B 170

/* ------------------------------------------------------------------------- */
/* State                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    Window  win;
    int     x, y, w, h;
    double  dpi;
    unsigned char *glow;   /* alpha(r) radial profile, one byte per device px */
    int     glow_len;
    cairo_surface_t *surface;
} Monitor;

typedef struct {
    int x, y, w, h;
} MonDesc;

typedef struct {
    Display  *dpy;
    int       screen;
    Window    root;
    Visual   *visual;
    int       depth;
    Colormap  cmap;
    unsigned long bg_pixel;
    double    dpi;

    Atom wm_type, wm_state, wm_desktop;
    Atom type_desktop, state_below, state_sticky, state_skip_taskbar, state_skip_pager;
    int  shape_ok;
    int  rr_event_base;
    int  rr_error_base;

    Monitor mon[MAX_MONITORS];
    int     mon_count;
} App;

/* Config (defaults + overrides from clock.ini) */
static double g_accentR = 0.23;
static double g_accentG = 0.51;
static double g_accentB = 0.96;
static int    g_use24h = 1;
static int    g_showSeconds = 0;
static int    g_trimWorkingSet = 1;
static char   g_fontFamily[128] = "";
static char   g_loadedFontFamily[128] = "";

/* Rendered strings */
static char  g_timeStr[32] = "";
static char  g_dateStr[256] = "";
static char  g_datePattern[192] = "";
static int   g_dateYear = 0, g_dateMonth = 0, g_dateDay = 0;

/* Optional diagnostic log (--log <file>); disabled by default. */
static char g_logPath[PATH_CAP] = "";
static int  g_debugDupMonitors = 0;

static volatile sig_atomic_t g_quit_requested = 0;

/* ------------------------------------------------------------------------- */
/* Small helpers                                                              */
/* ------------------------------------------------------------------------- */

static double clamp_d(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static void on_signal(int sig) {
    (void)sig;
    g_quit_requested = 1;
}

static void log_line(const char *text) {
    if (!g_logPath[0]) return;
    int fd = open(g_logPath, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) return;
    size_t n = strlen(text);
    size_t off = 0;
    while (off < n) {
        ssize_t w = write(fd, text + off, n - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
    (void)write(fd, "\n", 1);
    close(fd);
}

static void log_event(const char *kind, const char *detail) {
    if (!g_logPath[0]) return;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char line[1024];
    snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d %s %s",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, kind, detail ? detail : "");
    log_line(line);
}

static int read_text_file(const char *path, char **out) {
    *out = NULL;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 0 || st.st_size > CONFIG_CAP) {
        close(fd);
        return 0;
    }
    size_t size = (size_t)st.st_size;
    unsigned char *raw = (unsigned char *)malloc(size + 2);
    if (!raw) { close(fd); return 0; }
    size_t got = 0;
    while (got < size) {
        ssize_t r = read(fd, raw + got, size - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    raw[got] = 0;
    raw[got + 1] = 0;

    if (got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE) {
        /* UTF-16LE BOM -> UTF-8 (parity with the Windows parser). */
        size_t units = (got - 2) / 2;
        const unsigned char *p = raw + 2;
        char *utf8 = (char *)malloc(units * 4 + 1);
        if (!utf8) { free(raw); return 0; }
        size_t o = 0;
        for (size_t i = 0; i < units; ++i) {
            uint32_t cp = (uint32_t)p[i * 2] | ((uint32_t)p[i * 2 + 1] << 8);
            if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units) {
                uint32_t lo = (uint32_t)p[(i + 1) * 2] | ((uint32_t)p[(i + 1) * 2 + 1] << 8);
                if (lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    ++i;
                }
            }
            if (cp < 0x80) {
                utf8[o++] = (char)cp;
            } else if (cp < 0x800) {
                utf8[o++] = (char)(0xC0 | (cp >> 6));
                utf8[o++] = (char)(0x80 | (cp & 0x3F));
            } else if (cp < 0x10000) {
                utf8[o++] = (char)(0xE0 | (cp >> 12));
                utf8[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[o++] = (char)(0x80 | (cp & 0x3F));
            } else {
                utf8[o++] = (char)(0xF0 | (cp >> 18));
                utf8[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
                utf8[o++] = (char)(0x80 | ((cp >> 6) & 0x3F));
                utf8[o++] = (char)(0x80 | (cp & 0x3F));
            }
        }
        utf8[o] = 0;
        free(raw);
        *out = utf8;
        return 1;
    }

    size_t off = 0;
    if (got >= 3 && raw[0] == 0xEF && raw[1] == 0xBB && raw[2] == 0xBF) off = 3;
    size_t len = got - off;
    char *utf8 = (char *)malloc(len + 1);
    if (!utf8) { free(raw); return 0; }
    memcpy(utf8, raw + off, len);
    utf8[len] = 0;
    free(raw);
    *out = utf8;
    return 1;
}

static int write_file_bytes(const char *path, const void *data, size_t size) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return 0;
    const unsigned char *p = (const unsigned char *)data;
    size_t off = 0;
    int ok = 1;
    while (off < size) {
        ssize_t w = write(fd, p + off, size - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        if (w == 0) { ok = 0; break; }
        off += (size_t)w;
    }
    close(fd);
    return ok;
}

static void get_exe_dir(char *out, size_t cap) {
    if (cap == 0) return;
    out[0] = 0;
    char buf[PATH_CAP];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return;
    buf[n] = 0;
    char *slash = strrchr(buf, '/');
    if (!slash) return;
    *slash = 0;
    snprintf(out, cap, "%s", buf);
}

static const char *home_dir(void) {
    const char *h = getenv("HOME");
    if (h && *h) return h;
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_dir && *pw->pw_dir) return pw->pw_dir;
    return "/tmp";
}

static void xdg_config_path(char *out, size_t cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        snprintf(out, cap, "%s/slinky-wallpaper/clock.ini", xdg);
    } else {
        snprintf(out, cap, "%s/.config/slinky-wallpaper/clock.ini", home_dir());
    }
}

static void runtime_path(char *out, size_t cap) {
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && *xdg) {
        snprintf(out, cap, "%s/%s", xdg, MUTEX_FILE);
    } else {
        snprintf(out, cap, "/tmp/%s-%ld", MUTEX_FILE, (long)getuid());
    }
}

/* ------------------------------------------------------------------------- */
/* Config (clock.ini)                                                         */
/* ------------------------------------------------------------------------- */

static char *trim_ws(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') ++s;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n')) {
        s[--n] = 0;
    }
    return s;
}

static int parse_bool_value(const char *v) {
    if (!strcasecmp(v, "1") || !strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on"))
        return 1;
    if (!strcasecmp(v, "0") || !strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcasecmp(v, "off"))
        return 0;
    return atoi(v) != 0;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void parse_accent_value(const char *v) {
    if (v[0] == '#' && strlen(v) >= 7) {
        int h[6];
        for (int i = 0; i < 6; ++i) {
            h[i] = hex_nibble(v[1 + i]);
            if (h[i] < 0) return;
        }
        g_accentR = (double)((h[0] << 4) | h[1]) / 255.0;
        g_accentG = (double)((h[2] << 4) | h[3]) / 255.0;
        g_accentB = (double)((h[4] << 4) | h[5]) / 255.0;
        return;
    }
    char buf[128];
    snprintf(buf, sizeof(buf), "%s", v);
    for (char *p = buf; *p; ++p) {
        if (*p == ',') *p = ' ';
    }
    char *e1 = NULL, *e2 = NULL, *e3 = NULL;
    double r = strtod(buf, &e1);
    if (!e1 || e1 == buf) return;
    double g = strtod(e1, &e2);
    if (!e2 || e2 == e1) return;
    double b = strtod(e2, &e3);
    if (!e3 || e3 == e2) return;
    g_accentR = clamp_d(r, 0.0, 1.0);
    g_accentG = clamp_d(g, 0.0, 1.0);
    g_accentB = clamp_d(b, 0.0, 1.0);
}

static void load_config(void) {
    char path[PATH_CAP];
    char *buf = NULL;

    const char *env = getenv("SLINKY_WALLPAPER_CONFIG");
    if (env && *env) {
        snprintf(path, sizeof(path), "%s", env);
        read_text_file(path, &buf);
    }
    if (!buf) {
        xdg_config_path(path, sizeof(path));
        read_text_file(path, &buf);
    }
    if (!buf) {
        char dir[PATH_CAP];
        get_exe_dir(dir, sizeof(dir));
        if (dir[0]) {
            snprintf(path, sizeof(path), "%s/clock.ini", dir);
            read_text_file(path, &buf);
        }
    }
    if (!buf) return;

    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char *s = trim_ws(line);
        if (!*s || *s == '#' || *s == ';' || *s == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim_ws(s);
        char *val = trim_ws(eq + 1);
        if (!strcasecmp(key, "accent") || !strcasecmp(key, "schemecolor")) {
            parse_accent_value(val);
        } else if (!strcasecmp(key, "use24h")) {
            g_use24h = parse_bool_value(val);
        } else if (!strcasecmp(key, "showseconds")) {
            g_showSeconds = parse_bool_value(val);
        } else if (!strcasecmp(key, "trim")) {
            g_trimWorkingSet = parse_bool_value(val); /* accepted for parity; no-op */
        } else if (!strcasecmp(key, "font")) {
            snprintf(g_fontFamily, sizeof(g_fontFamily), "%s", val);
        }
    }
    free(buf);
}

/* ------------------------------------------------------------------------- */
/* Time + locale date formatting                                              */
/* ------------------------------------------------------------------------- */

static void format_time_value(const struct tm *tm, char *out, size_t cap) {
    int h = tm->tm_hour;
    const char *suffix = "";
    if (!g_use24h) {
        suffix = (h >= 12) ? " PM" : " AM";
        h %= 12;
        if (h == 0) h = 12;
    }
    if (g_showSeconds) {
        snprintf(out, cap, "%02d:%02d:%02d%s", h, tm->tm_min, tm->tm_sec, suffix);
    } else {
        snprintf(out, cap, "%02d:%02d%s", h, tm->tm_min, suffix);
    }
}

/* Long localized date pattern built from the locale language. */
static void build_date_pattern(void) {
    const char *loc = setlocale(LC_TIME, NULL);
    if (!loc) loc = "C";
    if (!strncmp(loc, "pt", 2) || !strncmp(loc, "es", 2) || !strncmp(loc, "gl", 2) ||
        !strncmp(loc, "ca", 2)) {
        snprintf(g_datePattern, sizeof(g_datePattern), "%A, %d de %B");
    } else if (!strncmp(loc, "fr", 2)) {
        snprintf(g_datePattern, sizeof(g_datePattern), "%A %d %B");
    } else if (!strncmp(loc, "de", 2)) {
        snprintf(g_datePattern, sizeof(g_datePattern), "%A, %d. %B");
    } else if (!strncmp(loc, "it", 2) || !strncmp(loc, "nl", 2)) {
        snprintf(g_datePattern, sizeof(g_datePattern), "%A %d %B");
    } else {
        /* en, C, POSIX and fallback */
        snprintf(g_datePattern, sizeof(g_datePattern), "%A, %B %d");
    }
}

static void utf8_toupper(const char *in, char *out, size_t cap) {
    if (cap == 0) return;
    size_t o = 0;
    mbstate_t st;
    memset(&st, 0, sizeof(st));
    const char *p = in;
    size_t len = strlen(in);
    while (*p && o + 1 < cap) {
        wchar_t wc = 0;
        size_t n = mbrtowc(&wc, p, len, &st);
        if (n == (size_t)-1 || n == (size_t)-2 || n == 0) {
            memset(&st, 0, sizeof(st));
            if (!*p) break;
            p++;
            len--;
            continue;
        }
        wc = towupper(wc);
        char tmp[MB_LEN_MAX];
        mbstate_t st2;
        memset(&st2, 0, sizeof(st2));
        size_t m = wcrtomb(tmp, wc, &st2);
        if (m != (size_t)-1) {
            if (o + m >= cap) break;
            memcpy(out + o, tmp, m);
            o += m;
        }
        p += n;
        len -= n;
    }
    out[o] = 0;
}

static void format_date_value(const struct tm *tm, char *out, size_t cap) {
    if (!g_datePattern[0]) build_date_pattern();
    char tmp[256];
    tmp[0] = 0;
    size_t n = strftime(tmp, sizeof(tmp), g_datePattern, tm);
    if (n == 0) {
        snprintf(out, cap, "%02d/%02d", tm->tm_mday, tm->tm_mon + 1);
        return;
    }
    utf8_toupper(tmp, out, cap);
}

/* Recomputes the time/date strings. Returns 1 if anything changed. */
static int update_strings(int force) {
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);

    int changed = 0;
    char newTime[32];
    format_time_value(&tm, newTime, sizeof(newTime));
    if (force || strcmp(newTime, g_timeStr) != 0) {
        snprintf(g_timeStr, sizeof(g_timeStr), "%s", newTime);
        changed = 1;
    }

    if (force || !g_dateStr[0] ||
        tm.tm_year != g_dateYear || tm.tm_mon != g_dateMonth || tm.tm_mday != g_dateDay) {
        char newDate[256];
        format_date_value(&tm, newDate, sizeof(newDate));
        if (force || strcmp(newDate, g_dateStr) != 0) {
            snprintf(g_dateStr, sizeof(g_dateStr), "%s", newDate);
            changed = 1;
        }
        g_dateYear = tm.tm_year;
        g_dateMonth = tm.tm_mon;
        g_dateDay = tm.tm_mday;
    }
    return changed;
}

/* ------------------------------------------------------------------------- */
/* Glow: native-resolution radial profile (CSS #glow + blur(90px), op .22)   */
/* ------------------------------------------------------------------------- */

static const int g_bayer4[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

static void ensure_glow(Monitor *m) {
    if (m->glow) return;
    if (m->w <= 0 || m->h <= 0) return;

    const double scale = m->dpi / 96.0;
    const double vmax = (double)(m->w > m->h ? m->w : m->h);
    const double half = 0.27 * vmax;
    const double gradEnd = 0.7 * 1.41421356237 * half;
    const double sigma = 90.0 * scale;
    int maxR = (int)(half + 4.0 * sigma + 0.5);
    if (maxR < 8) maxR = 8;
    if (maxR > GLOW_TAB_MAX - 2) maxR = GLOW_TAB_MAX - 2;

    unsigned char *tab = (unsigned char *)calloc((size_t)maxR + 2, 1);
    if (!tab) return;

    const int PHI = 32;
    const double dphi = 6.2831853 / (double)PHI;
    const double inv2s2 = 1.0 / (2.0 * sigma * sigma);
    const double norm = 1.0 / (6.2831853 * sigma * sigma);
    const double dRho = 3.0;

    double h0 = 0.0;
    double prevH = 0.0;
    for (int r = 0; r <= maxR; r += 3) {
        double h = 0.0;
        for (double rho = dRho * 0.5; rho < half; rho += dRho) {
            double gsrc = 1.0 - rho / gradEnd;
            if (gsrc <= 0.0) break;
            double inner = 0.0;
            for (int k = 0; k < PHI; ++k) {
                double c = cos(dphi * (double)k);
                double d2 = (double)r * (double)r + rho * rho - 2.0 * (double)r * rho * c;
                inner += exp(-d2 * inv2s2);
            }
            h += gsrc * rho * inner;
        }
        h *= norm * dphi * dRho;
        if (r == 0) h0 = h;
        if (h0 > 0.0) {
            double a0 = 0.22 * prevH / h0;
            double a1 = 0.22 * h / h0;
            for (int i = 1; i <= 3; ++i) {
                int idx = r - 3 + i;
                if (idx < 0 || idx > maxR) continue;
                double a = a0 + (a1 - a0) * (double)i / 3.0;
                if (a < 0.0) a = 0.0;
                if (a > 1.0) a = 1.0;
                tab[idx] = (unsigned char)(a * 255.0 + 0.5);
            }
        }
        prevH = h;
    }

    m->glow = tab;
    m->glow_len = maxR + 1;
}

static void paint_glow(cairo_t *cr, Monitor *m, int w, int h) {
    if (!m->glow || m->glow_len <= 1) return;
    const int cx = w / 2;
    const int cy = h / 2;
    const int maxR = m->glow_len - 1;

    cairo_surface_t *row = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, 1);
    if (cairo_surface_status(row) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(row);
        return;
    }
    uint32_t *px = (uint32_t *)cairo_image_surface_get_data(row);
    int stride = cairo_image_surface_get_stride(row);

    const int ar = (int)(g_accentR * 255.0 + 0.5);
    const int ag = (int)(g_accentG * 255.0 + 0.5);
    const int ab = (int)(g_accentB * 255.0 + 0.5);
    const int dr = ar - BG_R, dg = ag - BG_G, db = ab - BG_B;

    int y0 = cy - maxR; if (y0 < 0) y0 = 0;
    int y1 = cy + maxR; if (y1 > h - 1) y1 = h - 1;
    for (int y = y0; y <= y1; ++y) {
        int dy = y - cy;
        int dy2 = dy * dy;
        int span2 = maxR * maxR - dy2;
        if (span2 <= 0) continue;
        int span = (int)(sqrt((double)span2) + 0.5);
        int x0 = cx - span; if (x0 < 0) x0 = 0;
        int x1 = cx + span; if (x1 > w - 1) x1 = w - 1;
        const int *bayerRow = &g_bayer4[(y & 3) * 4];
        uint32_t *rowp = (uint32_t *)((unsigned char *)px + (size_t)0 * (size_t)stride);
        for (int x = x0; x <= x1; ++x) {
            int dx = x - cx;
            int r = (int)(sqrt((double)(dx * dx + dy2)) + 0.5);
            int a = (r <= maxR) ? m->glow[r] : 0;
            int av = a * 16 + bayerRow[x & 3];
            int bb = BG_B + (db * av + (db >= 0 ? 2040 : -2040)) / 4080;
            int gg = BG_G + (dg * av + (dg >= 0 ? 2040 : -2040)) / 4080;
            int rr = BG_R + (dr * av + (dr >= 0 ? 2040 : -2040)) / 4080;
            rowp[x] = 0xFF000000u | ((uint32_t)rr << 16) | ((uint32_t)gg << 8) | (uint32_t)bb;
        }
        cairo_surface_mark_dirty(row);
        cairo_save(cr);
        cairo_rectangle(cr, x0, y, x1 - x0 + 1, 1);
        cairo_clip(cr);
        cairo_set_source_surface(cr, row, 0, y);
        cairo_paint(cr);
        cairo_restore(cr);
    }
    cairo_surface_destroy(row);
}

/* ------------------------------------------------------------------------- */
/* Text rendering (Pango/Cairo)                                               */
/* ------------------------------------------------------------------------- */

static void resolve_font_family(void) {
    if (g_fontFamily[0]) {
        snprintf(g_loadedFontFamily, sizeof(g_loadedFontFamily), "%s", g_fontFamily);
        return;
    }
    if (g_loadedFontFamily[0]) return;

    static const char *prefs[] = {
        "Segoe UI", "Inter", "Noto Sans", "DejaVu Sans", "Cantarell",
        "Liberation Sans", "Ubuntu", "FreeSans", "sans-serif"
    };
    PangoFontMap *fm = pango_cairo_font_map_get_default();
    PangoFontFamily **fams = NULL;
    int n = 0;
    pango_font_map_list_families(fm, &fams, &n);
    for (size_t p = 0; p < sizeof(prefs) / sizeof(prefs[0]); ++p) {
        for (int i = 0; i < n; ++i) {
            const char *name = pango_font_family_get_name(fams[i]);
            if (name && !strcasecmp(name, prefs[p])) {
                snprintf(g_loadedFontFamily, sizeof(g_loadedFontFamily), "%s", name);
                g_free(fams);
                return;
            }
        }
    }
    g_free(fams);
    snprintf(g_loadedFontFamily, sizeof(g_loadedFontFamily), "sans-serif");
}

static void draw_text(cairo_t *cr, const char *text, double px, int weight,
                      double spacing_em, double r, double g, double b,
                      int cx, int box_top, int box_h) {
    if (!g_loadedFontFamily[0]) resolve_font_family();
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_new();
    pango_font_description_set_family(desc, g_loadedFontFamily);
    pango_font_description_set_absolute_size(desc, px * PANGO_SCALE);
    pango_font_description_set_weight(desc, weight);
    pango_layout_set_font_description(layout, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(layout, text, -1);

    PangoAttrList *attrs = pango_attr_list_new();
    PangoAttribute *ls = pango_attr_letter_spacing_new((int)(spacing_em * px * PANGO_SCALE + 0.5));
    pango_attr_list_insert(attrs, ls);
    pango_layout_set_attributes(layout, attrs);
    pango_attr_list_unref(attrs);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double x = (double)cx - (double)tw / 2.0;
    double y = (double)box_top + ((double)box_h - (double)th) / 2.0;
    cairo_set_source_rgb(cr, r, g, b);
    cairo_move_to(cr, x, y);
    pango_cairo_show_layout(cr, layout);
    g_object_unref(layout);
}

static void paint_to_cairo(cairo_t *cr, Monitor *m, int w, int h) {
    if (w <= 0 || h <= 0) return;
    double dpi = m->dpi >= 96.0 ? m->dpi : 96.0;
    double s = dpi / 96.0;
    double cssW = (double)w * 96.0 / dpi;
    double timeCss = clamp_d(cssW * 0.11, 64.0, 148.0);
    double dateCss = clamp_d(cssW * 0.016, 14.0, 22.0);
    int timePx = (int)(timeCss * s + 0.5);
    int datePx = (int)(dateCss * s + 0.5);
    if (timePx < 10) timePx = 10;
    if (datePx < 8) datePx = 8;

    cairo_set_source_rgb(cr, BG_R / 255.0, BG_G / 255.0, BG_B / 255.0);
    cairo_paint(cr);

    ensure_glow(m);
    paint_glow(cr, m, w, h);

    int margin = (int)(16.0 * s + 0.5);
    int dateLineH = (int)((double)datePx * 1.33 + 0.5);
    int totalH = timePx + margin + dateLineH;
    int top = (h - totalH) / 2;

    draw_text(cr, g_timeStr, (double)timePx, PANGO_WEIGHT_LIGHT, 0.06,
              TIME_R / 255.0, TIME_G / 255.0, TIME_B / 255.0,
              w / 2, top, timePx);
    draw_text(cr, g_dateStr, (double)datePx, PANGO_WEIGHT_NORMAL, 0.24,
              DATE_R / 255.0, DATE_G / 255.0, DATE_B / 255.0,
              w / 2, top + timePx + margin, dateLineH);
}

/* ------------------------------------------------------------------------- */
/* X11 backend                                                                */
/* ------------------------------------------------------------------------- */

static int query_monitors(App *a, MonDesc *out, int max) {
    int n = 0, count = 0;
    XRRMonitorInfo *mi = XRRGetMonitors(a->dpy, a->root, True, &n);
    if (mi && n > 0) {
        for (int i = 0; i < n && count < max; ++i) {
            out[count].x = mi[i].x;
            out[count].y = mi[i].y;
            out[count].w = mi[i].width;
            out[count].h = mi[i].height;
            ++count;
        }
    }
    if (mi) XRRFreeMonitors(mi);
    if (count == 0) {
        Window root_ret;
        int x = 0, y = 0;
        unsigned int w = 0, h = 0, bw = 0, depth = 0;
        if (XGetGeometry(a->dpy, a->root, &root_ret, &x, &y, &w, &h, &bw, &depth)) {
            out[0].x = 0;
            out[0].y = 0;
            out[0].w = (int)w;
            out[0].h = (int)h;
            count = 1;
        }
    }
    return count;
}

static double detect_dpi(Display *dpy) {
    const char *env = getenv("SLINKY_WALLPAPER_DPI");
    if (env && *env) {
        double d = atof(env);
        if (d >= 48.0 && d <= 480.0) return d;
    }
    char *res = XGetDefault(dpy, "Xft", "dpi");
    if (res && *res) {
        double d = atof(res);
        if (d >= 48.0 && d <= 480.0) return d;
    }
    return 96.0;
}

static void free_monitor_cairo(Monitor *m) {
    if (m->surface) {
        cairo_surface_destroy(m->surface);
        m->surface = NULL;
    }
    if (m->glow) {
        free(m->glow);
        m->glow = NULL;
        m->glow_len = 0;
    }
}

static void destroy_monitors(App *a) {
    for (int i = 0; i < a->mon_count; ++i) {
        Monitor *m = &a->mon[i];
        free_monitor_cairo(m);
        if (m->win) XDestroyWindow(a->dpy, m->win);
        memset(m, 0, sizeof(*m));
    }
    a->mon_count = 0;
}

static void lower_all(App *a) {
    for (int i = 0; i < a->mon_count; ++i) {
        if (a->mon[i].win) XLowerWindow(a->dpy, a->mon[i].win);
    }
}

static int create_monitor(App *a, Monitor *m, const MonDesc *d) {
    memset(m, 0, sizeof(*m));
    if (d->w <= 0 || d->h <= 0) return 0;

    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.background_pixel = a->bg_pixel;
    swa.event_mask = ExposureMask | StructureNotifyMask | PropertyChangeMask;

    Window win = XCreateWindow(a->dpy, a->root, d->x, d->y,
                               (unsigned int)d->w, (unsigned int)d->h, 0,
                               a->depth, InputOutput, a->visual,
                               CWBackPixel | CWEventMask, &swa);
    if (!win) return 0;

    XStoreName(a->dpy, win, WINDOW_TITLE);
    XClassHint ch;
    ch.res_name = (char *)WM_CLASS_NAME;
    ch.res_class = (char *)WM_CLASS_CLASS;
    XSetClassHint(a->dpy, win, &ch);

    XChangeProperty(a->dpy, win, a->wm_type, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)&a->type_desktop, 1);
    Atom states[4] = { a->state_below, a->state_sticky,
                       a->state_skip_taskbar, a->state_skip_pager };
    XChangeProperty(a->dpy, win, a->wm_state, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)states, 4);
    unsigned long allDesktops = 0xFFFFFFFFul;
    XChangeProperty(a->dpy, win, a->wm_desktop, XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&allDesktops, 1);

    XWMHints hints;
    memset(&hints, 0, sizeof(hints));
    hints.flags = InputHint;
    hints.input = False;
    XSetWMHints(a->dpy, win, &hints);

    if (a->shape_ok) {
        /* Empty input shape: clicks pass through to desktop icons. */
        XShapeCombineRectangles(a->dpy, win, ShapeInput, 0, 0, NULL, 0, ShapeSet, Unsorted);
    }

    XMapWindow(a->dpy, win);
    XLowerWindow(a->dpy, win);

    m->win = win;
    m->x = d->x;
    m->y = d->y;
    m->w = d->w;
    m->h = d->h;
    m->dpi = a->dpi;
    return 1;
}

static void rebuild_all(App *a) {
    destroy_monitors(a);

    MonDesc desc[MAX_MONITORS];
    int n = query_monitors(a, desc, MAX_MONITORS);
    if (g_debugDupMonitors && n >= 1 && n < MAX_MONITORS) {
        MonDesc dup = desc[0];
        int shift = dup.w;
        dup.x += shift;
        desc[n++] = dup;
    }
    for (int i = 0; i < n && a->mon_count < MAX_MONITORS; ++i) {
        if (create_monitor(a, &a->mon[a->mon_count], &desc[i])) {
            ++a->mon_count;
        }
    }
    XFlush(a->dpy);
    if (a->mon_count == 0) {
        log_event("embed", "no-monitors");
        return;
    }
    update_strings(1);
    for (int i = 0; i < a->mon_count; ++i) {
        Monitor *m = &a->mon[i];
        if (!m->surface) {
            m->surface = cairo_xlib_surface_create(a->dpy, m->win, a->visual, m->w, m->h);
        }
        cairo_t *cr = cairo_create(m->surface);
        paint_to_cairo(cr, m, m->w, m->h);
        cairo_destroy(cr);
        cairo_surface_flush(m->surface);
    }
    XFlush(a->dpy);
    log_event("embed", "rebuilt");
}

static Monitor *find_monitor(App *a, Window win) {
    for (int i = 0; i < a->mon_count; ++i) {
        if (a->mon[i].win == win) return &a->mon[i];
    }
    return NULL;
}

static void repaint_monitor(App *a, Monitor *m) {
    if (!m->win || m->w <= 0 || m->h <= 0) return;
    if (!m->surface) {
        m->surface = cairo_xlib_surface_create(a->dpy, m->win, a->visual, m->w, m->h);
        if (cairo_surface_status(m->surface) != CAIRO_STATUS_SUCCESS) return;
    }
    cairo_t *cr = cairo_create(m->surface);
    paint_to_cairo(cr, m, m->w, m->h);
    cairo_destroy(cr);
    cairo_surface_flush(m->surface);
    XFlush(a->dpy);
}

static void handle_xevent(App *a, XEvent *ev) {
    if (a->rr_event_base && ev->type == a->rr_event_base + RRScreenChangeNotify) {
        XRRUpdateConfiguration(ev);
        log_event("msg", "randr-change");
        rebuild_all(a);
        return;
    }
    if (a->rr_event_base && (ev->type == a->rr_event_base + RRNotify ||
                             ev->type == a->rr_event_base + RRCrtcChangeNotify ||
                             ev->type == a->rr_event_base + RROutputChangeNotify)) {
        log_event("msg", "randr-notify");
        rebuild_all(a);
        return;
    }
    switch (ev->type) {
    case Expose: {
        Monitor *m = find_monitor(a, ev->xexpose.window);
        if (m && ev->xexpose.count == 0) repaint_monitor(a, m);
        break;
    }
    case ConfigureNotify: {
        Monitor *m = find_monitor(a, ev->xconfigure.window);
        if (m && (m->w != ev->xconfigure.width || m->h != ev->xconfigure.height)) {
            m->w = ev->xconfigure.width;
            m->h = ev->xconfigure.height;
            m->x = ev->xconfigure.x;
            m->y = ev->xconfigure.y;
            if (m->surface) {
                cairo_xlib_surface_set_size(m->surface, m->w, m->h);
            }
            if (m->glow) { free(m->glow); m->glow = NULL; m->glow_len = 0; }
            repaint_monitor(a, m);
        }
        break;
    }
    case MapNotify:
        if (ev->xmap.event == a->root) {
            lower_all(a);
        }
        break;
    case DestroyNotify: {
        Monitor *m = find_monitor(a, ev->xdestroywindow.window);
        if (m) {
            free_monitor_cairo(m);
            m->win = 0;
        }
        break;
    }
    default:
        break;
    }
}

static void on_tick(App *a) {
    if (update_strings(0)) {
        for (int i = 0; i < a->mon_count; ++i) {
            repaint_monitor(a, &a->mon[i]);
        }
        XFlush(a->dpy);
        log_event("tick", "repaint");
    }
    /* Keep desktop windows at the bottom if a WM/window reordered them. */
    lower_all(a);
    XFlush(a->dpy);
}

static int next_tick_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    long long ms;
    if (g_showSeconds) {
        ms = 1000 - (long long)(ts.tv_nsec / 1000000);
    } else {
        long long elapsed = (long long)(ts.tv_sec % 60) * 1000LL +
                            (long long)(ts.tv_nsec / 1000000);
        ms = 60000 - elapsed;
    }
    if (ms < 20) ms = 20;
    if (ms > 60000) ms = 60000;
    return (int)ms;
}

static int run_gui(void) {
    App a;
    memset(&a, 0, sizeof(a));

    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) {
        fprintf(stderr, "SlinkyWallpaper: cannot open X display (DISPLAY='%s').\n",
                getenv("DISPLAY") ? getenv("DISPLAY") : "");
        return 3;
    }
    a.dpy = dpy;
    a.screen = DefaultScreen(dpy);
    a.root = RootWindow(dpy, a.screen);
    a.visual = DefaultVisual(dpy, a.screen);
    a.depth = DefaultDepth(dpy, a.screen);
    a.cmap = DefaultColormap(dpy, a.screen);

    XColor color;
    memset(&color, 0, sizeof(color));
    color.red = (unsigned short)(BG_R * 257);
    color.green = (unsigned short)(BG_G * 257);
    color.blue = (unsigned short)(BG_B * 257);
    if (XAllocColor(dpy, a.cmap, &color)) {
        a.bg_pixel = color.pixel;
    } else {
        a.bg_pixel = ((unsigned long)BG_R << 16) | ((unsigned long)BG_G << 8) | (unsigned long)BG_B;
    }

    a.wm_type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
    a.wm_state = XInternAtom(dpy, "_NET_WM_STATE", False);
    a.wm_desktop = XInternAtom(dpy, "_NET_WM_DESKTOP", False);
    a.type_desktop = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DESKTOP", False);
    a.state_below = XInternAtom(dpy, "_NET_WM_STATE_BELOW", False);
    a.state_sticky = XInternAtom(dpy, "_NET_WM_STATE_STICKY", False);
    a.state_skip_taskbar = XInternAtom(dpy, "_NET_WM_STATE_SKIP_TASKBAR", False);
    a.state_skip_pager = XInternAtom(dpy, "_NET_WM_STATE_SKIP_PAGER", False);

    int shape_ev = 0, shape_err = 0;
    a.shape_ok = XShapeQueryExtension(dpy, &shape_ev, &shape_err);

    if (XRRQueryExtension(dpy, &a.rr_event_base, &a.rr_error_base)) {
        XRRSelectInput(dpy, a.root,
                       RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask | RROutputChangeNotifyMask);
    }
    XSelectInput(dpy, a.root, SubstructureNotifyMask | PropertyChangeMask | StructureNotifyMask);

    a.dpi = detect_dpi(dpy);
    resolve_font_family();

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    rebuild_all(&a);
    log_event("start", "");

    int fd = ConnectionNumber(dpy);
    while (!g_quit_requested) {
        while (XPending(dpy)) {
            XEvent ev;
            XNextEvent(dpy, &ev);
            handle_xevent(&a, &ev);
        }
        if (g_quit_requested) break;
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int timeout = next_tick_ms();
        int pr = poll(&pfd, 1, timeout);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (g_quit_requested) break;
        if (pr > 0 && (pfd.revents & POLLIN)) {
            while (XPending(dpy)) {
                XEvent ev;
                XNextEvent(dpy, &ev);
                handle_xevent(&a, &ev);
            }
            XFlush(dpy);
        } else if (pr == 0) {
            on_tick(&a);
        }
    }

    destroy_monitors(&a);
    XCloseDisplay(dpy);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Diagnóstico: --render <bmp> [w h] e --dump <txt>                          */
/* ------------------------------------------------------------------------- */

static void put_u16(unsigned char *p, unsigned int v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
}

static void put_u32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v & 0xFF);
    p[1] = (unsigned char)((v >> 8) & 0xFF);
    p[2] = (unsigned char)((v >> 16) & 0xFF);
    p[3] = (unsigned char)((v >> 24) & 0xFF);
}

static int render_bmp(const char *path, int w, int h) {
    if (w < 64 || h < 64 || w > 7680 || h > 4320) return 0;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return 0;
    }
    cairo_t *cr = cairo_create(surf);
    Monitor m;
    memset(&m, 0, sizeof(m));
    m.dpi = 96.0;
    m.w = w;
    m.h = h;
    update_strings(1);
    paint_to_cairo(cr, &m, w, h);
    cairo_destroy(cr);
    cairo_surface_flush(surf);

    int stride = cairo_image_surface_get_stride(surf);
    unsigned char *data = cairo_image_surface_get_data(surf);
    uint32_t rowBytes = (uint32_t)w * 4u;
    uint32_t imgBytes = rowBytes * (uint32_t)h;
    uint32_t fileSize = 54u + imgBytes;

    unsigned char *out = (unsigned char *)malloc(fileSize);
    int ok = 0;
    if (out) {
        memset(out, 0, 54);
        out[0] = 'B';
        out[1] = 'M';
        put_u32(out + 2, fileSize);
        put_u32(out + 10, 54);
        put_u32(out + 14, 40);
        put_u32(out + 18, (uint32_t)w);
        put_u32(out + 22, (uint32_t)h); /* bottom-up */
        put_u16(out + 26, 1);
        put_u16(out + 28, 32);
        put_u32(out + 30, 0);
        put_u32(out + 34, imgBytes);
        for (int y = 0; y < h; ++y) {
            const unsigned char *src = data + (size_t)(h - 1 - y) * (size_t)stride;
            memcpy(out + 54 + (size_t)y * rowBytes, src, rowBytes);
        }
        ok = write_file_bytes(path, out, fileSize);
        free(out);
    }
    if (m.glow) free(m.glow);
    cairo_surface_destroy(surf);
    return ok;
}

static int dump_info(const char *path) {
    if (!g_datePattern[0]) build_date_pattern();
    update_strings(1);
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char text[2048];
    int n = snprintf(text, sizeof(text),
                     "accent=%.3f %.3f %.3f\r\n"
                     "use24h=%d\r\n"
                     "showSeconds=%d\r\n"
                     "datePattern=%s\r\n"
                     "time=%s\r\n"
                     "date=%s\r\n"
                     "now=%04d-%02d-%02d %02d:%02d:%02d\r\n",
                     g_accentR, g_accentG, g_accentB,
                     g_use24h, g_showSeconds, g_datePattern, g_timeStr, g_dateStr,
                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                     tm.tm_hour, tm.tm_min, tm.tm_sec);
    if (n <= 0) return 0;
    size_t len = (size_t)n;
    if (len >= sizeof(text) - 3) len = sizeof(text) - 4;
    unsigned char buf[2054];
    buf[0] = 0xEF;
    buf[1] = 0xBB;
    buf[2] = 0xBF;
    memcpy(buf + 3, text, len);
    return write_file_bytes(path, buf, len + 3);
}

/* ------------------------------------------------------------------------- */
/* Single instance                                                            */
/* ------------------------------------------------------------------------- */

static int g_instanceFd = -1;

static int acquire_instance(void) {
    char path[PATH_CAP];
    runtime_path(path, sizeof(path));
    int fd = open(path, O_RDWR | O_CREAT, 0600);
    if (fd < 0) return 0; /* cannot lock: proceed without single-instance */
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    char pidbuf[32];
    int n = snprintf(pidbuf, sizeof(pidbuf), "%ld\n", (long)getpid());
    if (ftruncate(fd, 0) == 0) {
        if (write(fd, pidbuf, (size_t)n) < 0) { /* ignore */ }
    }
    g_instanceFd = fd;
    return 0;
}

static int pid_is_ours(long pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%ld/comm", pid);
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = 0;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) buf[--n] = 0;
    return strcmp(buf, "SlinkyWallpaper") == 0;
}

static int do_quit(void) {
    char path[PATH_CAP];
    runtime_path(path, sizeof(path));
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;
    char buf[32];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 1;
    buf[n] = 0;
    long pid = strtol(buf, NULL, 10);
    if (pid <= 0 || !pid_is_ours(pid)) return 1;
    if (kill((pid_t)pid, SIGTERM) != 0) return 1;
    for (int i = 0; i < 20; ++i) {
        if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) break;
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Entry point                                                                */
/* ------------------------------------------------------------------------- */

static void release_instance(void) {
    if (g_instanceFd >= 0) {
        close(g_instanceFd);
        g_instanceFd = -1;
    }
}

int main(int argc, char **argv) {
    setlocale(LC_ALL, "");

    for (int i = 1; i < argc; ++i) {
        if (!strcasecmp(argv[i], "--quit")) {
            return do_quit() == 0 ? 0 : 1;
        }
        if (!strcasecmp(argv[i], "--log") && i + 1 < argc) {
            snprintf(g_logPath, sizeof(g_logPath), "%s", argv[++i]);
        } else if (!strcasecmp(argv[i], "--debug-dup-monitors")) {
            g_debugDupMonitors = 1;
        }
    }

    load_config();

    if (argc >= 3 && !strcasecmp(argv[1], "--dump")) {
        return dump_info(argv[2]) ? 0 : 2;
    }
    if (argc >= 3 && !strcasecmp(argv[1], "--render")) {
        int w = 1600, h = 900;
        if (argc >= 5) {
            w = atoi(argv[3]);
            h = atoi(argv[4]);
        }
        return render_bmp(argv[2], w, h) ? 0 : 2;
    }

    int inst = acquire_instance();
    if (inst < 0) return 0;
    int rc = run_gui();
    release_instance();
    return rc;
}
