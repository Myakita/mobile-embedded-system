# Требования: где реализованы и чем проверены

Требования — пользовательские истории US-01…US-27 из [User stories и MVP.md](User%20stories%20и%20MVP.md)
(приоритет M — обязательно, S — желательно, C — если успеем, W — не в этом выпуске). Здесь для каждой
истории указано, в каком файле она реализована и какой тест или сценарий её проверяет.

Статусы:

- **есть** — реализовано, путь работает от интерфейса до проверки;
- **частично** — часть истории работает, чего не хватает — в последнем столбце;
- **нет** — в коде не найдено.

Пути сокращены: `app/` = `mobile_app/app/src/main/java/com/example/mobile_embedded_system/`,
`app-test/` = `mobile_app/app/src/test/java/com/example/mobile_embedded_system/`.
Таблица составлена по коду на коммите, на который указывает `mobile_app` в корне; приёмку вручную
(Р-01…Р-17) она не заменяет, статус приёмки — в [acceptance/README.md](acceptance/README.md).

## Приложение и настройка

| US | Кратко | Статус | Где реализовано | Чем проверено | Примечание |
|---|---|---|---|---|---|
| US-01 | создать и выбрать мультисеть | есть | `app/ui/HierarchyFragment.java`, `app/ui/TelemetryViewModel.java` | вручную (Р-13 создаёт сеть) | автоматической проверки нет |
| US-02 | зарегистрировать пользователя и устройство, связать | есть | `app/enroll/EnrollmentManager.java`, `app/enroll/RepositoryDeviceRegistrar.java` | `app-test/enroll/EnrollmentManagerTest.java`, `app-test/data/DeviceBindingValidationTest.java` | |
| US-03 | изменить иерархию и разрешённые направления | частично | `app/domain/UnitHierarchyManager.java` | `app-test/domain/UnitHierarchyManagerTest.java` | правила обмена на брокере: ACL стенда (`emulator/stand/lib.sh`, `ci/stand_acl.py`); в самом приложении их нет |
| US-04 | настроить устройство; сохранение в приложении ≠ применение на устройстве | частично | `app/ui/DeviceConfigFragment.java`, `app/domain/network/ConfigExchange.java` | `app-test/data/DeviceConfigConfirmationTest.java`, `app-test/domain/network/ConfigExchangeTest.java` | подтверждение применения на устройстве (AC-03) не доведено |
| US-14 | настройки переживают перезапуск | есть | `app/data/local/DeviceConfigEntity.java`, `app/data/TelemetryRepository.java` | `app-test/data/local/Migration10To11Test.java`, `app-test/data/model/DeviceConfigModelTest.java` | |

## Телеметрия, карта, команды

| US | Кратко | Статус | Где реализовано | Чем проверено | Примечание |
|---|---|---|---|---|---|
| US-05 | устройство само собирает и передаёт показатели и положение | частично | `app/data/model/LMashPayload.java`, `rpi-app/bench_position.cpp`, `rpi-app/bench_temperature.cpp` | `ci/stand_position.py`, `ci/stand_temperature.py` (стенд, не юнит-тесты) | положение из NMEA только в режиме bench; слияния с IMU в коде нет |
| US-06 | список и карточка участника | есть | `app/ui/UsersFragment.java`, `app/ui/UsersAdapter.java` | нет | автоматической проверки нет |
| US-07 | положение, направление и качество позиции на карте | есть | `app/ui/MapFragment.java`, `app/domain/PositionStatusEvaluator.java` | `app-test/domain/PositionStatusEvaluatorTest.java` | |
| US-08 | отправить команду и видеть статус передачи | есть | `app/domain/TacticalCommand.java`, `app/ui/TelemetryViewModel.java` | `app-test/domain/TacticalCommandTest.java`, `app-test/domain/orders/OutgoingOrdersTest.java`, `ci/stand_order.py` | подтверждение доставки до устройства — флаг ACK 0x40 |
| US-15 | история телеметрии за период | частично | `app/data/local/TelemetryDao.java` | нет | история показывается только треком на карте; экрана с выбором периода нет |
| US-16 | сохранить регион карты для работы без Интернета | частично | статические тайлы в `assets/tiles` | нет | менеджера офлайн-регионов нет, только один заранее положенный набор |
| US-17 | диагностика каналов и пакетов | есть | `app/ui/DiagnosticsFragment.java`, `app/data/model/PacketDiagnosticsModel.java` | `app-test/data/model/PacketDiagnosticsModelTest.java` | |
| US-18 | поиск и фильтр участников | есть | `app/ui/UsersFragment.java` (`applyFilterAndSearch`) | нет | |
| US-19 | уведомление о потере и восстановлении связи | нет | — | — | уведомления есть только по приказам (`OrderNotifier`) |

## Каналы, дубликаты, шифрование, доступ

