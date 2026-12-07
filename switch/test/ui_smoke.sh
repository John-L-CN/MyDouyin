#!/bin/sh
# ui_smoke.sh - runs the host build inside Xvfb, drives it with the keyboard
# (the same input model the pad feeds), and captures one screenshot per screen.
#
#   ./test/ui_smoke.sh           -> test/screenshots/{connect,home,feed,detail,play}.png
# Needs: ffmpeg (x11grab), xdotool, Xvfb. It builds the core and the mock site
# like run.sh does, so nothing here reaches a real platform.
set -eu
cd "$(dirname "$0")/.."
SWITCH_DIR=$(pwd)
ROOT=$(cd .. && pwd)
PORT=${PORT:-8090}
MOCK_PORT=${MOCK_PORT:-18999}
TOKEN=${TOKEN:-devtoken}
DISPLAY_NUM=${DISPLAY_NUM:-:99}
OUT=$SWITCH_DIR/test/screenshots
WORK=$(mktemp -d)
CORE_PID=
MOCK_PID=
XVFB_PID=
APP_PID=
cleanup() {
    [ -n "$APP_PID" ] && kill "$APP_PID" 2>/dev/null || true
    [ -n "$CORE_PID" ] && kill "$CORE_PID" 2>/dev/null || true
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    [ -n "$XVFB_PID" ] && kill "$XVFB_PID" 2>/dev/null || true
    wait "$CORE_PID" 2>/dev/null || true
    rm -rf "$WORK" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

mkdir -p "$OUT"
./test/make-media.sh >/dev/null
echo "== build"
( cd "$ROOT" && go build -o "$WORK/switchcore" ./cmd/switchcore )
make -s build/host/myswitch >/dev/null

python3 ./test/mock_cms.py --port "$MOCK_PORT" >"$WORK/mock.log" 2>&1 &
MOCK_PID=$!
i=0
until curl -sf "http://127.0.0.1:$MOCK_PORT/sub.json" >/dev/null 2>&1; do
    i=$((i + 1)); [ "$i" -gt 100 ] && { cat "$WORK/mock.log"; exit 1; }; sleep 0.1
done

"$WORK/switchcore" -data "$WORK/data" -bind 127.0.0.1 -port "$PORT" -token "$TOKEN" \
    >"$WORK/core.log" 2>&1 &
CORE_PID=$!
i=0
until curl -sf "http://127.0.0.1:$PORT/api/v1/health?token=$TOKEN" >/dev/null 2>&1; do
    i=$((i + 1)); [ "$i" -gt 100 ] && { cat "$WORK/core.log"; exit 1; }; sleep 0.2
done
curl -sS -X POST "http://127.0.0.1:$PORT/api/v1/tvbox/sources?token=$TOKEN" \
    -H 'Content-Type: application/json' \
    -d "{\"kind\":\"sub\",\"name\":\"本地测试\",\"url\":\"http://127.0.0.1:$MOCK_PORT/sub.json\"}" >/dev/null

mkdir -p "$WORK/home"
cp assets/ui_font.ttf assets/ui_font_cjk.ttf "$WORK/home/"
cat > "$WORK/home/config.json" <<EOF
{"native":false,"tvbox":"","core":"http://127.0.0.1:$PORT","token":"$TOKEN","lastMode":"tvbox","volume":80,"seekStep":10}
EOF

Xvfb "$DISPLAY_NUM" -screen 0 1280x720x24 >"$WORK/xvfb.log" 2>&1 &
XVFB_PID=$!
sleep 1

shot() { # shot <name> - the app itself writes the PNG on F12
    DISPLAY=$DISPLAY_NUM LD_LIBRARY_PATH=$HOME/hostdeps/usr/lib/x86_64-linux-gnu \
        "$HOME/hostdeps/usr/bin/xdotool" key --clearmodifiers F12
    sleep 0.6
    latest=$(ls -t "$WORK/home/screens"/*.png 2>/dev/null | head -1)
    if [ -n "$latest" ]; then
        cp "$latest" "$OUT/$1.png"
        echo "   $OUT/$1.png"
    else
        echo "   (no screenshot for $1)"
    fi
}
key() { # key <keysym> - focus first: Xvfb has no window manager to do it
    hover
    DISPLAY=$DISPLAY_NUM LD_LIBRARY_PATH=$HOME/hostdeps/usr/lib/x86_64-linux-gnu \
        "$HOME/hostdeps/usr/bin/xdotool" key --clearmodifiers --delay 40 "$1"
};
hover() {
    DISPLAY=$DISPLAY_NUM LD_LIBRARY_PATH=$HOME/hostdeps/usr/lib/x86_64-linux-gnu \
        "$HOME/hostdeps/usr/bin/xdotool" search --name MySwitch windowfocus 2>/dev/null || true
}

MYSWITCH_HOME="$WORK/home" DISPLAY=$DISPLAY_NUM ./build/host/myswitch >"$WORK/app.log" 2>&1 &
APP_PID=$!
sleep 4
hover
shot home

# A opens the mode under the rail cursor (tvbox), which loads its channels.
key Return
sleep 6
shot feed

# A on the first card of the first shelf (the mock site's 推荐) opens the
# detail.
key Return
sleep 5
shot detail

# A starts the episode under the episode cursor. The first Return can land
# while the window has no focus, so retry until the player opened.
i=0
while ! grep -q "player: open" "$WORK/app.log" 2>/dev/null; do
    key Return
    sleep 2
    i=$((i + 1))
    [ "$i" -gt 4 ] && break
done
sleep 1
# Pause once: it keeps the overlay up, so the screenshot shows the play bar.
key Return
sleep 1
shot play

echo "== app log tail"
tail -5 "$WORK/app.log"
