// ntekeeper — демон: держит игру в памяти (jetsam), пишет диагностику
// и раздаёт настройки твику внутри игры.
//
// Аргументы (из LaunchDaemon plist) — значения по умолчанию, если в Настройках ничего не задано:
//   argv[1] — часть пути к исполняемому файлу игры, например "NTE.app/"
//   argv[2] — jetsam-приоритет (по умолчанию 14)
//   argv[3] — лимит памяти в МБ (по умолчанию 3500)

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <fcntl.h>
#include <dirent.h>
#include <dlfcn.h>
#include <notify.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/resource.h>
#include <sys/utsname.h>
#include <mach/mach.h>
#include <CoreFoundation/CoreFoundation.h>
#include "ntk_shared.h"

#define PROC_PIDPATHINFO_MAXSIZE 4096
#define CRASH_DIR "/var/mobile/Library/Logs/CrashReporter"

// ---------------------------------------------------------------- системные функции
static int (*p_listallpids)(void *buffer, int buffersize);
static int (*p_pidpath)(int pid, void *buffer, uint32_t buffersize);
static int (*p_pid_rusage)(int pid, int flavor, void *buffer);
static int (*p_memorystatus_control)(uint32_t command, int32_t pid, uint32_t flags,
                                     void *buffer, size_t buffersize);

static int load_syms(void) {
    void *h = dlopen("/usr/lib/libSystem.B.dylib", RTLD_NOW);
    if (!h) h = RTLD_DEFAULT;
    p_listallpids          = dlsym(h, "proc_listallpids");
    p_pidpath              = dlsym(h, "proc_pidpath");
    p_pid_rusage           = dlsym(h, "proc_pid_rusage");
    p_memorystatus_control = dlsym(h, "memorystatus_control");
    return p_listallpids && p_pidpath && p_memorystatus_control;   // rusage — необязателен
}

#define MEMORYSTATUS_CMD_SET_PRIORITY_PROPERTIES 2
#define MEMORYSTATUS_CMD_SET_MEMLIMIT_PROPERTIES 7
#define MEMORYSTATUS_CMD_GET_MEMLIMIT_PROPERTIES 8

typedef struct {
    int32_t  priority;
    uint64_t user_data;
} ms_priority_t;

typedef struct {
    int32_t  memlimit_active;
    uint32_t memlimit_active_attr;     // бит 0x1 = превышение фатально
    int32_t  memlimit_inactive;
    uint32_t memlimit_inactive_attr;
} ms_memlimit_t;

// ---------------------------------------------------------------- журнал диагностики
static void ensure_dirs(void) {
    mkdir(NTK_DIAG_DIR, 0755);
    chown(NTK_DIAG_DIR, 501, 501);
    chmod(NTK_DIAG_DIR, 0755);
    mkdir(NTK_REPORT_DIR, 0755);
    chown(NTK_REPORT_DIR, 501, 501);
    chmod(NTK_REPORT_DIR, 0755);
}

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logmsg(const char *fmt, ...) {
    char msg[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    time_t t = time(NULL);
    struct tm tmv;
    localtime_r(&t, &tmv);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);

    struct stat st;
    if (stat(NTK_DIAG_LOG, &st) == 0 && st.st_size > 512 * 1024)
        rename(NTK_DIAG_LOG, NTK_DIAG_DIR "/diagnostics.old.log");

    int fd = open(NTK_DIAG_LOG, O_WRONLY | O_APPEND | O_CREAT, 0666);
    if (fd >= 0) {
        fchmod(fd, 0666);
        fchown(fd, 501, 501);
        char line[2200];
        int n = snprintf(line, sizeof(line), "[%s] %s\n", ts, msg);
        if (n > 0) { if (write(fd, line, (size_t)n) < 0) { /* ignore */ } }
        close(fd);
    }
    fprintf(stderr, "[%s] %s\n", ts, msg);
    fflush(stderr);
}

// ---------------------------------------------------------------- plist-хелперы
static CFDictionaryRef read_plist_file(const char *path) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL,
                       (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (!url) return NULL;
    CFReadStreamRef st = CFReadStreamCreateWithFile(NULL, url);
    CFRelease(url);
    if (!st) return NULL;
    CFDictionaryRef dict = NULL;
    if (CFReadStreamOpen(st)) {
        CFPropertyListRef p = CFPropertyListCreateWithStream(NULL, st, 0,
                                  kCFPropertyListImmutable, NULL, NULL);
        if (p) {
            if (CFGetTypeID(p) == CFDictionaryGetTypeID()) dict = (CFDictionaryRef)p;
            else CFRelease(p);
        }
        CFReadStreamClose(st);
    }
    CFRelease(st);
    return dict;
}