| US | Кратко | Статус | Где реализовано | Чем проверено | Примечание |
|---|---|---|---|---|---|
| US-09 | данные не пропадают при смене канала | частично | `app/transport/MqttTransportManager.java`, `rpi-app/mqtt.cpp` | `app-test/transport/MqttTransportManagerTest.java`, `app-test/transport/ConnectRetryTest.java` | автопереподключение MQTT и повтор первого подключения есть; переключение путей к брокеру есть в edge (`path=`, `rpi-app/ip_paths.cpp`, `rpi-app/broker_link.cpp`; проверка `ci/stand_paths.py`), приложение переключения Wi-Fi/LTE не делает. `emulator/ip_paths.py` — модель по спецификации, edge использует C++-перенос; `emulator/lmesh_v1.py` — только модель по спецификации, в edge, приложение и стенд не подключена |
| US-10 | каждый логический пакет один раз | есть | `app/data/local/TelemetryEntity.java` (ключ сеть+серийный+номер), оба транспорта | `app-test/data/local/TelemetryDedupKeyTest.java`, `ci/stand_direct_ui.py` | проверка «один кадр по двум путям» — только на стенде с эмулятором Android |
| US-11 | прямое подключение к устройству | частично | `app/transport/DirectConnectionManager.java` | `app-test/transport/DirectConnectionManagerTest.java`, `ci/stand_direct_ui.py` | на стороне edge — сервер прямого канала по ключу `direct=` (`rpi-app/direct_server.cpp`; проверка `ci/stand_direct.py`); связка приложения с edge по прямому каналу не автоматизирована (ручной Р-10) |
| US-12 | независимо настроить шифрование устройства и приложения | есть | `rpi-app/envelope.cpp`, `app/security/KeyStoreManager.java`, `app/security/CryptoAlgorithm.java` | `app-test/security/CryptoAlgorithmTest.java`, `rpi-app/tests/test_envelope.cpp`, `rpi-app/tests/test_link.cpp` | в истории указан AES-128-GCM, стенд использует AES-256-GCM (`ci/stand_order.py`) |
| US-13 | получать только разрешённые данные | есть | `app/data/TelemetryRepository.java` (привязка устройства), `app/transport/DirectConnectionManager.java` | `app-test/data/DeviceBindingValidationTest.java`, `ci/stand_acl.py` | ACL брокера по иерархии генерируется только для стенда (`emulator/stand/lib.sh`) |
| US-20 | прямое подключение через LTE/IP | нет | — | — | приоритет W; в приложении, edge и стенде не найдено |
| US-21 | выбор из нескольких алгоритмов шифрования | частично | `app/security/CryptoAlgorithm.java`, `emulator/envelope_v1.py` | `app-test/security/CryptoAlgorithmTest.java` | три профиля реализованы, выбора профиля в интерфейсе нет |
| US-22 | команды HOLD и RETURN | частично | `app/domain/TacticalCommand.java`, `app/ui/TelemetryViewModel.java` | `app-test/domain/TacticalCommandTest.java`, `app-test/transport/MqttTransportManagerCommandTest.java` | приоритет W; приложение отправляет, доставка до устройства на стороне edge не проверена |

## Сборка и проверка (инфраструктурные истории)

| US | Кратко | Статус | Где реализовано | Чем проверено |
|---|---|---|---|---|
| US-23 | автосборка и проверка изменений | есть | `.github/workflows/ci.yml`, `ci/guard.py`, `Makefile` | сам `ci.yml` на каждый push |
| US-24 | Linux-образ через Yocto | есть | `yocto/`, `.github/workflows/image.yml` | `image.yml`: сборка, загрузка в QEMU, сценарии внутри образа |
| US-25 | автопроверка эмулятора, сети и приложения | есть | `ci/stand.py`, `tests/e2e/`, `.github/workflows/stand.yml` | `stand.yml`, `make e2e`, `make docker-check` |
| US-26 | ручные сценарии по единому плану | частично | [acceptance/README.md](acceptance/README.md) (Р-01…Р-17) | журнал в `docs/acceptance/` | независимая приёмка выполняется отдельно, журналы — в `docs/acceptance/` |
| US-27 | проверенные сборки и развёртывание на стенде | есть | `.github/workflows/release.yml`, `ci/fullstand.sh`, `ci/demo.py` | `release.yml` (gate, prerelease, rollback); откат для тега без дефиса идёт на последний не-prerelease; в CI этот выбор ещё не проходил |

## Что проверено автоматически, а что нет

- Юнит-тесты приложения (`testDebugUnitTest`) запускаются в CI приложения (репозиторий `mobile_app`)
  и в корневом `ci.yml` на закреплённой версии приложения; локальный `make check` их не запускает.
- Сквозные сценарии `tests/e2e/E2E-01…06` (E2E-06: ответ устройства на CHECK_IN с битом 0x80) проверяют путь UART → edge → брокер на хосте; E2E-01…05 прогоняются и внутри образа в QEMU (`stand.yml`), E2E-06 против образа ещё не прогонялся.
- Приложение на реальном телефоне и карта на реальной местности автоматически не проверяются, это ручная
  приёмка.
- Вне автоматических проверок: отправка HOLD/RETURN до устройства на стороне edge, действующий режим
  привязки (LENIENT/STRICT) в рабочей конфигурации, боевая конфигурация ACL вне стенда.
