// ntekeeper — держит игру в памяти: делает лимит памяти нефатальным
// и поднимает jetsam-приоритет процесса. Работает как root-демон,
// в саму игру НЕ инжектится (меньше шансов спалиться античитом).
//
// Аргументы (задаются в LaunchDaemon plist):
//   argv[1] — часть пути к исполняемому файлу игры, например "NTE.app/"
//   argv[2] — jetsam-приоритет (10 = обычное активное приложение, по умолчанию 14)
//   argv[3] — лимит памяти в МБ (по умолчанию 3500)

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <CoreFoundation/CoreFoundation.h>

#define PROC_PIDPATHINFO_MAXSIZE 4096
#include <dlfcn.h>

// Приватные функции грузим через dlsym, чтобы не зависеть от того,
// есть ли их символы в SDK (в стоковом iOS SDK их может не быть).
static int (*proc_listallpids)(void *buffer, int buffersize);
static int (*proc_pidpath)(int pid, void *buffer, uint32_t buffersize);
static int (*memorystatus_control)(uint32_t command, int32_t pid, uint32_t flags,
                                   void *buffer, size_t buffersize);

static int load_syms(void) {
    void *h = dlopen("/usr/lib/libSystem.B.dylib", RTLD_NOW);
    if (!h) h = RTLD_DEFAULT;
    proc_listallpids     = dlsym(h, "proc_listallpids");
    proc_pidpath         = dlsym(h, "proc_pidpath");
    memorystatus_control = dlsym(h, "memorystatus_control");
    return proc_listallpids && proc_pidpath && memorystatus_control;
}

#define MEMORYSTATUS_CMD_SET_PRIORITY_PROPERTIES 2
#define MEMORYSTATUS_CMD_SET_MEMLIMIT_PROPERTIES 7

typedef struct {
    int32_t  priority;
    uint64_t user_data;
} memorystatus_priority_properties_t;

typedef struct {
    int32_t  memlimit_active;
    uint32_t memlimit_active_attr;   // 0 = лимит НЕ фатальный
    int32_t  memlimit_inactive;
    uint32_t memlimit_inactive_attr;
} memorystatus_memlimit_properties_t;


// ---- Настройки из панели в Настройках iOS ----
// Файл пишет Настройки (PreferenceLoader), демон читает его напрямую (он root).
// Если файла нет — используются аргументы из LaunchDaemon plist.
#define PREFS_PATH "/var/mobile/Library/Preferences/com.local.ntekeeper.plist"

typedef struct {
    int     enabled;
    char    target[256];
    int32_t prio;
    int32_t limit;
} config_t;

static CFDictionaryRef read_prefs(void) {
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL,
                       (const UInt8 *)PREFS_PATH, (CFIndex)strlen(PREFS_PATH), false);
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

static void load_config(config_t *c, const config_t *defaults) {
    *c = *defaults;
    CFDictionaryRef d = read_prefs();
    if (!d) return;

    CFTypeRef v = CFDictionaryGetValue(d, CFSTR("enabled"));
    if (v && CFGetTypeID(v) == CFBooleanGetTypeID())
        c->enabled = CFBooleanGetValue((CFBooleanRef)v) ? 1 : 0;
    else if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        int n = 1; CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n);
        c->enabled = n != 0;
    }

    v = CFDictionaryGetValue(d, CFSTR("priority"));
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        int n; if (CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n) && n > 0 && n < 100) c->prio = n;
    }
    v = CFDictionaryGetValue(d, CFSTR("limit"));
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        int n; if (CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n) && n >= 512 && n <= 16384) c->limit = n;
    }
    v = CFDictionaryGetValue(d, CFSTR("target"));
    if (v && CFGetTypeID(v) == CFStringGetTypeID()) {
        char buf[256];
        if (CFStringGetCString((CFStringRef)v, buf, sizeof(buf), kCFStringEncodingUTF8) && buf[0])
            strlcpy(c->target, buf, sizeof(c->target));
    }
    CFRelease(d);
}