static bool dict_string(CFDictionaryRef d, CFStringRef key, char *out, size_t cap) {
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (v && CFGetTypeID(v) == CFStringGetTypeID())
        return CFStringGetCString((CFStringRef)v, out, (CFIndex)cap, kCFStringEncodingUTF8);
    return false;
}

static bool dict_int(CFDictionaryRef d, CFStringRef key, int *out) {
    CFTypeRef v = CFDictionaryGetValue(d, key);
    if (v && CFGetTypeID(v) == CFNumberGetTypeID())
        return CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, out);
    return false;
}

// ---------------------------------------------------------------- настройки
typedef struct {
    int  enabled;
    char target[256];
    int  prio;
    int  limit;
    int  res_percent;   // масштаб рендера внутри игры, %
    int  fps_cap;       // 0 = без лимита
} config_t;

static void load_config(config_t *c, const config_t *defaults) {
    *c = *defaults;
    CFDictionaryRef d = read_plist_file(NTK_PREFS_PATH);
    if (!d) return;

    CFTypeRef v = CFDictionaryGetValue(d, CFSTR("enabled"));
    if (v && CFGetTypeID(v) == CFBooleanGetTypeID())
        c->enabled = CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0;
    else { int n; if (dict_int(d, CFSTR("enabled"), &n)) c->enabled = n != 0; }

    int n;
    if (dict_int(d, CFSTR("priority"), &n) && n > 0 && n < 100)       c->prio = n;
    if (dict_int(d, CFSTR("limit"), &n) && n >= 512 && n <= 16384)    c->limit = n;
    if (dict_int(d, CFSTR("resScale"), &n) && n >= 30 && n <= 100)    c->res_percent = n;
    if (dict_int(d, CFSTR("fpsCap"), &n) && n >= 0 && n <= 240)       c->fps_cap = n;

    char buf[256];
    if (dict_string(d, CFSTR("target"), buf, sizeof(buf)) && buf[0])
        strlcpy(c->target, buf, sizeof(c->target));
    CFRelease(d);
}

// ---------------------------------------------------------------- связь с твиком
static int g_cfg_tok = 0, g_hello_tok = 0;
static uint64_t g_last_hello = 0;

static void publish_config(const config_t *c, const char *appname) {
    if (!g_cfg_tok) return;
    uint64_t scale = c->enabled ? (uint64_t)(c->res_percent * 10) : 1000;
    uint64_t fps   = c->enabled ? (uint64_t)(c->fps_cap > 255 ? 255 : c->fps_cap) : 0;
    uint64_t hash = (appname && appname[0]) ? (uint64_t)ntk_fnv1a(appname) : 0;
    uint64_t st = 1ULL | (scale << 8) | (fps << 24) | (hash << 32);
    notify_set_state(g_cfg_tok, st);
    notify_post(NTK_NOTIFY_CONFIG);
}

static void check_hello(void) {
    if (!g_hello_tok) return;
    uint64_t st = 0;
    if (notify_get_state(g_hello_tok, &st) != NOTIFY_STATUS_OK || st == 0 || st == g_last_hello) return;
    g_last_hello = st;
    logmsg("ТВИК В ИГРЕ ответил: масштаб=%u‰ fps-лимит=%u применено_к_view=%u время=%u",
           (unsigned)(st & 0xFFFF), (unsigned)((st >> 16) & 0xFF),
           (unsigned)((st >> 24) & 0xFF), (unsigned)(st >> 32));
}

// ---------------------------------------------------------------- информация о системе и игре
static void sysctl_str(const char *name, char *out, size_t cap) {
    size_t len = cap;
    if (sysctlbyname(name, out, &len, NULL, 0) != 0) strlcpy(out, "?", cap);
}

static void log_system_info(void) {
    char model[64], build[64];
    sysctl_str("hw.machine", model, sizeof(model));
    sysctl_str("kern.osversion", build, sizeof(build));
    uint64_t mem = 0; size_t len = sizeof(mem);
    sysctlbyname("hw.memsize", &mem, &len, NULL, 0);
    struct utsname u; uname(&u);
    logmsg("устройство: %s, сборка iOS %s, ядро %s, RAM %llu МБ",
           model, build, u.release, (unsigned long long)(mem >> 20));
}

