# ntekeeper

Делает лимит памяти Neverness to Everness нефатальным и поднимает её jetsam-приоритет.
Rootless (Dopamine), iOS 15–16. Сборка: GitHub Actions → артефакт ntekeeper-deb.

## Сборка через GitHub
1. Создай репозиторий и залей туда содержимое этой папки (вместе со скрытой папкой `.github`).
2. Вкладка **Actions** → workflow **Build ntekeeper** запустится сам (или нажми **Run workflow**).
3. Когда сборка позеленеет, открой её и скачай артефакт `ntekeeper-deb` (внутри zip лежит .deb).

## Установка
Открой .deb в Sileo или Filza → установить. Служба стартует сама.
Лог: `/var/mobile/ntekeeper.log`.

## Настройка
`/var/jb/Library/LaunchDaemons/com.local.ntekeeper.plist`:
- имя папки игры (`NTE.app/` — проверь точное в Filza),
- приоритет (14; если респринги — поставь 12),
- лимит в МБ (3500).
После изменения — перезагрузка или
`launchctl unload ... && launchctl load ...` в терминале от root.
