// Общие определения демона, твика и панели настроек.
#ifndef NTK_SHARED_H
#define NTK_SHARED_H

#ifndef NTK_VERSION
#define NTK_VERSION "dev"

#endif

// Каталог диагностики (создаёт демон, читает панель в Настройках)
#define NTK_DIAG_DIR   "/var/mobile/Library/NTEKeeper"
#define NTK_DIAG_LOG   NTK_DIAG_DIR "/diagnostics.log"
#define NTK_REPORT_DIR NTK_DIAG_DIR "/reports"
#define NTK_PREFS_PATH "/var/mobile/Library/Preferences/com.local.ntekeeper.plist"

// Канал демон -> твик в игре: Darwin-notify state (не зависит от песочницы).
//   биты 0      : 1 = демон опубликовал настройки
//   биты 8..23  : масштаб рендера в промилле (300..1000)
//   биты 24..31 : лимит FPS (0 = без лимита)
//   биты 32..63 : FNV-1a хэш имени папки игры (например "NTE.app"); твик включается только при совпадении
#define NTK_NOTIFY_CONFIG "com.local.ntekeeper.config"

// Канал твик -> демон (диагностика): твик отмечается при загрузке и при каждом изменении
//   биты 0..15  : применённый масштаб в промилле
//   биты 16..23 : применённый лимит FPS
//   биты 24..31 : сколько раз масштаб применён (до 255)
//   биты 32..63 : unix-время
#define NTK_NOTIFY_HELLO  "com.local.ntekeeper.hello"

static inline unsigned int ntk_fnv1a(const char *s) {
    unsigned int h = 2166136261u;
    while (s && *s) { h ^= (unsigned char)*s++; h *= 16777619u; }
    return h;
}

#endif
