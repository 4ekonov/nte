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
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/types.h>
#include <signal.h>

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

// Убивает остальные пользовательские приложения (App Store / sideload),
// чтобы освободить память до резкого скачка потребления игрой.
// Системные процессы и джейлбрейк-приложения (/var/jb/Applications) не трогает.
static void clear_background(pid_t game, const char *needle) {
    int n = proc_listallpids(NULL, 0);
    if (n <= 0) return;
    int cap = n + 64;
    pid_t *pids = calloc(cap, sizeof(pid_t));
    if (!pids) return;
    n = proc_listallpids(pids, cap * (int)sizeof(pid_t));

    char path[PROC_PIDPATHINFO_MAXSIZE];
    pid_t self = getpid();
    for (int i = 0; i < n; i++) {
        pid_t p = pids[i];
        if (p <= 1 || p == game || p == self) continue;
        if (proc_pidpath(p, path, sizeof(path)) <= 0) continue;
        if (!strstr(path, "/Bundle/Application/")) continue;
        if (strstr(path, needle)) continue;
        if (kill(p, SIGKILL) == 0)
            logmsg("убрал из памяти: %s (pid %d)", path, p);
    }
    free(pids);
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
    const char *target = argc > 1 ? argv[1] : "NTE.app/";
    int32_t prio  = argc > 2 ? atoi(argv[2]) : 16;
    int32_t limit = argc > 3 ? atoi(argv[3]) : 3500;
    int clear_bg  = argc > 4 ? atoi(argv[4]) : 1;   // 1 = убивать фоновые приложения

    if (!load_syms()) {
        logmsg("не удалось найти системные функции (dlsym): %s", dlerror());
        return 1;
    }
    logmsg("ntekeeper started: target='%s' priority=%d limit=%dMB clear_bg=%d uid=%d",
           target, prio, limit, clear_bg, getuid());

    pid_t last = -1;
    int tick = 0;
    for (;;) {
        pid_t pid = find_target(target);
        if (pid > 0) {
            protect(pid, prio, limit, pid != last);
            if (pid != last) logmsg("игра найдена, pid %d", pid);
            if (clear_bg && (pid != last || ++tick % 8 == 0))   // раз в ~2 секунды
                clear_background(pid, target);
        } else if (last > 0) {
            logmsg("игра (pid %d) завершилась", last);
        }
        last = pid;
        usleep(pid > 0 ? 250000 : 1000000);
    }
    return 0;
}
