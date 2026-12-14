# Команды по пунктам приёмки Р-01…Р-17

Файл дополняет `docs/acceptance/README.md`: там предусловия, действия, ожидаемое на экране и способ фиксации, здесь —
команды, которые этим действиям нужны. Подготовка брокера и файлов стенда — `docs/EMULATOR_ENROLL.md`, раздел 1; APK — там же, «Какой APK ставить».

Переменные (значения из `docs/EMULATOR_ENROLL.md` и `emulator/stand/stand.env`; пароли в файлы не выписываются):

```bash
cd /path/to/repo                                   # корень рабочей копии
W=/tmp/mes-enroll                                  # каталог брокера эмуляторов (EMULATOR_ENROLL.md, шаг 1)
PROV=$W/provision.properties
CA=$W/certs/ca.crt
A=emulator-5554                                    # командир
B=emulator-5556                                    # боец
PKG=com.example.mobile_embedded_system             # applicationId, app/build.gradle.kts
```

## Инъекция кадров: Р-03, Р-06, Р-07, Р-08, Р-09

`ci/accept_inject.py` по умолчанию публикует кадр на брокер без логина (брокер из `EMULATOR_ENROLL.md`, без ACL). На брокер с ACL
(`make demo`, `make fullstand`) нужны `--mqtt-user` и `--mqtt-password` логина edge и серийный номер кадра по умолчанию. Флаги:

- `--mqtt-user`, `--mqtt-password` — логин брокера с ACL, только вместе (на стенде демо их подставляет команда `i`);
- `--user` — userId в кадре (по умолчанию 1002);
- `--device-serial` — серийный номер в кадре (по умолчанию 430572065 — `EDGE_SERIAL` стенда; для бойца — 99881101);
- `--sequence` — по умолчанию секунды с 2026-01-01. Два вызова в одну секунду дают одинаковый sequence, и второй кадр
  приложение отбросит как дубль. Задавайте номер явно и берите каждый раз больше предыдущего.

Строка результата: `<вид>: <N> bytes to mesh-a/7F10/21A0/telemetry/to/<...>/from/<...>, sequence <S>, user <U>`.

### Р-06, Р-07: известные значения

```bash
python3 ci/accept_inject.py good --provision $PROV --ca $CA --device-serial 99881101 --user 1002 --sequence 1001
```

Значения кадра (E2E-01): температура 36.72 °C, пульс 84, давление 120/80, широта 55.75391, долгота 37.62081,
курс 180.50°, качество позиции 3. Повтор — та же команда с новым `--sequence`.

### Р-03: переназначение

```bash
# до переназначения: кадр бойца 1002
python3 ci/accept_inject.py good --provision $PROV --ca $CA --device-serial 99881101 --user 1002 --sequence 1101
# после переназначения на 1003: новый кадр с новым sequence
python3 ci/accept_inject.py good --provision $PROV --ca $CA --device-serial 99881101 --user 1003 --sequence 1102
# контроль несогласованности: старый userId после переназначения отбрасывается (MISMATCH)
python3 ci/accept_inject.py good --provision $PROV --ca $CA --device-serial 99881101 --user 1002 --sequence 1103
```

### Р-09: неверный ключ и повреждённый тег

```bash
python3 ci/accept_inject.py wrong-key --provision $PROV --ca $CA --device-serial 99881101 --user 1002 --sequence 1201
python3 ci/accept_inject.py bad-tag   --provision $PROV --ca $CA --device-serial 99881101 --user 1002 --sequence 1202
```

Перед ними должен быть принят кадр `good` (показатели, которые не должны измениться).

### Р-08: ответ устройства на CHECK_IN

```bash
python3 ci/accept_inject.py check-in-response --provision $PROV --ca $CA --device-serial 99881101 --user 1002 --sequence 1301
```

Ожидается строка `check-in-response: <N> bytes to mesh-a/7F10/21A0/telemetry/to/<...>/from/<...>, sequence 1301, user 1002`.
`--device-serial` обязателен: без него кадр уйдёт с серийным номером из E2E-01, а не бойца.

## Р-05: конфигурация при выключенном устройстве

Автоматический аналог (брокер поднимает сам скрипт, приложение не нужно):

```bash
python3 ci/stand_config.py build/rpi-app/edge
```

Ручной вариант (блок C; брокер из `EMULATOR_ENROLL.md` запущен, edge остановлен):

```bash
. emulator/stand/lib.sh
stand_edge_conf $W/edge.conf 127.0.0.1 $W/certs/ca.crt
build/rpi-app/edge --uart <pty-устройство> --config $W/edge.conf
```