static uint64_t footprint_mb(pid_t pid) {
    if (!p_pid_rusage) return 0;
    struct rusage_info_v4 ri;
    memset(&ri, 0, sizeof(ri));
    if (p_pid_rusage(pid, RUSAGE_INFO_V4, &ri) != 0) return 0;
    return ri.ri_phys_footprint >> 20;
}

static uint64_t free_mb(void) {
    vm_statistics64_data_t vs;
    mach_msg_type_number_t cnt = HOST_VM_INFO64_COUNT;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vs, &cnt) != KERN_SUCCESS)
        return 0;
    return ((uint64_t)vs.free_count * (uint64_t)vm_page_size) >> 20;
}

static void log_game_bundle(const char *exe_path) {
    // .../NTE.app/NTE  ->  .../NTE.app/Info.plist
    const char *app = strstr(exe_path, ".app/");
    if (!app) return;
    char plist[PROC_PIDPATHINFO_MAXSIZE];
    size_t n = (size_t)(app - exe_path) + 5;
    if (n + 16 >= sizeof(plist)) return;
    memcpy(plist, exe_path, n);
    strlcpy(plist + n, "Info.plist", sizeof(plist) - n);
    CFDictionaryRef d = read_plist_file(plist);
    if (!d) { logmsg("Info.plist игры не прочитан: %s", plist); return; }
    char id[128] = "?", ex[128] = "?", ver[64] = "?", bld[64] = "?";
    dict_string(d, CFSTR("CFBundleIdentifier"), id, sizeof(id));
    dict_string(d, CFSTR("CFBundleExecutable"), ex, sizeof(ex));
    dict_string(d, CFSTR("CFBundleShortVersionString"), ver, sizeof(ver));
    dict_string(d, CFSTR("CFBundleVersion"), bld, sizeof(bld));
    logmsg("игра: bundle id=%s, исполняемый файл=%s, версия=%s (%s)", id, ex, ver, bld);
    CFRelease(d);
}

// ---------------------------------------------------------------- поиск процесса игры
static pid_t find_target(const char *needle, char *path_out, size_t cap) {
    int n = p_listallpids(NULL, 0);
    if (n <= 0) return -1;
    int bufcap = n + 64;
    pid_t *pids = calloc((size_t)bufcap, sizeof(pid_t));
    if (!pids) return -1;
    n = p_listallpids(pids, bufcap * (int)sizeof(pid_t));

    char path[PROC_PIDPATHINFO_MAXSIZE];
    pid_t found = -1;
    for (int i = 0; i < n; i++) {
        if (pids[i] <= 0) continue;
        if (p_pidpath(pids[i], path, sizeof(path)) <= 0) continue;
        if (strstr(path, needle)) {
            found = pids[i];
            if (path_out) strlcpy(path_out, path, cap);
            break;
        }
    }
    free(pids);
    return found;
}

// ---------------------------------------------------------------- защита от jetsam
static void protect(pid_t pid, int32_t prio, int32_t limit_mb, int verbose) {
    // runningboardd сбрасывает значения при смене состояния приложения —
    // поэтому вызываем постоянно.
    ms_memlimit_t ml = { limit_mb, 0, limit_mb, 0 };
    int r1 = p_memorystatus_control(MEMORYSTATUS_CMD_SET_MEMLIMIT_PROPERTIES, pid, 0, &ml, sizeof(ml));
    int e1 = errno;

    ms_priority_t pp = { prio, 0 };
    int r2 = p_memorystatus_control(MEMORYSTATUS_CMD_SET_PRIORITY_PROPERTIES, pid, 0, &pp, sizeof(pp));
    int e2 = errno;

    if (verbose || r1 != 0 || r2 != 0) {
        logmsg("pid %d: установка лимита памяти=%s(errno %d), приоритета=%s(errno %d)", pid,
               r1 == 0 ? "ok" : "ОШИБКА", r1 == 0 ? 0 : e1,
               r2 == 0 ? "ok" : "ОШИБКА", r2 == 0 ? 0 : e2);
    }
    if (verbose) {
        ms_memlimit_t cur;
        memset(&cur, 0, sizeof(cur));
        int r3 = p_memorystatus_control(MEMORYSTATUS_CMD_GET_MEMLIMIT_PROPERTIES, pid, 0, &cur, sizeof(cur));
        if (r3 == 0)
            logmsg("лимиты ядра сейчас: active=%d МБ (%s), inactive=%d МБ (%s)",
                   cur.memlimit_active, (cur.memlimit_active_attr & 1) ? "ФАТАЛЬНЫЙ" : "нефатальный",
                   cur.memlimit_inactive, (cur.memlimit_inactive_attr & 1) ? "ФАТАЛЬНЫЙ" : "нефатальный");
        else
            logmsg("не удалось прочитать лимиты ядра (errno %d)", errno);
    }
}

