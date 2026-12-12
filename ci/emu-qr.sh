#!/usr/bin/env bash
# Показать QR кода подключения в «камере» эмулятора Android, чтобы кнопка «СКАНИРОВАТЬ QR» его считала.
#
#   ci/emu-qr.sh show <файл-с-кодом>   положить QR в виртуальную сцену камеры (запускать при ВЫКЛЮЧЕННОМ эмуляторе)
#   ci/emu-qr.sh restore               вернуть оригинальную сцену SDK
#
# Эмулятор читает сцену при старте, поэтому после `show` его нужно запустить заново с виртуальной камерой:
#   emulator -avd <имя> -camera-back virtualscene
# Файл с кодом: скопируйте код у командира («КОПИРОВАТЬ КОД») и `pbpaste > code.txt` (Linux: `xclip -o > code.txt`).
# QR рисует python-пакет qrcode: свой, если есть, иначе контейнер из `make docker-check` (нужна сеть для pip).
set -euo pipefail

SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-/opt/homebrew/share/android-commandlinetools}}"
RES="$SDK/emulator/resources"
POSTER="$RES/poster.png"
SCENE="$RES/Toren1BD.posters"
KEEP="$RES/.mes-orig"

render() { # $1 = файл с кодом, $2 = куда записать PNG
    local code png
    code="$(cd "$(dirname "$1")" && pwd)/$(basename "$1")"
    png="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
    local py='
import sys, qrcode
from PIL import Image
q = qrcode.QRCode(error_correction=qrcode.constants.ERROR_CORRECT_L, box_size=16, border=4)
q.add_data(open(sys.argv[1]).read().strip()); q.make(fit=True)
q.make_image(fill_color="black", back_color="white").convert("RGB").resize((1024, 1024), Image.NEAREST).save(sys.argv[2])'
    if python3 -c 'import qrcode, PIL' 2>/dev/null; then
        python3 -c "$py" "$code" "$png"
    else
        docker run --rm -v "$(dirname "$code"):/c" -v "$(dirname "$png"):/o" mes-dev bash -c \
            "pip install -q --break-system-packages qrcode pillow 2>/dev/null; python3 -c '$py' /c/$(basename "$code") /o/$(basename "$png")"
    fi
}

case "${1:-}" in
show)
    [ -f "${2:-}" ] || { echo "usage: $0 show <файл-с-кодом>" >&2; exit 2; }
    [ -d "$RES" ] || { echo "нет $RES: задайте ANDROID_HOME" >&2; exit 1; }
    if pgrep -f 'qemu-system.*-avd' >/dev/null; then
        echo "запущен эмулятор: сцену он прочтёт только при старте, остановите его и запустите после show" >&2
    fi
    mkdir -p "$KEEP"
    [ -f "$KEEP/poster.png" ] || cp "$POSTER" "$KEEP/poster.png"
    [ -f "$KEEP/Toren1BD.posters" ] || cp "$SCENE" "$KEEP/Toren1BD.posters"
    tmp="$(mktemp -d)"
    trap 'rm -rf "$tmp"' EXIT
    render "$2" "$tmp/qr.png"
    cp "$tmp/qr.png" "$POSTER"
    # постер прямо перед камерой, целиком в кадре; размер подобран на экране 320x640
    cat > "$SCENE" <<'S'
poster wall
size 0.4 0.4
position 0 0 -0.7
rotation 0 0 0
default poster.png

poster table
size 1 1
position -2.205 -0.077 3.949
rotation -90 0 120
S
    echo "QR положен в сцену. Запустите: emulator -avd <имя> -camera-back virtualscene"
    echo "Потом: СКАНИРОВАТЬ QR; вернуть сцену: $0 restore"
    ;;
restore)
    [ -f "$KEEP/poster.png" ] || { echo "нечего возвращать: $KEEP пуст"; exit 0; }
    cp "$KEEP/poster.png" "$POSTER"
    cp "$KEEP/Toren1BD.posters" "$SCENE"
    rm -rf "$KEEP"
    echo "сцена возвращена"
    ;;
*)
    echo "usage: $0 show <файл-с-кодом> | restore" >&2
    exit 2
    ;;
esac