`<pty-устройство>` вручную не описано: `ci/stand_config.py` создаёт pty сам (`pty.openpty()`). Бинарник `build/rpi-app/edge`
собирается `make build`.

## Р-10: прямой канал без брокера

`stand_edge_conf` (`emulator/stand/lib.sh`) пишет в `edge.conf`: `host`, `port`, `user`, `password`, `cafile`,
`topic_root`, `client_id`, `publish_topic=` (по одной строке на топик), `serial=`, `admin=` (только если топики заданы),
`direct=` (пишется при `STAND_EDGE_DIRECT`; edge примет такой конфиг только с `serial=` и `key=`), `key=` (из `STAND_EDGE_KEY`). `state=` пишется только при `STAND_EDGE_STATE`,
`path=` — по одной строке на каждое слово `STAND_EDGE_PATHS` (формат `имя:хост:порт`).

Порядок ручного шага (edge собирается и запускается в контейнере `mes-dev`, поэтому работает на Mac; запуск на хосте
через `<pty-устройство>` на Mac не работает: edge там не собирается):

1. Скопировать `provision.properties` регистрации в репозиторий (контейнер видит только репозиторий):
   ```bash
   mkdir -p build/accept-direct && cp /tmp/mes-enroll/provision.properties build/accept-direct/provision.properties
   ```
2. Остановить брокер стенда: `kill %1` (в том же shell, где он запущен).
3. Запустить:
   ```bash
   make docker-accept-direct PROVISION=build/accept-direct/provision.properties
   ```
   Цель `make` собирает edge в контейнере (`make build BUILD_DIR=build/docker`), `ci/accept_direct.py` пишет `build/accept-direct/edge.conf` без
   брокера (адрес брокера, которого нет: закрытый порт; `direct=0.0.0.0:9100`; ключ из `provision.properties`, keyId и
   профиль оттуда же, по умолчанию keyId 1 и AES-256-GCM) и публикует порт 9100 на хост. Пока скрипт работает, он
   каждые 3 с пишет кадр телеметрии в UART edge. Остановка: Ctrl-C (edge останавливается).
   Номер sequence хранится в `build/accept-direct/sequence`: повторный запуск не повторяет номера кадров, и приложение
   не отбрасывает их как дубликаты.
   **Привязка устройства.** Кадры идут от устройства с серийным номером `430572065` (`EDGE_SERIAL` стенда) и с `userId` 1002;
   edge публикует только под своим серийным номером, его не подменить. Приложение бойца (политика привязки STRICT) молча
   отбрасывает кадр от незарегистрированного устройства: на экран он не попадёт, растёт счётчик ошибок привязки. Поэтому на
   приложении бойца сначала «Устройства» → «ЗАРЕГИСТРИРОВАТЬ» с серийным номером `430572065` за `userId` 1002. Приложение
   командира, поднятое со стендового `provision.properties` (`binding=lenient`), кадр принимает без регистрации; серийный
   номер при этом не должен быть закреплён за другим бойцом. Остаётся ли `lenient` при повторном запуске приложения — не проверено.
   **Команда.** Приказ по прямому каналу уходит только от того, у кого адресат зарегистрирован: без «ЗАРЕГИСТРИРОВАТЬ»
   `430572065` за `userId` 1002 приложение не отправит приказ вовсе (`TelemetryViewModel.transmit` возвращает `false`, без
   сообщения). Поэтому команду отдаёт приложение, где эта регистрация сделана (командир: «Устройства» → «ЗАРЕГИСТРИРОВАТЬ»,
   затем приказ узлу 1002: «Состав» → долгое нажатие на строку бойца → «УДЕРЖАНИЕ ПОЗИЦИИ» → PIN).
   **Регистрация на командире.** Выпущенный по коду боец 1002 уже владеет устройством 99881101, и «ЗАРЕГИСТРИРОВАТЬ» `430572065`
   отказывает: «У бойца … уже есть устройство № 99881101. Одно основное устройство на бойца: сначала переназначьте то
   устройство другому бойцу.» Сначала «Устройства» → долгое нажатие на 99881101 → «БОЕЦ [1000]» → удерживать кнопку
   «УДЕРЖИВАЙТЕ ДЛЯ ПЕРЕНАЗНАЧЕНИЯ» (тост «Устройство № 99881101 переназначено»), затем «ЗАРЕГИСТРИРОВАТЬ» `430572065` за 1002.
