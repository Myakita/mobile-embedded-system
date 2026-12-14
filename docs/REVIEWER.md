# Проверка стенда рецензентом

Для того, кто смотрит проект, но не писал его: что запустить, что проверить без запуска и чего стенд не
доказывает. Устройство стенда — `README.md`, раздел 15; что считается приёмкой — `docs/acceptance/README.md`;
что гоняет CI и как устроены проверки — `docs/TESTING.md`. Команды ниже взяты из `Makefile`, `ci/fullstand.sh`
и `ci/demo.py`.

Сначала рабочая копия на коммите выпуска (без сабмодулей не собираются тесты):

```text
git clone --recurse-submodules https://github.com/Myakita/mobile-embedded-system.git
cd mobile-embedded-system
git checkout <тег выпуска> && git submodule update --init --recursive
```

## 1. Только Docker (Mac и Linux)

Нужен Docker. Не нужны QEMU, Android SDK и образ.

```text
make docker-check     # check, e2e, demo-check и bench в ubuntu:24.04
make docker-demo      # демо с edge внутри контейнера, без QEMU и без приложения (запускается с -it)
```

`make docker-check` не покрывает `make devices` (тесты модулей ядра, `Makefile`, комментарий у `docker-check`).

`make docker-demo` запускает `make demo` внутри контейнера с `ANDROID=skip DEMO_EDGE=host`. В демо:

```text
demo> t                       телеметрия с очередным seq
demo> b                       битый кадр (версия 2): edge отбрасывает, брокер молчит
demo> n 5                     серия из 5 кадров
demo> q                       выход; всё останавливается
```

### Windows

Используйте WSL2: сборка и сценарии рассчитаны на Linux, а файлы с окончаниями строк CRLF (`ci/*.sh`, `Makefile`)
в контейнере не запускаются (`bad interpreter`, `missing separator`).

- Docker Desktop с включённой *WSL integration* для вашего дистрибутива; клонируйте в `~/`, а не в `/mnt/c/...`
  (иначе bind-mount в Docker в разы медленнее). Команды раздела 1 запускаются из терминала WSL как на Linux.
- В репозитории есть `.gitattributes` (LF для всего, кроме `*.bat`). Клон, сделанный до него, остаётся с CRLF:
  склонируйте заново или перепроверьте файлы (стирает незакоммиченные правки):
  `git rm -r --cached . && git reset --hard`, затем то же в сабмодулях:
  `git submodule foreach --recursive 'git rm -r --cached . && git reset --hard'`. `make guard` (проверка
  `line-endings`) называет файлы, оставшиеся с CRLF.
- Без WSL2, PowerShell (команды из цели `docker-check`):

  ```text
  docker build -q -f ci/dev.Dockerfile -t mes-dev .
  docker run --rm -e CI=1 -v "${PWD}:/repo" mes-dev make check e2e demo-check bench BUILD_DIR=build/docker
  ```

- Без WSL2, Git Bash: нужны `MSYS_NO_PATHCONV=1` (иначе пути вида `/repo` переписываются) и путь Windows через
  `pwd -W`; для `-it` (демо) добавьте `winpty`:

  ```text
  MSYS_NO_PATHCONV=1 docker run --rm -e CI=1 -v "$(pwd -W):/repo" mes-dev make check e2e demo-check bench BUILD_DIR=build/docker
  MSYS_NO_PATHCONV=1 winpty docker run --rm -it -v "$(pwd -W):/repo" mes-dev make build demo ANDROID=skip DEMO_EDGE=host BUILD_DIR=build/docker
  ```

Команды рассчитаны на WSL2 с Docker Desktop.

## 2. Образ Yocto в QEMU

Нужны `qemu-system-x86_64`, `mosquitto`, `mosquitto_sub`, `mosquitto_pub`, `openssl`, `zstd`. На Mac:
`brew install qemu mosquitto zstd`; на Linux: `apt install qemu-system-x86 mosquitto mosquitto-clients zstd openssl`
(подсказки выводят `ci/fullstand.sh` и `ci/demo.py`). `gh` не нужен, если бандл уже скачан.

1. Со страницы Release (тег `v*`, помечен как prerelease) скачайте все файлы в `build/stand-bundle/`: образ
   `bzImage`, `rootfs.ext4.zst`, `app-debug.apk`, `revisions.txt`, `image-revisions.txt`, `SHA256SUMS`, а также
   `junit.xml` и `junit.xml.sha256` (`SHA256SUMS` их не перечисляет, на запуск не влияют).
   Артефакт `stand-bundle` хранится 14 дней (`README.md`, 15.1), поэтому для долгой работы берите Release.

2. Проверьте контрольные суммы. Все строки должны быть `OK`; при `FAILED` перекачайте файлы.

   ```text
   cd build/stand-bundle && sha256sum -c SHA256SUMS         # Linux
   cd build/stand-bundle && shasum -a 256 -c SHA256SUMS     # Mac
   ```