static void logmsg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#include <stdarg.h>
static void logmsg(const char *fmt, ...) {
    time_t t = time(NULL);
    char ts[32];
    strftime(ts, sizeof(ts), "%H:%M:%S", localtime(&t));
    fprintf(stderr, "[%s] ", ts);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

static pid_t find_target(const char *needle) {
    int n = proc_listallpids(NULL, 0);
    if (n <= 0) return -1;
    int cap = n + 64;
    pid_t *pids = calloc(cap, sizeof(pid_t));
    if (!pids) return -1;
    n = proc_listallpids(pids, cap * (int)sizeof(pid_t));

    char path[PROC_PIDPATHINFO_MAXSIZE];
    pid_t found = -1;
    for (int i = 0; i < n; i++) {
        if (pids[i] <= 0) continue;
        if (proc_pidpath(pids[i], path, sizeof(path)) <= 0) continue;
        if (strstr(path, needle)) { found = pids[i]; break; }
    }
    free(pids);
    return found;
}

static void protect(pid_t pid, int32_t prio, int32_t limit_mb, int verbose) {
    // runningboardd сбрасывает эти значения при смене состояния приложения,
    // поэтому вызываем это постоянно, а не один раз.
    memorystatus_memlimit_properties_t ml = { limit_mb, 0, limit_mb, 0 };
    int r1 = memorystatus_control(MEMORYSTATUS_CMD_SET_MEMLIMIT_PROPERTIES,
                                  pid, 0, &ml, sizeof(ml));
    int e1 = errno;

    memorystatus_priority_properties_t pp = { prio, 0 };
    int r2 = memorystatus_control(MEMORYSTATUS_CMD_SET_PRIORITY_PROPERTIES,
                                  pid, 0, &pp, sizeof(pp));
    int e2 = errno;

    if (verbose || r1 != 0 || r2 != 0)
        logmsg("pid %d: memlimit=%s(%d) priority=%s(%d)", pid,
               r1 == 0 ? "ok" : "FAIL", r1 == 0 ? 0 : e1,
               r2 == 0 ? "ok" : "FAIL", r2 == 0 ? 0 : e2);
}

int main(int argc, char **argv) {
    config_t defaults;
    defaults.enabled = 1;
    strlcpy(defaults.target, argc > 1 ? argv[1] : "NTE.app/", sizeof(defaults.target));
    defaults.prio  = argc > 2 ? atoi(argv[2]) : 14;
    defaults.limit = argc > 3 ? atoi(argv[3]) : 3500;

    if (!load_syms()) {
        logmsg("не удалось найти системные функции (dlsym): %s", dlerror());
        return 1;
    }

    config_t cfg;
    load_config(&cfg, &defaults);
    logmsg("ntekeeper started: enabled=%d target='%s' priority=%d limit=%dMB uid=%d",
           cfg.enabled, cfg.target, cfg.prio, cfg.limit, getuid());

    pid_t last = -1;
    time_t last_cfg_check = time(NULL);
    time_t last_mtime = 0;
    {
        struct stat st;
        if (stat(PREFS_PATH, &st) == 0) last_mtime = st.st_mtime;
    }

    for (;;) {
        // раз в 2 секунды проверяем, не менялись ли настройки
        time_t now = time(NULL);
        if (now - last_cfg_check >= 2) {
            last_cfg_check = now;
            struct stat st;
            time_t m = (stat(PREFS_PATH, &st) == 0) ? st.st_mtime : 0;
            if (m != last_mtime) {
                last_mtime = m;
                load_config(&cfg, &defaults);
                last = -1;   // чтобы заново записать в лог
                logmsg("настройки обновлены: enabled=%d target='%s' priority=%d limit=%dMB",
                       cfg.enabled, cfg.target, cfg.prio, cfg.limit);
            }
        }

        if (!cfg.enabled) { usleep(1000000); continue; }

        pid_t pid = find_target(cfg.target);
        if (pid > 0) {
            protect(pid, cfg.prio, cfg.limit, pid != last);
            if (pid != last) logmsg("игра найдена, pid %d", pid);
        } else if (last > 0) {
            logmsg("игра (pid %d) завершилась", last);
        }
        last = pid;
        usleep(pid > 0 ? 250000 : 1000000);
    }
    return 0;
}