4. В приложении: бейдж «СВЯЗЬ» → «Прямое Wi-Fi (устройство)» → адрес `10.0.2.2:9100` → «Подключить».
5. В выводе скрипта и журнале edge ожидается: `edge: broker not reachable: …; direct channel only`,
   `edge: direct listening on 0.0.0.0:9100`, `edge: direct client connected`, `edge: direct sent 54 bytes`; строки
   `телеметрия в UART: sequence N` по одной на каждый интервал. Приказ, пришедший по прямому каналу, печатается как
   `приказ дошёл до UART: <hex>` (54 байта), в журнале — `edge: direct command to uart 54 bytes`; повтор команды —
   `edge: dropped direct command: duplicate`. Строка `edge: publish failed: MQTT client is not open` на каждый кадр
   при этом нормальна: брокера нет, кадр уходит только прямому клиенту (проверено прогоном скрипта в контейнере).
6. Что показывает экран приложения (прогон на эмуляторе 2026-12-14, приложение `1f1248e`): бейдж «СВЯЗЬ: ПРЯМОЕ WI-FI»; в «Составе»
   у `[1002]` 84 уд/мин, 36.72 °C, «0 с назад», серийный № 430572065; приказ в «ЖУРНАЛЕ ПРИКАЗОВ» — «ОТПРАВЛЕНО» (подтверждения
   от бойца по прямому каналу нет). В журнале edge `edge: direct command to uart 54 bytes`. В логе приложения
   `Прямая телеметрия сохранена от бойца [1002]`, `Команда успешно передана напрямую в сокет Edge`.
   До `1f1248e` приложение клало в адресата кадра номер бойца, и edge отвечал `edge: dropped direct command: wrong destination serial`.

Автоматическая проверка того же без ручного шага (старт без брокера, телеметрия прямому клиенту, команда, дубликаты,
отказ открытого текста, возврат брокера; экранов приложения не касается):

```bash
python3 ci/stand_direct.py build/rpi-app/edge
```

Вернуть брокер: `mosquitto -c $W/mosquitto.conf &` (`EMULATOR_ENROLL.md`, шаг 1). Переподключение приложения после возврата
брокера не описано: проверяйте бейдж «СВЯЗЬ».

## Р-11: переключение путей (автоматически)

```bash
make build
pip install -r ci/requirements-bench.txt
python3 ci/stand_paths.py build/rpi-app/edge
```

Ожидается последняя строка: `PASS ip paths: wifi -> lte, config kept, no switch back`. В журнале edge по ходу теста:
`edge: path wifi down`, `edge: switched to path lte (127.0.0.1:<порт>)`.

Зависимости, которые проверены по коду: `mosquitto` (брокер; `ci/stand.py` ищет его через `find_tool`), `mosquitto_sub`
(`ci/stand.py`, строка 238), `openssl` (`emulator/stand/lib.sh` генерирует сертификаты), `bash`,
`python3` с `paho-mqtt>=2,<3` (`ci/requirements-bench.txt`), `mosquitto_pub` (`ci/stand_paths.py`), `cryptography` (`pip install cryptography`: его импортирует `emulator/envelope_v1.py`),
собранный `build/rpi-app/edge`. На Mac весь пункт идёт внутри `make docker-check`.

## Р-12: перезапуск приложения

```bash
adb -s $A shell am force-stop $PKG
adb -s $A shell am start -n $PKG/.MainActivity
```

`am force-stop` останавливает процесс и данные не трогает. `pm clear` для Р-12 не нужен и данные стирает.

## Р-14: брокер с ACL и клиент сети B

Брокер с ACL. Сначала остановите брокер из `EMULATOR_ENROLL.md`: оба слушают `127.0.0.1:8883`.

```bash
mkdir -p /tmp/mes-acl && . emulator/stand/lib.sh && W=/tmp/mes-acl
export STAND_BIND=127.0.0.1
stand_generate $W $W
stand_app_conf $W/broker.properties 10.0.2.2
STAND_APP_ROLE=commander stand_provision_conf $W/provision.properties 10.0.2.2
mosquitto -c $W/mosquitto.conf &          # на Mac: /opt/homebrew/sbin/mosquitto
```

Установка и вход командира и бойца — `EMULATOR_ENROLL.md`, шаги 2–5, с `W=/tmp/mes-acl` (после `pm clear`).

Шаг 1. Клиент сети B (логин `STRANGER_USER`) за 10 секунд не получает ни одного сообщения:

