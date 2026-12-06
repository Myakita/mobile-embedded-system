# Сторонние компоненты

Учебный код, сценарий и рецепты сборки находятся в исходниках релиза. Образы содержат пакеты Alpine Linux 3.24 для контейнера и Alpine Linux 3.22 для гостя. Пакеты получены из штатных репозиториев и используются с их исходными лицензиями. Состав и версии указаны в `host-installed-packages.txt` и `guest-installed-packages.txt` в ZIP.

В этих реестрах запись `P:` содержит имя пакета, `V:` — версию, `L:` — лицензию, `o:` — имя исходного пакета, `c:` — коммит его рецепта. В репозитории aports используйте этот коммит и каталог `main/<o>` или `community/<o>`. В каталоге находятся APKBUILD, адреса исходных архивов, контрольные суммы и патчи. Для пересборки стенда используется Dockerfile из тега выпуска.

- [Репозиторий исходных рецептов Alpine](https://gitlab.alpinelinux.org/alpine/aports)
- [Исходные архивы Alpine 3.22](https://distfiles.alpinelinux.org/distfiles/v3.22/)
- [Исходные архивы Alpine 3.24](https://distfiles.alpinelinux.org/distfiles/v3.24/)
- [QEMU](https://www.qemu.org/download/) · [Mosquitto](https://mosquitto.org/download/) · [Linux](https://www.kernel.org/) · [BusyBox](https://busybox.net/downloads/)