// ---------------------------------------------------------------- отчёты о падениях
#define MAX_SEEN 128
static char g_seen[MAX_SEEN][256];
static int  g_seen_n = 0;

static bool seen_before(const char *name) {
    for (int i = 0; i < g_seen_n; i++) if (strcmp(g_seen[i], name) == 0) return true;
    if (g_seen_n < MAX_SEEN) strlcpy(g_seen[g_seen_n++], name, sizeof(g_seen[0]));
    return false;
}

static void print_window(const char *buf, size_t len, size_t pos, size_t before, size_t after, const char *label) {
    size_t s = pos > before ? pos - before : 0;
    size_t e = pos + after < len ? pos + after : len;
    char tmp[1200];
    size_t n = e - s;
    if (n >= sizeof(tmp)) n = sizeof(tmp) - 1;
    for (size_t i = 0; i < n; i++) {
        char ch = buf[s + i];
        tmp[i] = (ch == '\n' || ch == '\r' || ch == '\t') ? ' ' : ch;
    }
    tmp[n] = 0;
    logmsg("  %s: …%s…", label, tmp);
}

static void copy_report(const char *src, const char *name) {
    char dst[512];
    snprintf(dst, sizeof(dst), "%s/%s", NTK_REPORT_DIR, name);
    FILE *in = fopen(src, "rb");
    if (!in) return;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return; }
    char b[8192]; size_t r, total = 0;
    while ((r = fread(b, 1, sizeof(b), in)) > 0 && total < 3u * 1024 * 1024) {
        fwrite(b, 1, r, out); total += r;
    }
    fclose(in); fclose(out);
    chmod(dst, 0644);
    chown(dst, 501, 501);
}

static void scan_reports(time_t since, const char *exe_hint) {
    DIR *d = opendir(CRASH_DIR);
    if (!d) { logmsg("каталог отчётов недоступен: %s (errno %d)", CRASH_DIR, errno); return; }
    struct dirent *de;
    int found = 0;
    while ((de = readdir(d))) {
        const char *nm = de->d_name;
        size_t L = strlen(nm);
        if (L < 5 || strstr(nm, ".ips") == NULL) continue;
        bool jet = strncmp(nm, "JetsamEvent", 11) == 0;
        bool mine = exe_hint && exe_hint[0] && strstr(nm, exe_hint);
        if (!jet && !mine) continue;

        char full[768];
        snprintf(full, sizeof(full), "%s/%s", CRASH_DIR, nm);
        struct stat st;
        if (stat(full, &st) != 0 || st.st_mtime < since) continue;
        if (seen_before(nm)) continue;
        found++;

        FILE *f = fopen(full, "rb");
        if (!f) continue;
        size_t cap = st.st_size > 4u * 1024 * 1024 ? 4u * 1024 * 1024 : (size_t)st.st_size;
        char *buf = malloc(cap + 1);
        if (!buf) { fclose(f); continue; }
        size_t len = fread(buf, 1, cap, f);
        fclose(f);
        buf[len] = 0;

        // сколько раз в отчёте встречается процесс игры
        char q[160] = "";
        const char *first = NULL;
        if (exe_hint && exe_hint[0]) {
            snprintf(q, sizeof(q), "\"%s\"", exe_hint);
            first = strstr(buf, q);
        }
        if (jet && !first) {
            logmsg("jetsam-отчёт %s: процесса игры в нём нет (выгрузили другое приложение)", nm);
            free(buf);
            continue;
        }

        logmsg("ОТЧЁТ iOS: %s (%lld байт)", nm, (long long)st.st_size);
        print_window(buf, len, 0, 0, 500, "начало");
        {
            const char *p = first; int hits = 0;
            while (p && hits < 2) {
                print_window(buf, len, (size_t)(p - buf), 350, 350, "запись процесса игры");
                p = strstr(p + strlen(q), q); hits++;
            }
        }
        const char *k = strstr(buf, "\"termination\"");
        if (!k) k = strstr(buf, "\"exception\"");
        if (k) print_window(buf, len, (size_t)(k - buf), 0, 500, "причина");
        free(buf);
        copy_report(full, nm);
    }
    closedir(d);
    if (!found) logmsg("новых отчётов iOS о падении/jetsam не найдено");
}