```bash
mosquitto_sub -h 127.0.0.1 -p "$BROKER_PORT" --cafile $W/certs/ca.crt -u "$STRANGER_USER" -P "$STRANGER_PASS" -t "$TOPIC_ROOT/#" -v -W 10
```

Шаг 2. Легитимный кадр под логином edge. Подписчик приложения (`APP_USER`) должен его получить. Кадр — 54 байта
E2E-01 (`tests/e2e/E2E-01-telemetry.json`, `wireHex`):

```bash
python3 -c "import binascii,sys; sys.stdout.buffer.write(binascii.unhexlify(sys.argv[1]))" \
  0100000504d701000080abe0662102aa1900000000e9030000000000000412837a00000000580e54007850335f3b21ee7a6c16824603 > $W/frame.bin
mosquitto_sub -h 127.0.0.1 -p "$BROKER_PORT" --cafile $W/certs/ca.crt -u "$APP_USER" -P "$APP_PASS" \
  -t "$TOPIC_ROOT/telemetry/to/$EDGE_DESTINATION/from/$EDGE_SERIAL" -C 1 -W 10 &
mosquitto_pub -h 127.0.0.1 -p "$BROKER_PORT" --cafile $W/certs/ca.crt -u "$EDGE_USER" -P "$EDGE_PASS" \
  -t "$TOPIC_ROOT/telemetry/to/$EDGE_DESTINATION/from/$EDGE_SERIAL" -f $W/frame.bin
wait
```

Приложение стенда принимает открытый кадр (без конверта) и при настроенном ключе: стенд работает в режиме `binding=lenient`,
как записано в `docs/SECURITY.md` (раздел про edge). Это поведение стенда, а не строгой сети (приёмка rc2, О-8). Проверяемый
результат шага 2 — строка у подписчика `APP_USER`.

Шаг 3. Команда от клиента сети B:

```bash
mosquitto_pub -h 127.0.0.1 -p "$BROKER_PORT" --cafile $W/certs/ca.crt -u "$STRANGER_USER" -P "$STRANGER_PASS" \
  -t "$TOPIC_ROOT/command/to/$EDGE_SERIAL/from/$EDGE_DESTINATION" -m test
```

## Р-15: перезапуск устройства (автоматически)

```bash
EDGE=qemu IMAGE_DIR=<каталог с bzImage и rootfs.ext4.zst> python3 ci/stand_restart.py
```

Ожидается последняя строка: `PASS restart (qemu): config version and sequence survived`. Нужны `qemu-system-x86_64`,
`zstd`, `mosquitto`, `pip install -r ci/requirements-bench.txt`. Журнал каждой загрузки — `build/stand-restart/boot<N>.log`
(каталог стирается при каждом запуске скрипта; класс `QemuEdge`).

## Р-16: предыдущий Release

Порядок повторяет откат в `.github/workflows/release.yml` (задание `rollback`): ассеты предыдущего тега в `build/rollback`,
сценарии с `ANDROID=skip` и `CI=true` из скриптов этого тега.

```bash
# делать в отдельной копии (git worktree add <каталог> v1.1.0-rc1), а не в рабочей копии с незакоммиченными правками
git checkout v1.1.0-rc1 && git submodule update --init --recursive
mkdir -p build/rollback && gh release download v1.1.0-rc1 -D build/rollback
BUNDLE=build/rollback ANDROID=skip CI=true bash ci/fullstand.sh
git checkout <тег кандидата> && git submodule update --init --recursive   # вернуть рабочую копию
```

Ожидание: сценарий телеметрии `E2E-01-telemetry` проходит (`build/stand/junit.xml`, `build/stand/E2E-01-telemetry/`).
Совместимость предыдущего Release с кандидатом — решение владельца; в документах она не описана.

## Р-17

Команды — `docs/REVIEWER.md`, раздел 5 (`DEMO_EDGE=qemu make demo` при запущенном Android-эмуляторе).

В приглашении `demo>` введите `i`: демо печатает строку `python3 ci/accept_inject.py good --user 1002 --provision ... --ca ...
--mqtt-user ... --mqtt-password ...` с путями этого запуска (каталог `mes-demo-*` временный). Выполните её в другом окне терминала
из корня репозитория; `--device-serial` не задавайте (брокер с ACL пропускает только `EDGE_SERIAL`, он же серийный номер по умолчанию).
Новый кадр — та же строка с другим `--sequence`. Нужен запущенный Android-эмулятор, иначе `i` напишет, что файлов приложения нет.