3. Поднимите стенд из бандла без Android-приложения:

   ```text
   BUNDLE=build/stand-bundle ANDROID=skip make fullstand
   ```

   Сценарии `tests/e2e/*.json` идут против образа из бандла (`EDGE=qemu`), результат пишется в
   `build/stand/junit.xml` и `build/stand/<сценарий>/`. Если `revisions.txt` не совпадает с вашей рабочей копией,
   `fullstand` печатает `note:`: сценарии из рабочей копии, образ и приложение из бандла. После сценариев стенд
   останавливается.

4. Чтобы стенд работал и вы сами отправляли кадры, запустите демо с образом из бандла. Оно берёт `build/stand-bundle`
   само. `DEMO_EDGE=qemu` закрепляет режим образа; без неё демо берёт образ, если есть `qemu-system-x86_64` и бандл,
   иначе `host` или `broker` (`ci/demo.py:58-61`, `docs/DEMO.md`, «Что покажет на вашей машине»):

   ```text
   DEMO_EDGE=qemu make demo
   ```

   Без запущенного Android-эмулятора приложение не участвует. На Mac QEMU идёт без KVM и грузится медленно;
   демо ждёт до 3 минут (`docs/DEMO.md`).

## 3. Без запуска

Если ничего не запускаете, достаточно четырёх мест:

| Что смотреть | Где | Что там |
|---|---|---|
| Страница Release | GitHub, тег `v*`, prerelease | файлы бандла: образ, APK, `SHA256SUMS`, `revisions.txt`, `image-revisions.txt`; текст релиза — `docs/releases/<тег>.md` и `revisions.txt` (`docs/CI.md`, `release.yml`) |
| `junit.xml` и `junit.xml.sha256` | ассеты той же страницы Release | отчёт прогона `stand.yml`, из которого собран релиз; `.sha256` — SHA-256 файла `junit.xml` |
| `stand-report` | артефакт прогона `stand.yml` в GitHub Actions | `junit.xml`, логи по сценариям, logcat приложения, скриншот |
| `docs/acceptance/` | репозиторий | чек-лист Р-01…Р-17 (`README.md`) и шаблон журнала `TEMPLATE.md`; журнал прогона — один файл на прогон |

Релиз собирается только из бандла, у которого `revisions.txt` и `image-revisions.txt` указывают на тот же коммит
системы (`.github/workflows/release.yml`, шаг «Pick a stand.yml run»). Журнал приёмки ведёт участник, не
писавший проверяемый компонент; Р-17 отсылает к этому документу (`docs/acceptance/README.md`).

## 4. Чего стенд не доказывает

Критерии в `README.md`, 15.2, прямо названы «эмулируемым стендом»: синтетические данные, виртуальный термометр и
Android-эмулятор (`README.md`, строка с «Используются синтетические данные»). Из этого следует, что стенд не доказывает:

- **Железо.** Edge в стенде — Linux-устройство, эмулирующее Raspberry Pi с виртуальной периферией (`README.md`, 15.2 и
  раздел «5. Edge-устройство»); образ запускается в QEMU (`make qemu`, `Makefile`). 15.2 упоминает только образ в QEMU и
  эмулятор, физической платы в критериях нет.
- **Радио LoRa.** В `docs/TESTING.md`, «Модель LoRa для трёх виртуальных узлов», моделируется обмен на уровне кадров,
  радиоканал и радиомодем не используются. Координатор пересылает события по локальным каналам IPC согласно
  топологии A–B и B–C; каждый процесс хранит состояние своего узла.
- **Сеть Android для IP-путей.** В `README.md`, 15.2, строка «IP-пути Android», проверяются Wi‑Fi и виртуальный
  мобильный интерфейс Android; тип мобильной сети берётся из диагностики эмулятора.
- **Настоящие данные.** Учебный термометр публикует синтетический отсчёт 21,5 °C и обменивается JSON-сообщениями
  (`docs/TESTING.md`, «Учебный термометр и debug-экран Android»). GNSS и IMU — синтетическая траектория из файла
  (`tests/position/bench-trajectory.txt`). Ключи в AEAD-фикстуре открытые тестовые (`docs/TESTING.md`).
- **Температурный режим edge в образе.** Ветка `--bench-temperature` в образе есть, автоматической проверки на
  неё нет (`docs/TESTING.md`, «Учебный термометр и debug-экран Android»).