// ---------------------------------------------------------------- main
// ---------------------------------------------------------------- автопоиск игры среди установленных приложений
#define APPS_DIR "/var/containers/Bundle/Application"

typedef struct {
    int  found;
    char needle[512];     // "/UUID/NAME.app/" — подстрока пути процесса
    char appname[128];    // "NAME.app"
    char exe[128];
    char bundle_id[128];
} game_t;

static int is_game_app(const char *id, const char *exe, const char *name, const char *disp) {
    static const char *keys[] = { "neverness", "hottagames", "hotta" };
    const char *f[4] = { id, exe, name, disp };
    for (int i = 0; i < 4; i++) {
        if (!f[i][0]) continue;
        for (int k = 0; k < 3; k++) if (strcasestr(f[i], keys[k])) return 1;
        if (strcasecmp(f[i], "nte") == 0) return 1;
    }
    return 0;
}

// mode 0 — тихий поиск; mode 1 — заодно перечислить установленные приложения (когда игра не нашлась)
static int scan_apps(game_t *out, int mode) {
    memset(out, 0, sizeof(*out));
    DIR *d = opendir(APPS_DIR);
    if (!d) { if (mode) logmsg("каталог приложений недоступен: %s (errno %d)", APPS_DIR, errno); return 0; }
    int cand = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char sub[600];
        snprintf(sub, sizeof(sub), "%s/%s", APPS_DIR, de->d_name);
        DIR *d2 = opendir(sub);
        if (!d2) continue;
        struct dirent *e2;
        while ((e2 = readdir(d2))) {
            size_t L = strlen(e2->d_name);
            if (L < 5 || strcmp(e2->d_name + L - 4, ".app") != 0) continue;
            char pl[1100];
            snprintf(pl, sizeof(pl), "%s/%s/Info.plist", sub, e2->d_name);
            CFDictionaryRef info = read_plist_file(pl);
            if (!info) continue;
            char id[128] = "", ex[128] = "", nm[128] = "", dn[128] = "";
            dict_string(info, CFSTR("CFBundleIdentifier"), id, sizeof(id));
            dict_string(info, CFSTR("CFBundleExecutable"), ex, sizeof(ex));
            dict_string(info, CFSTR("CFBundleName"), nm, sizeof(nm));
            dict_string(info, CFSTR("CFBundleDisplayName"), dn, sizeof(dn));
            CFRelease(info);
            if (is_game_app(id, ex, nm, dn)) {
                cand++;
                if (!out->found) {
                    out->found = 1;
                    snprintf(out->needle, sizeof(out->needle), "/%s/%s/", de->d_name, e2->d_name);
                    strlcpy(out->appname, e2->d_name, sizeof(out->appname));
                    strlcpy(out->exe, ex, sizeof(out->exe));
                    strlcpy(out->bundle_id, id, sizeof(out->bundle_id));
                }
            } else if (mode && strncmp(id, "com.apple.", 10) != 0) {
                logmsg("  установлено: id=%s exe=%s папка=%s", id, ex, e2->d_name);
            }
        }
        closedir(d2);
    }
    closedir(d);
    return cand;
}

// Итоговые значения: что искать в пути процесса, имя .app (для твика) и имя исполняемого файла (для отчётов)
static void effective_target(const config_t *c, const game_t *g,
                             char *needle, size_t nc, char *app, size_t ac, char *hint, size_t hc) {
    needle[0] = app[0] = hint[0] = 0;
    bool automatic = c->target[0] == 0 || strcasecmp(c->target, "auto") == 0;
    if (automatic) {
        if (g->found) {
            strlcpy(needle, g->needle, nc);
            strlcpy(app, g->appname, ac);
            strlcpy(hint, g->exe, hc);
        }
        return;
    }
    strlcpy(needle, c->target, nc);
    const char *dot = strstr(c->target, ".app");
    if (dot) {
        const char *start = dot;
        while (start > c->target && start[-1] != '/') start--;
        size_t n = (size_t)(dot - start);
        if (n + 5 < ac) { memcpy(app, start, n); strlcpy(app + n, ".app", ac - n); }
        if (n < hc) { memcpy(hint, start, n); hint[n] = 0; }
    } else {
        strlcpy(hint, c->target, hc);
    }
}

