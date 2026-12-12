#!/usr/bin/env bash
# Передать код подключения с одного эмулятора на другой через компьютер.
#
#   1. у командира нажмите «КОПИРОВАТЬ КОД»: эмулятор сам кладёт код в буфер этого компьютера;
#   2. ci/emu-code.sh emulator-5556   — код из буфера компьютера уходит ссылкой mes://enroll?code=… на этот эмулятор.
#
# Обратное направление (буфер компьютера -> эмулятор) НЕ работает: эмулятор отдаёт свой буфер наружу сразу, а чужой
# принимает только в активном окне, и на практике кнопка «ВСТАВИТЬ ИЗ БУФЕРА» отвечает «Буфер обмена пуст». Поэтому
# код идёт ссылкой. Секрет по-прежнему вводится руками: ссылка приносит только код.
set -euo pipefail

serial="${1:-}"
[ -n "$serial" ] || { echo "usage: $0 <serial эмулятора бойца, например emulator-5556>" >&2; exit 2; }
case "$serial" in emulator-*) ;; *) echo "только эмулятор (emulator-NNNN): телефон не трогаем" >&2; exit 2 ;; esac

if command -v pbpaste >/dev/null; then clip() { pbpaste; }
elif command -v wl-paste >/dev/null; then clip() { wl-paste; }
elif command -v xclip >/dev/null; then clip() { xclip -o -selection clipboard; }
else echo "нужен pbpaste, wl-paste или xclip" >&2; exit 1; fi

code="$(clip | tr -d '[:space:]')"
case "$code" in
MES1.* | MES2.*) ;;
*) echo "в буфере компьютера нет кода (MES2.…): у командира нажмите «КОПИРОВАТЬ КОД» и повторите" >&2; exit 1 ;;
esac

adb -s "$serial" shell "am start -a android.intent.action.VIEW -d 'mes://enroll?code=$code'"
echo "код (${#code} символов) отправлен на $serial; введите секрет и нажмите ПОДКЛЮЧИТЬСЯ"
