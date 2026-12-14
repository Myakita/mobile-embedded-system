# Интеграционные тесты: состав, критерии, формат (#28)

Родительские задачи: [#4](https://github.com/Myakita/mobile-embedded-system/issues/4) (подход) и
[#5](https://github.com/Myakita/mobile-embedded-system/issues/5) (автоматизация). Как устроен CI —
в [CI.md](CI.md); здесь только то, что проверяют интеграционные тесты и как их описывать.

Статус каждого пункта указан явно: **есть** — работает в репозитории, **план** — описано здесь, код
добавляется по плану. Документ — рабочий формат для исполнителей #29, #30, #32, #33; если формат мешает вашему
сценарию, правьте его в этом файле, а не обходите.

## Точки взаимодействия

```
мок JSON ──▶ emu> / cli.py run ──▶ UART (pty) ──▶ edge ──▶ брокер MQTT (TLS+ACL) ──▶ приложение
 IP-1                IP-2            IP-3          IP-4              IP-5
```

| ID | Граница | Что проходит | Статус |
|---|---|---|---|
| IP-1 | мок → `emulator/cli.py` | сценарий JSON, кодек `emulator/lmash_v1.py`, сверка `wireHex` с `protocol/vectors/` | есть (`emulator/tests/test_cli.py`) |
| IP-2 | `cli.py` → edge | 54 байта LMash v1 в рамке К-1 (59 байт, `protocol/spec/uart-framing-v1.md`) через pty (в образе — дополнительный serial QEMU на порту `0x2e8`) | есть: `EDGE=host` и `EDGE=qemu` |
| IP-3 | edge → брокер | MQTT 8883, TLS, логин, QoS 0 для TELEMETRY и QoS 1 для COMMAND; топик `<root>/<path>/telemetry/to/<dst>/from/<src>` как в `MqttTopicBuilder` приложения | есть (`rpi-app/`, #22) |
| IP-4 | брокер → приложение | подписка приложения, разбор пакета (`LMashPayload`) | есть (`stand.yml`, #26) |
| IP-5 | приложение → брокер → edge | запечатанный приказ вниз, ACK вверх | есть для командира-скрипта (`ci/stand_order.py`, ниже), для приложения нет |

CAN, I²C и GPIO у `cli.py` есть как самостоятельные интерфейсы (`can.send`, `i2c.*`, `gpio.*`), но
полный пакет LMash в классический CAN-кадр (8 байт) не помещается, поэтому сквозной путь телеметрии
идёт через UART. Их проверка — отдельные сценарии эмулятор ↔ edge (#30).

## Формат сценария

Сценарий — это **существующий JSON-формат `emulator/cli.py`** без расширений: `devices`, `process`,
`events`. Новых полей нет, потому что `cli.validate` отвергает неизвестные ключи, а чужой CLI
мы не меняем. Что нужно знать:

- `devices` поднимает интерфейсы; путь pty каждого UART процесс получает в переменной
  `MES_UART_<ИМЯ>` (для порта `sensor` — `MES_UART_SENSOR`).
- `process` — команда, которую раннер запускает вместе с устройствами и чей stdout пишет в лог.
  В интеграционных сценариях это всегда `["bash", "ci/stand-edge.sh"]`: скрипт сам выбирает edge
  на хосте или внутри образа по переменной `EDGE=host|qemu`, поэтому **один и тот же сценарий
  идёт в обоих режимах**.
- `events` выполняются по порядку. `uart.send` подаёт данные, `stdout.expect` ждёт строку в выводе
  процесса (`timeout_ms`, по умолчанию 5000; `count` — сколько раз она должна встретиться в логе, по умолчанию 1: раннер
  ищет по всему логу, поэтому второй такой же кадр ждут с `count: 2`), `*.expect` сверяют регистры и линии.

Что не выразить на стороне `cli.py`, проверяет `ci/stand.py`: **каждый валидный** кадр LMash v1 из
`uart.send` должен дойти до брокера байт в байт и по порядку, а **невалидный** (не 54 байта,
`version != 1`, неизвестный `messageType`, испорченная рамка) не должен дойти. Ожидание считается из самого
сценария: байты всех `uart.send` порта склеиваются в поток, как их кладёт на провод `cli.py`, поток
разбирается эталонным приёмником К-1 (`emulator/framing.py`), и каждая нагрузка проверяется по смещениям протокола, независимо от кода edge на C++: две реализации
сверяют друг друга. Подписчик (пользователь `app`) встаёт на `<root>/#` до старта сценария, а после
него харнес ждёт доставки и ещё секунду проверяет, что лишнего ничего не пришло. Поэтому сценарию
не нужен отдельный блок «ожидания», и он не может разойтись с тем, что реально отправлено.
Негативные сценарии пишутся так же; `E2E-02` — пример.

Первым событием ждите `edge: reading frames from`, а не `edge: connected to`: edge печатает
`connected` раньше, чем открывает tty, и кадр, посланный в это окно, в QEMU может потеряться
(так один раз упал `stand.yml` на E2E-02 без изменений кода).

**Обрамление UART (К-1, с 1.0.0).** `uart.send` кладёт нагрузку в рамку `A5 5A | LEN | payload | CRC-16`
(`protocol/spec/uart-framing-v1.md`); с `"raw": true` байты уходят как есть — так сценарий подаёт обрывок
или мусор. Edge ищет рамку по маркеру и проверяет CRC: испорченный кусок стоит только себя
(`edge: uart: dropped BAD_CRC, resyncing` или `BAD_LENGTH`), следующие кадры доходят. Это проверяют
E2E-05 и ctest `uart_framing` (все векторы `protocol/vectors/uart/`, целиком, по байту и кусками по 7).
Образ до 1.0.0 ждал «голые» 54 байта: со сценариями 1.0.0 он не работает, и наоборот.

Минимальный пример (E2E-01):

```json
{
  "devices": {"uart": {"sensor": {}}},
  "process": ["bash", "ci/stand-edge.sh"],
  "events": [
    {"action": "stdout.expect", "text": "edge: reading frames from", "timeout_ms": 180000},
    {"action": "uart.send", "port": "sensor", "message": {"...": "поля из emulator/mocks/telemetry-v1.json"}},
    {"action": "stdout.expect", "text": "edge: published 54 bytes", "timeout_ms": 10000}
  ]
}
```

Таймаут первого `stdout.expect` большой (180 с), потому что тот же файл пойдёт и на загрузку образа в QEMU; на хосте edge подключается за доли секунды. Файлы лежат в `tests/e2e/<ID>-<имя>.json`; новый сценарий — это новый файл, правок workflow не нужно.

## Запуск и отчёт

| Что | Команда | Статус |
|---|---|---|
| Все сценарии | `make e2e` (нужны `mosquitto`, `mosquitto-clients`; на Mac через `make docker-check`) | **есть** |
| Один сценарий | `make e2e SCENARIO=tests/e2e/E2E-01-telemetry.json` | **есть** |
| Режим edge | `EDGE=host` (по умолчанию, секунды) и `EDGE=qemu` (образ в QEMU, `IMAGE_DIR=<каталог с bzImage и rootfs.ext4[.zst]>`): **есть** | |
| Весь стенд из артефактов CI | `make fullstand [RUN=<id>]` (см. [CI.md](CI.md), «Полный стенд») | **есть** |
| Всё локально на Mac | `make docker-check` (в ubuntu:24.04: `check` + `e2e` + `stand_acl` + `demo-check` + `bench`; `stand_acl` идёт внутри цели `e2e` без `SCENARIO`) | **есть** |

Код выхода: `0` — все сценарии прошли, `1` — хотя бы один упал. Сообщение об ошибке называет сценарий и
событие (`events[N] (action): ...`), как это уже делает `cli.py run`.

Отчёт — каталог `build/stand/`, в CI он выгружается артефактом:

```
build/stand/junit.xml            один <testcase> на сценарий
build/stand/<ID>/emu.log         вывод cli.py run, в конце — stdout edge (в режиме qemu — консоль гостя)
build/stand/<ID>/broker.log      лог mosquitto
build/stand/<ID>/expected.txt    что брокер должен увидеть: строки «топик QoS payload-hex»
build/stand/<ID>/received.txt    что принял подписчик, в том же виде
```

В полном локальном прогоне `make e2e` проверяются также права доступа. Стенд задаёт путь
иерархии через `TOPIC_ROOT`, а пару отправитель/адресат через `EDGE_SERIAL` и
`EDGE_DESTINATION` в `emulator/stand/stand.env`. Генератор записывает одни и те же точные
топики в ACL Mosquitto и в повторяемые строки `publish_topic` файла `edge.conf`.
При пустом списке edge отклоняет все исходящие кадры. Для старого файла настроек нужно
добавить разрешённые топики или заново сгенерировать его через `stand_edge_conf`.

Тест `ci/stand_acl.py` меняет назначение на стенде, перечитывает ACL брокера через SIGHUP
и запускает edge с обновлённым файлом. Проверяются чужая сеть, неверные ID в обоих
направлениях доступа, отзыв чтения у подключённого клиента и публикация в новой ветке.
Перенос в этом тесте задаётся инфраструктурной конфигурацией.

## Состав тестов и критерии прохождения

Тест **падает** по таймауту, по расхождению байт и по ненулевому коду процесса; «не пришло ничего»
считается отказом, а не пропуском.

| ID | Проверка | Предусловия | Действие | PASS | Уровень | Кто | Статус |
|---|---|---|---|---|---|---|---|
| E2E-01 | телеметрия дошла | брокер с TLS+ACL, edge запущен | `uart.send` пакета из `telemetry-v1.json` | edge печатает `published 54 bytes`; подписчик получил ровно 54 байта = `wireHex`, топик соответствует схеме | host, qemu | #22, #25 | **есть** (host и qemu) |
| E2E-02 | битый кадр отброшен | то же | `uart.send` кадра с `version = 2`, затем валидного | edge печатает `dropped frame: unsupported LMash version 2`; на брокер пришёл только валидный кадр | host, qemu | #22 | **есть** (host и qemu) |
| E2E-03 | команда дошла с QoS 1 | то же | `uart.send` кадра COMMAND (`commandType = RETURN`) из `tests/e2e/E2E-03-command-qos.json` | edge печатает `published 54 bytes`; подписчик получил ровно 54 байта = `wireHex` в топике команды с QoS 1 (сверка в `ci/stand.py`) | host, qemu | — | **есть** (host и qemu) |
| E2E-04 | неизвестный `messageType` отброшен | то же | `uart.send` кадра из `lmash-errors/unknown-message-type.json`, затем валидного | edge печатает `dropped frame: unknown messageType 2`; на брокер пришёл только валидный кадр | host, qemu | #33 | **есть** (host и qemu) |
| E2E-05 | обрывок кадра не сдвигает поток | то же | валидный кадр, 30 сырых байт (`raw`) обрывка рамки, валидный кадр (вектор `short-frame-in-middle`) | edge печатает `dropped BAD_CRC, resyncing`; на брокер пришли оба валидных кадра по порядку, приложение сохранило `seq=471` и `seq=472` | host, qemu | #33, #39 | **есть** (host и qemu) |
| E2E-06 | ответ устройства на CHECK_IN доходит до брокера | то же | `uart.send` кадра из `emulator/mocks/telemetry-check-in-response-v1.json` (бит 0x80 в `flags`) | edge печатает `published 54 bytes`; подписчик получил ровно 54 байта = `wireHex` мока | host, qemu | Р-08 | host: **есть** (`make e2e`, `make docker-check`); qemu: в `stand.yml` после push |
| BROKER-01 | ACL брокера | брокер стенда | чужой пользователь читает и пишет на `mes/smoke/#` | чужой не получает сообщений, посторонний publish не доставлен | `make stand` | #22 | есть (`emulator/stand/smoke.sh`) |
| STAND-01 | приложение приняло пакет | стенд из E2E-01/02 + Android-эмулятор с приложением | та же отправка; `ci/stand.py --android` | в logcat приложения есть подключение, подписка и `Телеметрия сохранена от бойца [userId], seq=N` для каждого валидного TELEMETRY-кадра и только для них | `stand.yml` | #26 | **есть** (проверка внутри каждого сценария) |

Приложение закрыто до подключения (enrollment), поэтому на стенде оно подключается само: debug-сборка читает
`provision.properties` рядом с `broker.properties` и проходит тот же код подключения; в release на его месте заглушка, которая файлов не читает.
Приложение приказ и ACK на стенде не проверяет: они покрыты юнит-тестами и `androidTest`
(`MainActivitySmokeTest` сам подключает командира и требует устройство без блокировки экрана). Путь
приказа и ACK на стороне edge проверяет `ci/stand_order.py` со скриптом-командиром (раздел «Приказ вниз и ACK»).

Остальные тесты — **предложение** по задачам-исполнителям; состав и ID уточняет тот, кто их делает,
критерии PASS пишутся в этой же таблице тем же образом:

| Задача | Исполнитель | Что покрыть |
|---|---|---|
| #32 | vladislavwrr | по тесту на каждый из четырёх интерфейсов (UART, CAN, I²C, GPIO); все поля кадра LMash v1 по `protocol/vectors/`; TELEMETRY и COMMAND |
| #33 | Koumiss2 | (кадр короче 54 байт и неизвестный `messageType` — E2E-05 и E2E-04); edge с неверным паролем не публикует и завершается с ошибкой; брокер недоступен при старте и вернулся (edge переподключается и публикует) |
| #30 | vladislavwrr | сценарии периферия → edge, включая ошибки и некорректные данные, в этом же формате |
| #29 | echo1nfin | сценарии приложения как получателя и источника команд: предусловие, действие, ожидаемый результат (формат таблицы выше) |

## Кадры для ручной приёмки

`ci/accept_inject.py` кладёт на брокер стенда одиночный запечатанный кадр телеметрии (36.72 °C, пульс 84, 120/80): валидный
(`good`), под чужим ключом (`wrong-key`), с перевёрнутым байтом тега (`bad-tag`) или без конверта (`plain`). Его проверяет
`ci/test_accept_inject_spec.py` (в `make test`; нужен python `cryptography`, без него модуль пропускается). Использование и
пункты чек-листа: `docs/acceptance/README.md`, «Как проходить на эмуляторах».

## Уровни запуска

Один сценарий проходит несколько уровней; чем выше, тем дороже. Подробности CI — в [CI.md](CI.md).

| Уровень | Где | Когда |
|---|---|---|
| L0 | Mac нативно | перед коммитом: `python3 -m unittest discover -s emulator/tests -p 'test_cli.py'`, `ci/guard.py` |
| L1 | Docker `ubuntu:24.04` | перед коммитом: `make docker-check` (`check` + `e2e` + `stand_acl` + `demo-check` + `bench`) |
| L2 | `ci.yml` | каждый push |
| L3 | `full.yml` | тег `full-N`: устройства ядра и MQTT-стенд |
| L4 | `image.yml` | образ Yocto в QEMU и все сценарии с `EDGE=qemu`; публикует образ артефактом `yocto-image` |
| L5 | `stand.yml` | весь стенд с Android-эмулятором, артефакты `stand-report` и `stand-bundle` |
| L6 | `make fullstand` | любая машина: тот же стенд из скачанного `stand-bundle`, без сборки |

L0–L1 дают быструю обратную связь, но финальным критерием остаются L4–L5: только там образ грузится
на KVM и видны расхождения amd64 и разницы Docker Desktop и Linux.

### Учебный термометр и debug-экран Android

`make bench` (Makefile:56-66, зависимости в `ci/requirements-bench.txt`; запускается на Linux и внутри `make docker-check`) прогоняет `ci/stand_position.py`, `emulator/stand/mesh_temperature.py --processes`, `ci/stand_direct_temperature.py`, `ci/stand_temperature.py` (с `--edge` и без), `ci/stand_order.py`, `ci/stand_config.py`, `ci/stand_restart.py`, `ci/stand_paths.py` и `ci/stand_direct.py`. `make bench` не запускает: векторы AEAD (на стороне edge их проверяет ctest `edge_bench_envelope` из `make check`, Android-тест `BenchEnvelopeTest` — в CI приложения, векторы из `protocol/vectors/envelope/`), ACL по иерархии (`ci/stand_acl.py` внутри `make e2e`; экспорт прав из приложения — вручную), зашифрованные отсчёты и Android-часть — вручную, как описано ниже.

В отдельном процессе термометр публикует синтетический отсчёт 21,5 °C в
`bench/temperature/sample`. При запущенном TLS-брокере стенда с актуальным ACL
установите `paho-mqtt>=2,<3` в виртуальное окружение и запустите
`python emulator/stand/temperature.py <edge.conf> <путь-к-файлу-SQLite>`.
Используйте edge.conf для хоста и тот же файл SQLite после перезапуска.

В debug-сборке откройте «Стенд термометра»: у него нет значка в лаунчере (иначе Run в Android Studio
открывал бы его вместо `MainActivity`), запустите командой
`adb shell am start -n com.example.mobile_embedded_system/.transport.TemperatureBenchActivity`. Экран ищет
`stand/broker.properties` и `stand/ca.crt` во внутреннем каталоге приложения,
а при отсутствии свойств использует внешний каталог приложения, куда их
копирует `ci/stand.py`. «Прочитать состояние»
показывает применённую версию. «Применить период» отправляет следующую версию
с интервалом 5–300 секунд. После тайм-аута прочитайте состояние повторно:
устройство могло применить запрос до обрыва связи. RETURN переводит виртуальный
прибор в состояние покоя. При повторном запросе прибор отвечает `already returned`
и сохраняет состояние. Брокер разрешает отправку запросов только учётной записи
приложения. Этот учебный обмен использует JSON и отдельные MQTT-топики.

Для автоматической проверки на хосте запустите `python3 ci/stand_temperature.py`
из окружения с `paho-mqtt` 2.x. Скрипту нужны Mosquitto, `mosquitto_sub`,
OpenSSL и свободный порт брокера стенда. Он сам запускает термометр и TLS-брокер.
С параметром `--edge build/rpi-app/edge` сценарий запускает нативный режим
`edge --bench-temperature <edge.conf> <файл-состояния>` и измеряет интервалы
публикации до и после изменения периода. В QEMU файл fw_cfg
`opt/mes/bench-temperature` выбирает этот режим для сервиса `edge`.
Ветка в образе существует, автоматической проверки нет.
После остановки и запуска брокера он проверяет восстановление публикации
отсчётов и ответов. После перезапуска термометра он проверяет сохранённый
период, номер версии и состояние `RETURN`. Моделируется отказ брокера.

До разрешённого `RETURN` тест отправляет запросы с неверным отправителем
и адресатом и проверяет, что состояние покоя не изменилось. Затем он повторяет
разрешённый запрос с тем же ID и ожидает `already returned`. Проверка выполняется
на виртуальном термометре.

При ошибке MQTT debug-экран закрывает прежний сеанс. После восстановления
интерфейса «Прочитать состояние» заново подключается к брокеру и сверяет
применённую версию. Если ошибка произошла при отправке изменения, сначала
прочитайте состояние прибора.

### Зашифрованные отсчёты учебного термометра

Установите `cryptography` в то же окружение, что и `paho-mqtt`, и создайте
отдельный случайный ключ для этого стенда. Из каталога репозитория запустите:

```bash
umask 077
openssl rand -out temperature.key 32
adb shell run-as com.example.mobile_embedded_system mkdir -p files/stand
adb shell -T 'run-as com.example.mobile_embedded_system sh -c "cat > files/stand/temperature.key"' < temperature.key
python3 emulator/stand/temperature.py path/to/edge.conf path/to/sensor.sqlite --sample-key temperature.key
```

Перезапустите экран «Стенд термометра» (`adb shell am force-stop com.example.mobile_embedded_system`, затем та же
команда `am start -n …/.transport.TemperatureBenchActivity`). При валидном ключе и принятом
отсчёте экран показывает температуру. Образец передаётся по
`bench/temperature/sample-encrypted` как 12 байт случайного nonce,
затем шифротекст AES-256-GCM и 16 байт тега. Имя топика аутентифицируется
как AAD. В этом режиме публикация в обычный `sample` отключена.
Запросы настроек и ответы по-прежнему используют JSON поверх MQTT/TLS.
Файл ключа предназначен для debug-стенда и хранится во внутреннем каталоге
приложения. Брокер должен использовать актуальные ACL из `lib.sh`.

### Отзыв доступа по иерархии Android

На экране иерархии выбранной сети нажмите «Экспорт прав для стенда» после
переноса пользователя. Файл содержит ID сети и пути пользователей. Назначение
для пары учётных записей edge/app задаёт администратор стенда. Например, после
подключения `emulator/stand/lib.sh`:

```bash
export STAND_HIERARCHY_FILE=/path/to/hierarchy.json
export STAND_DEVICE_USER=1002
TOPIC_ROOT=mesh-a/BN1/CO2/PL3/SQ1
stand_broker_conf "$generated" "$generated"
stand_edge_conf "$edge_conf" 127.0.0.1 "$generated/certs/ca.crt"
```

Здесь `generated` — каталог действующего локального брокера, `edge_conf` —
его клиентский файл настроек. Перечитайте ACL брокера через SIGHUP и
перезапустите edge с этим файлом. При переносе из назначенного поддерева
оба списка разрешений для пары становятся пустыми. Для новой ветки используйте
отдельное назначение и соответствующие ей учётные записи. Экспорт из приложения
сам по себе ещё не меняет права запущенного брокера.

### Контрольные векторы AEAD

`tests/crypto/bench-envelope.json` содержит общую фикстуру для AES-128-GCM,
AES-256-GCM и ChaCha20-Poly1305. Полезная нагрузка — текстовый отсчёт учебного
термометра. Фикстура использует открытые тестовые ключи и фиксированные IV.

Структура контейнера по порядку: флаг `01`, 8 байт `keyId` в little-endian,
1 байт длины IV, 12 байт IV, шифротекст и 16 байт тега. Алгоритм выбирается по
профилю ключа. Данные AAD пустые. `edge --bench-verify-aead tests/crypto/bench-envelope.json`
проверяет расшифровку и отклонение неверного ключа и изменённого тега
для всех трёх профилей. Тот же набор проверяет ctest `edge_envelope_vectors` на общем файле
`protocol/vectors/envelope/aead-v1.json`. Тест
`com.example.mobile_embedded_system.security.BenchEnvelopeTest` в CI приложения читает тот же
`aead-v1.json` из assets androidTest; аргумент instrumentation `benchVectors` не нужен.

### Приказ вниз и ACK (`ci/stand_order.py`, `make bench`)

edge с `serial=` в `edge.conf` подписывается на `<prefix>/command/to/<serial>/from/+` (QoS 1) для каждого префикса
`topic_root`. С ключом `key=<keyId>:<профиль>:<hex>` (профили `AES-128-GCM`, `AES-256-GCM`, `ChaCha20-Poly1305`,
ключ можно повторить до 8 раз) edge принимает только конверт: флаг `0x03`, AAD = первые 10 байт конверта + хвост
топика (`command/to/<serial>/from/<id>`), или флаг `0x01`. Принятый кадр (COMMAND для этого серийника) уходит в UART
рамкой К-1 и печатается `edge: command to uart 54 bytes`; отброшенный печатается `edge: dropped command: <причина>`,
причины: `bad key`, `bad tag`, `plaintext not allowed`, `bad frame`, `wrong destination serial`. Исходящие кадры edge с
ключом запечатывает первым ключом (флаг `0x03`, случайный IV); QoS 1 у COMMAND и у TELEMETRY с флагом ACK `0x40`.

Стенд: `lib.sh` пишет эти строки в `edge.conf` (`serial=` всегда, `key=` только если задана `STAND_EDGE_KEY`, поэтому
сценарии E2E-01..06 остаются с открытыми кадрами) и ACL: edge читает фильтры приказов, логин приложения их пишет.

`python3 ci/stand_order.py <edge>` играет командира (логин приложения, `paho-mqtt` и `cryptography`), а сценарий
`tests/orders/ORDER-01-ack.json` (вне `tests/e2e/`, `make e2e` его не берёт) играет устройство через `uart.expect`
(приказ дошёл до UART байт в байт) и `uart.send` (ответный ACK). Проверяется: пять приказов, которые edge обязан
отбросить (неизвестный keyId, чужой ключ, конверт, переадресованный на другой `from/<id>`, открытые 54 байта при
заданном ключе, кадр для другого destination) не доходят до UART и логируются по одной строке с причиной; ACK пришёл
запечатанным (флаг `0x03`, QoS 1), открывается под своим топиком, `ackedSequence` равен sequence приказа,
`ackResult` = 0, адресован командиру; ACL (ответ брокера MQTT 5 с кодом 135): приложение не пишет приказ чужому серийнику
и не пишет в telemetry, edge не пишет приказ самому себе. Чистые части скрипта покрывает `ci/test_stand_order_spec.py`,
генерацию `edge.conf` и ACL: `ci/test_stand_downlink_spec.py`. Приказы живут в QoS 1 с чистой сессией edge: приказ,
отправленный, пока edge не подключён, теряется; edge отбрасывает повторы приказов по паре (источник, sequence), помнит последние 256 (`edge: dropped command: duplicate`).

### Конфигурация устройства (`ci/stand_config.py`, `make bench`)

`python3 ci/stand_config.py <edge>` играет командира (логин приложения, `paho-mqtt`) против edge с файлом состояния
(`state=` в `edge.conf`, переменная `STAND_EDGE_STATE` для `lib.sh`) и брокера с ACL. Запрос — первый вектор
`protocol/vectors/config/config-v1.json`, retained, QoS 1, на `<root>/config/to/<устройство>/from/<клиент>`; ответ на
`.../config/to/<клиент>/from/<устройство>`. Проверяется: версия 4 применена и записана в файл; версия 2 — `VERSION_CONFLICT`,
период вне диапазона — `INVALID`, запрос от не-администратора — `DENIED` (ответ уходит этому «отправителю», поэтому
проверка по журналу edge), мусор остаётся без ответа; ACL (приложение не пишет запрос от чужого имени, edge не пишет в
запросный топик); Р-05 — запрос, оставленный retained при остановленном edge, применяется после его запуска; Р-15 (часть
про конфигурацию) — после перезапуска версия 5 на месте, версия 3 даёт `VERSION_CONFLICT` с версией 5. Чистые части скрипта:
`ci/test_stand_config_spec.py`; ctest: `config_msg`, `edge_config_vectors` (`edge --bench-config`). В образе QEMU этот скрипт
не запускается: сохранение состояния в госте проверяет `ci/stand_restart.py` с `EDGE=qemu` (раздел ниже; в CI против образа ещё не прогонялось).

### Перезапуск, два пути и прямой канал (`make bench`, `stand.yml`)

Три проверки стенда для возможностей edge 1.1.0 (`stand_restart.py` есть в двух вариантах: host и образ QEMU). Брокер и файлы берутся из `emulator/stand/stand.env` через `lib.sh`.
Каждый скрипт печатает `PASS` или бросает `RuntimeError`.

| Скрипт | Запуск | Строка PASS | Что проверяет |
|---|---|---|---|
| `ci/stand_restart.py` | `python3 ci/stand_restart.py <edge>` (`EDGE=host`) или `EDGE=qemu IMAGE_DIR=<каталог> python3 ci/stand_restart.py` | `PASS restart (host)` / `PASS restart (qemu)`: config version and sequence survived | версия конфигурации 2 и sequence 1, 2 → 3, 4 переживают перезапуск edge; в образе состояние лежит в `/etc/edge/state.json`, rootfs копируется на каждый прогон |
| `ci/stand_paths.py` | `python3 ci/stand_paths.py <edge>` | `PASS ip paths: wifi -> lte, config kept, no switch back` | два пути (`path=`) за ретрансляторами `ci/tcp_relay.py`: при остановке wifi edge переходит на lte ровно один раз (`path wifi down` не повторяется), конфигурация не теряется (запрос версии 1 даёт `VERSION_CONFLICT` при очищенном retained-запросе, версия 3 применяется), трафик идёт по нужному релею (счётчики байт), после возврата wifi edge на него не возвращается; при остановке lte edge сообщает `all paths down` и сам возвращается на wifi |
| `ci/stand_direct.py` | `python3 ci/stand_direct.py <edge>` | `PASS direct: start without the broker, telemetry and command, duplicates dropped, plaintext refused` | старт без брокера при `direct=`; телеметрия и команда по прямому каналу; повтор команды отбрасывается; открытые 54 байта отклоняются (`PLAINTEXT_FORBIDDEN`); кадр под чужим ключом (`bad tag`), с неизвестным keyId (`bad key`) и телеметрия вместо приказа (`bad frame`) отклоняются, UART молчит; повтор, запечатанный заново, тоже отбрасывается, дедуп общий для MQTT и прямого канала в обе стороны; после возврата брокера кадры снова идут по MQTT |

`make bench` запускает `stand_restart.py` (host), `stand_paths.py` и `stand_direct.py` (`Makefile:64-66`); `make docker-check`
вызывает `bench`. Вариант `EDGE=qemu` запускается в `stand.yml` (шаг «Order and restart against the image»).

Ограничения:
- `EDGE=qemu`: перед остановкой гостя пауза 8 с; это не обрыв питания.
- `path=` и `direct=` в образе QEMU не подключены (`edge.init` их не пишет); прямой канал и два пути проверены на edge хоста.
- Переключение путей в приложении не реализовано; `ci/stand_paths.py` проверяет только edge.

Новые ключи `edge.conf`:
- `path=<имя>:<хост>:<порт>`: до 4 путей к брокеру, в порядке файла. При наличии `path=` ключи `host=` и `port=` для соединения не используются.
  Путь считается мёртвым после 3 с без соединения (отсчёт от закрытия соединения; при тихой потере связи без обрыва сокета её замечает keepalive, 30 с); назад на более приоритетный путь edge не возвращается, пока работает текущий; когда упали все пути, он пробует их заново раз в 10 с.
- `direct=<адрес>:<порт>`: TCP-сервер прямого канала, до 4 клиентов; без `key=` не задаётся.
  Открытые 54 байта запрещены; кадры клиентам уходят конвертом флага `0x01` с пустым AAD (92 байта).

Переменные стенда и сборки:

| Переменная | Где | Смысл |
|---|---|---|
| `STAND_EDGE_PATHS` | `lib.sh` | слова `имя:хост:порт` через пробел, по одной строке `path=` на каждое |
| `STAND_EDGE_DIRECT` | `lib.sh` | `адрес:порт` для `direct=`; строка пишется всегда, без `STAND_EDGE_KEY` edge её отвергает |
| `STAND_EDGE_STATE` | `lib.sh` | файл состояния конфигурации (`state=`) |
| `QEMU_ROOTFS` | `yocto/run-qemu.sh` | только вместе с `IMAGE_DIR`: rootfs используется как есть, без распаковки и без `-snapshot`, поэтому состояние гостя переживает перезапуск |
| `MES_SEQUENCE_STATE` | `ci/demo.py` | файл sequence эмулятора (`emulator/sequence_store.py`); по умолчанию `build/demo/sequence.state` |

Новые строки журнала edge: `edge: broker not reachable: <ошибка>; direct channel only`, `edge: direct listening on <адрес>:<порт>`,
`edge: direct client connected`, `edge: direct client closed: <причина>`, `edge: direct sent 54 bytes`,
`edge: direct command to uart 54 bytes`, `edge: dropped direct command: <причина>`, `edge: dropped command: duplicate`,
`edge: path <имя> down`, `edge: switched to path <имя> (<хост>:<порт>)`, `edge: all paths down`.

### Векторы контрактов

Контракты #37 описаны в `protocol/spec/`, их примеры лежат в `protocol/vectors/`. Эмулятор,
edge и приложение читают один и тот же файл с диска и не вписывают ожидания руками. Столбец
«Кто подключает» — задача, которая переводит контракт в код на стороне edge, приложения или стенда.

| Контракт | Спецификация | Векторы | Кто читает (тест) | Кто подключает |
|---|---|---|---|---|
| К-1 обрамление UART | `protocol/spec/uart-framing-v1.md` | `protocol/vectors/uart/uart-framing-v1.json` | `emulator/tests/test_framing_spec.py` | #39 (cli.py, UartForwarder, edge) |
| К-2 конверт шифрования | `protocol/spec/envelope-v1.md` | `protocol/vectors/envelope/aead-v1.json` | `emulator/tests/test_envelope_spec.py`; ctest `edge_envelope_vectors`; `BenchEnvelopeTest` | #41 (шифрование на edge), #42 (приложение) |
| К-3 команда вниз, CHECK_IN | `protocol/spec/lmash-v1.md` | `protocol/vectors/command-check-in-v1.json`, `protocol/vectors/telemetry-check-in-response-v1.json` | `emulator/tests/test_lmash_v1_spec.py`; `lmash_edge` (`rpi-app/tests/test_lmash_edge.cpp`) | #38 (подписка edge), #42 (статусы по биту 0x80) |
| К-4 конфигурация | `protocol/spec/config-v1.md` | `protocol/vectors/config/config-v1.json` | `emulator/tests/test_config_spec.py`; ctest `edge_config_vectors`, `config_msg`; `ci/stand_config.py`; `ConfigExchangeTest` | #39 (приём на устройстве, сделан), #42 (сообщение config в приложении, сделан) |
| К-5 прямое подключение | `protocol/spec/direct-v1.md` | `protocol/vectors/direct/direct-v1.json` | `emulator/tests/test_framing_spec.py` | #40 (прямой канал на edge), #42 (рамка и конверт в приложении) |
| К-6 sequence | `protocol/spec/lmash-v1.md` | `protocol/vectors/sequence/sequence-v1.json` | `emulator/tests/test_lmash_contract_spec.py` | #39 (хранение на edge), #42 (приложение) |
| К-7 LMesh | `protocol/spec/lmesh-v1.md` | `protocol/vectors/lmesh/lmesh-v1.json` | `emulator/tests/test_lmesh_spec.py` | #40 (заголовок в mesh_temperature.py), #43 (UDP-радио в QEMU, W1) |
| К-8 два IP-пути | `protocol/spec/ip-paths-v1.md` | `protocol/vectors/ip-paths/ip-paths-v1.json` | `emulator/tests/test_ip_paths_spec.py` | #38 (edge), #43 (два ретранслятора стенда) |
| Классы ошибок LMash | `protocol/spec/lmash-v1.md` | `protocol/vectors/lmash-errors/*.json` (5 файлов) | `emulator/tests/test_lmash_contract_spec.py`; `lmash_edge`; `ProtocolVectorsTest`; тесты приёма `MqttTransportManagerTest`, `DirectConnectionManagerTest` | в #37: edge (G2), приложение (A1) |

Файлы векторов и их читатели (14 файлов в `protocol/vectors/`):

| Файл | Контракт | Кто читает |
|---|---|---|
| `command-check-in-v1.json` | К-3 | `test_lmash_v1_spec.py`; `lmash_edge`; `ProtocolVectorsTest` |
| `telemetry-check-in-response-v1.json` | К-3 | `test_lmash_v1_spec.py`; `lmash_edge`; `ProtocolVectorsTest` |
| `lmash-errors/unsupported-version.json` | классы LMash | `test_lmash_contract_spec.py`; `lmash_edge`; `ProtocolVectorsTest`; `MqttTransportManagerTest`, `DirectConnectionManagerTest` |
| `lmash-errors/unknown-message-type.json` | классы LMash | `test_lmash_contract_spec.py`; `lmash_edge`; `ProtocolVectorsTest` |
| `lmash-errors/unknown-message-type-high.json` | классы LMash | `test_lmash_contract_spec.py`; `lmash_edge`; `ProtocolVectorsTest` |
| `lmash-errors/bad-length-53.json` | классы LMash | `test_lmash_contract_spec.py`; `lmash_edge`; `ProtocolVectorsTest` |
| `lmash-errors/bad-length-55.json` | классы LMash | `test_lmash_contract_spec.py`; `lmash_edge`; `ProtocolVectorsTest` |
| `envelope/aead-v1.json` | К-2 | `test_envelope_spec.py`; `edge_envelope_vectors`; `BenchEnvelopeTest` |
| `uart/uart-framing-v1.json` | К-1 | `test_framing_spec.py` |
| `direct/direct-v1.json` | К-5 | `test_framing_spec.py` |
| `sequence/sequence-v1.json` | К-6 | `test_lmash_contract_spec.py` |
| `lmesh/lmesh-v1.json` | К-7 | `test_lmesh_spec.py` |
| `config/config-v1.json` | К-4 | `test_config_spec.py` |
| `ip-paths/ip-paths-v1.json` | К-8 | `test_ip_paths_spec.py` |

- `tests/crypto/bench-envelope.json` остаётся фикстурой `edge_bench_envelope`, общий файл — `protocol/vectors/envelope/aead-v1.json`.
- `rpi-app/bench_envelope.cpp` — проверочная функция, не боевой кодек; шифрование на пути кадра — #41.
- edge различает UNSUPPORTED_CRYPTO, UNKNOWN_KEY и “не расшифровалось”; DECRYPTION_FAILED и AUTHENTICATION_FAILED — только приложение.

### Синтетическая траектория GNSS и IMU

`python3 ci/stand_position.py build/rpi-app/edge` воспроизводит
`tests/position/bench-trajectory.txt` через режим edge
`--bench-replay-position`. В каждой строке задаются время, продольное
ускорение, угловая скорость и предложение NMEA RMC или `-`.
Сценарий проверяет координаты и курс, переход с GNSS на оценку по IMU,
потерю качества после трёх секунд без фикса и возврат к GNSS.
Реплей печатает результаты локально и использует только файл фикстуры.

### Прямой TCP учебного термометра

Режим `edge --bench-direct-temperature <порт> <файл-состояния>` принимает
соединения только на loopback. У каждого JSON-сообщения есть двухбайтовая
длина в сетевом порядке байтов и до 1024 байт тела.
`python3 ci/stand_direct_temperature.py build/rpi-app/edge` передаёт части
запроса по отдельности и два запроса подряд одним блоком. Затем он открывает
тот же файл состояния в MQTT-режиме и проверяет повтор `RETURN` с тем же ID.
Оба режима требуют исключительного владения файлом состояния.
Тот же формат проверяет Android instrumentation-тест
`com.example.mobile_embedded_system.transport.BenchDirectTemperatureTest`.
Для него перенаправьте через `adb reverse` только порт запущенного
loopback-стенда и передайте его в аргументе `benchDirectPort`.

Для проверки общей базы на экране «Карта» debug-сборки задайте
`direct_telemetry_port` в стендовом `broker.properties`. Нажатие на статус
связи открывает выбор «Direct Wi-Fi (стенд)» и «MQTT (стенд)».
Direct-режим на этом экране принимает с loopback только 54-байтовые
кадры LMash с двухбайтовой длиной. Подайте кадр через Direct Wi-Fi,
переключитесь на TLS MQTT и подайте тот же кадр с неизменными серийным
номером и sequence. В `telemetry_records` должна остаться одна строка.
Для автоматического прогона на выделенном AVD задайте `ANDROID_SERIAL`
и запустите `python3 ci/stand_direct_ui.py --android <apk> --out <новый-каталог>`.
Сценарий сбрасывает данные тестового приложения, проверяет строки Room
до и после переключения и сохраняет снимки экранов и logcat.

### Модель LoRa для трёх виртуальных узлов

`python3 emulator/stand/mesh_temperature.py --processes` запускает A, B и C
в отдельных процессах Python. Координатор пересылает события по локальным
каналам IPC согласно топологии A–B и B–C. Каждый процесс хранит собственное
состояние узла. После обмена `HELLO` отсчёт с TTL 2 доходит до C, а `ACK`
подтверждает приём на каждом участке. Повтор подтверждается на B и отбрасывается. Другой отсчёт с TTL 1
достигает B и исчерпывает TTL перед пересылкой. На C в истории одна запись.
Сценарий сверяет журнал с ожидаемым порядком событий и выводит три PID и
историю C. Без `--processes` тот же сценарий выполняется в одном процессе.
Оба режима моделируют обмен на уровне кадров. Радиоканал, радиомодем и QEMU
в этом сценарии не используются.