typedef struct {
    pid_t    pid;
    time_t   start;
    uint64_t peak;
    uint64_t last;
    time_t   next_sample;
    char     exe[128];
} session_t;

static void exe_basename(const char *path, char *out, size_t cap) {
    const char *s = strrchr(path, '/');
    strlcpy(out, s ? s + 1 : path, cap);
}

int main(int argc, char **argv) {
    ensure_dirs();

    config_t defaults;
    memset(&defaults, 0, sizeof(defaults));
    defaults.enabled = 1;
    strlcpy(defaults.target, argc > 1 ? argv[1] : "auto", sizeof(defaults.target));
    defaults.prio  = argc > 2 ? atoi(argv[2]) : 14;
    defaults.limit = argc > 3 ? atoi(argv[3]) : 3500;
    defaults.res_percent = 100;
    defaults.fps_cap = 0;

    logmsg("===== ntekeeper %s запущен (uid=%d) =====", NTK_VERSION, getuid());
    log_system_info();

    if (!load_syms()) {
        logmsg("КРИТИЧНО: не найдены системные функции (dlsym): %s", dlerror());
        return 1;
    }
    if (!p_pid_rusage) logmsg("предупреждение: proc_pid_rusage недоступна — footprint не будет виден");

    notify_register_check(NTK_NOTIFY_CONFIG, &g_cfg_tok);
    notify_register_check(NTK_NOTIFY_HELLO, &g_hello_tok);

    config_t cfg;
    load_config(&cfg, &defaults);

    game_t game;
    memset(&game, 0, sizeof(game));
    char needle[512], appname[128], hint[128];
    char published_app[128] = "?";
    time_t next_app_scan = 0;
    int listed_once = 0;

    // --- первая попытка найти игру среди установленных приложений
    int cand = scan_apps(&game, 0);
    if (game.found) {
        logmsg("игра найдена среди установленных: bundle id=%s, папка=%s, исполняемый=%s (кандидатов: %d)",
               game.bundle_id, game.appname, game.exe, cand);
    } else if (cfg.target[0] == 0 || strcasecmp(cfg.target, "auto") == 0) {
        logmsg("игра НЕ найдена среди установленных приложений. Список установленных (кроме Apple):");
        scan_apps(&game, 1);
        listed_once = 1;
    }
    next_app_scan = time(NULL) + 60;

    effective_target(&cfg, &game, needle, sizeof(needle), appname, sizeof(appname), hint, sizeof(hint));
    publish_config(&cfg, appname);
    strlcpy(published_app, appname, sizeof(published_app));
    logmsg("настройки: включено=%d, папка='%s' (ищу в путях процессов: '%s'), приоритет=%d, лимит=%d МБ, масштаб=%d%%, fps-лимит=%d",
           cfg.enabled, cfg.target, needle, cfg.prio, cfg.limit, cfg.res_percent, cfg.fps_cap);

    logmsg("поиск отчётов iOS за последние 6 часов (имя процесса: '%s'):", hint);
    scan_reports(time(NULL) - 6 * 3600, hint);

    session_t sess;
    memset(&sess, 0, sizeof(sess));
    sess.pid = -1;
    time_t scan1 = 0, scan2 = 0;
    char last_exe[128] = "";

    time_t last_cfg_check = time(NULL);
    time_t last_mtime = 0;
    { struct stat st; if (stat(NTK_PREFS_PATH, &st) == 0) last_mtime = st.st_mtime; }

    for (;;) {
        time_t now = time(NULL);

        // раз в минуту, пока игра не запущена, перепроверяем установленные приложения
        // (игру могли установить/обновить — путь с UUID меняется)
        if (now >= next_app_scan && sess.pid <= 0) {
            next_app_scan = now + 60;
            game_t g2;
            scan_apps(&g2, 0);
            if (strcmp(g2.needle, game.needle) != 0) {
                game = g2;
                if (game.found)
                    logmsg("игра найдена/обновлена: bundle id=%s, папка=%s, исполняемый=%s",
                           game.bundle_id, game.appname, game.exe);
                else if (!listed_once) {
                    logmsg("игра НЕ найдена среди установленных приложений. Список (кроме Apple):");
                    scan_apps(&g2, 1);
                    listed_once = 1;
                }
            }
        }

        if (now - last_cfg_check >= 2) {
            last_cfg_check = now;
            struct stat st;
            time_t m = (stat(NTK_PREFS_PATH, &st) == 0) ? st.st_mtime : 0;
            if (m != last_mtime) {
                last_mtime = m;
                load_config(&cfg, &defaults);
                if (sess.pid > 0) sess.pid = -2;   // пересоздать запись о сессии с новыми значениями
                effective_target(&cfg, &game, needle, sizeof(needle), appname, sizeof(appname), hint, sizeof(hint));
                publish_config(&cfg, appname);
                strlcpy(published_app, appname, sizeof(published_app));
                logmsg("настройки обновлены: включено=%d, папка='%s', приоритет=%d, лимит=%d МБ, масштаб=%d%%, fps-лимит=%d",
                       cfg.enabled, cfg.target, cfg.prio, cfg.limit, cfg.res_percent, cfg.fps_cap);
            }
        }

        effective_target(&cfg, &game, needle, sizeof(needle), appname, sizeof(appname), hint, sizeof(hint));
        if (strcmp(appname, published_app) != 0) {
            publish_config(&cfg, appname);
            strlcpy(published_app, appname, sizeof(published_app));
            logmsg("для твика опубликована игра: '%s'", appname[0] ? appname : "(не найдена)");
        }

        check_hello();

        // отложенный поиск отчётов после завершения игры
        if (scan1 && now >= scan1) { scan1 = 0; logmsg("поиск отчётов (через 6 с после выхода игры):"); scan_reports(sess.start - 10, last_exe[0] ? last_exe : hint); }
        if (scan2 && now >= scan2) { scan2 = 0; logmsg("поиск отчётов (через 45 с после выхода игры):"); scan_reports(sess.start - 10, last_exe[0] ? last_exe : hint); }

        if (!cfg.enabled || !needle[0]) { usleep(1000000); continue; }

        char path[PROC_PIDPATHINFO_MAXSIZE];
        path[0] = 0;
        pid_t pid = find_target(needle, path, sizeof(path));

        if (pid > 0 && pid != sess.pid) {
            bool fresh = sess.pid != -2;
            sess.pid = pid;
            if (fresh) {
                sess.start = now; sess.peak = 0; sess.last = 0; sess.next_sample = 0;
                exe_basename(path, sess.exe, sizeof(sess.exe));
                strlcpy(last_exe, sess.exe, sizeof(last_exe));
                logmsg("--- игра запущена: pid %d, путь %s", pid, path);
                log_game_bundle(path);
                logmsg("свободно RAM сейчас: ~%llu МБ, footprint игры: %llu МБ",
                       (unsigned long long)free_mb(), (unsigned long long)footprint_mb(pid));
            }
            protect(pid, cfg.prio, cfg.limit, 1);
        } else if (pid > 0) {
            protect(pid, cfg.prio, cfg.limit, 0);
            uint64_t fp = footprint_mb(pid);
            if (fp) { sess.last = fp; if (fp > sess.peak) sess.peak = fp; }
            if (now >= sess.next_sample) {
                sess.next_sample = now + 5;
                logmsg("память: footprint=%llu МБ (пик %llu МБ), свободно RAM ~%llu МБ, прошло %lld с",
                       (unsigned long long)sess.last, (unsigned long long)sess.peak,
                       (unsigned long long)free_mb(), (long long)(now - sess.start));
            }
        } else if (sess.pid > 0) {
            logmsg("--- игра ЗАВЕРШИЛАСЬ (pid %d): прожила %lld с, последний footprint=%llu МБ, пик=%llu МБ",
                   sess.pid, (long long)(now - sess.start),
                   (unsigned long long)sess.last, (unsigned long long)sess.peak);
            sess.pid = -1;
            scan1 = now + 6;
            scan2 = now + 45;
        } else if (sess.pid == -2) {
            sess.pid = -1;
        }

        usleep(pid > 0 ? 250000 : 1000000);
    }
    return 0;
}