- **Android-часть вручную.** Экраны приложения проходит участник руками по чек-листу Р-01…Р-17 в
  `docs/acceptance/README.md` (например, карта — Р-07, иерархия — Р-04). Экран «Стенд термометра» в чек-листе не
  назван; значка в лаунчере у него нет, запуск: `adb shell am start -n com.example.mobile_embedded_system/.transport.TemperatureBenchActivity`.
  Ручная проверка описана в `docs/TESTING.md`, «Учебный термометр и debug-экран Android». Автоматический
  прогон `ci/stand_direct_ui.py` требует выделенный AVD (`docs/TESTING.md`, «Прямой TCP»). Приложение автоматически
  участвует в `stand.yml`; `make fullstand` и `make demo` подключают его, если `adb` видит запущенный Android-эмулятор
  (`ci/fullstand.sh`, `docs/DEMO.md`). `ANDROID=skip` отключает это. В `docs/DEMO.md` часть с приложением отдельно
  отмечена как не опробованная на машине автора.
- **Зелёный `make check`.** Выпуск из Git дополнительно требует зелёного `make check` с закреплёнными указателями
  подмодулей (`README.md`, 15.2). Бандл и Release этого не доказывают; запускайте сами: `make check`
  (на Mac `make docker-check`).

## 5. Стенд с Android-приложением (Р-13, Р-17)

Для приёмки с приложением. Раздел 2 со `ANDROID=skip` приложения не даёт, карточку участника (Р-06) тогда не открыть.

- APK — `app-debug.apk` из бандла (`build/stand-bundle/app-debug.apk`). Установка, PIN и два эмулятора (командир
  `emulator-5554`, боец `emulator-5556`) — `docs/EMULATOR_ENROLL.md`, разделы «Что нужно заранее» и «Какой APK ставить».
  Файлы стенда (`provision.properties`, `broker.properties`, `ca.crt`) читает только debug-сборка.
- Стенд с образом из бандла и приложением: `DEMO_EDGE=qemu make demo` при запущенном Android-эмуляторе. `ci/demo.py`
  создаёт `stand.Android` (строка 164), APK ставит `ci/stand.py` (строка 158), если `adb` видит эмулятор; `ANDROID=skip` это отключает.
  Если на эмуляторе включён PIN, приложение стоит на экране блокировки, пока его не введут: `make demo` ждёт подписки до 180 с
  (в CI 30 с) и пишет об этом строку; введите PIN сразу после запуска, иначе приложение отбрасывается и команда `i` недоступна.
- Кадры для Р-06 на стенде `make demo`: команда `i` в приглашении `demo>` печатает готовую строку `ci/accept_inject.py good ...` с
  путями к `provision.properties` и `ca.crt` этого запуска (рабочий каталог `mes-demo-*` временный, удаляется при выходе) и логином
  edge к брокеру с ACL. Строку выполняют в другом окне терминала из корня репозитория; нужны python с `cryptography` и `mosquitto_pub`.
  - Брокер демо с ACL и без анонимного входа (`emulator/stand/lib.sh:151-153`): публиковать может только логин edge, и только в топик
    своего `EDGE_SERIAL`. Поэтому `--device-serial` не задают: серийный номер кадра по умолчанию (430572065) и есть `EDGE_SERIAL`.
    Серийный номер бойца 99881101 на этом брокере не пройдёт.
  - Роль: `role=${STAND_APP_ROLE:-commander}` (`emulator/stand/lib.sh:242`), `userId` по умолчанию 1000, `binding=lenient` (`lib.sh:257`);
    ключ новый на каждый запуск (`lib.sh:243`). Команда `i` берёт ключ из `provision.properties` этого запуска.
  - Команда `i` работает только при запущенном эмуляторе: без него файлов приложения нет (`ci/demo.py`, `inject_command`).
- `make fullstand` с приложением пишет файлы в `build/stand/<сценарий>/app/` (`ci/stand.py:247`, `:324`, `:360`), но брокер
  сценария останавливается после прогона (`ci/stand.py:268-278`) и тоже с ACL, поэтому для инъекции он не годится.
- Ручной брокер без ACL из `docs/EMULATOR_ENROLL.md` (шаги 1–2) остаётся для Р-06, Р-08, Р-09 с серийным номером бойца 99881101,
  но он не поднимает edge и образ из бандла. Для Р-17 («стенд из Release») используйте `make demo` и команду `i`.
- `make fullstand` (раздел 2, шаг 3) после сценариев останавливает стенд, поэтому ручной Р-06 после него невозможен.
- Р-13: участник создаёт сеть и привязку по `docs/acceptance/README.md`, пункты Р-01 и Р-02 (узел бойца — «+ УЗЕЛ» с
  `userId`, устройство — «Устройства» → «ЗАРЕГИСТРИРОВАТЬ»). Таймер и его границы — там же, пункт Р-13.

## 6. Предыдущий Release (Р-16)

Команды — `docs/acceptance/COMMANDS.md`, раздел «Р-16». Порядок повторяет откат в `.github/workflows/release.yml`
(задание `rollback`, шаг «Previous release, its own scenarios»): ассеты предыдущего тега скачиваются в `build/rollback`,
затем `ci/fullstand.sh` с `BUNDLE=build/rollback ANDROID=skip CI=true`. Конфигурация стенда берётся из коммита
предыдущего тега, а не из кандидата.
