#!/bin/sh
# native_smoke.sh - the console app with NO core at all: only a mock TVBox
# subscription, driven through the same screens, screenshots per screen.
set -eu
cd "$(dirname "$0")/.."
MOCK_PORT=${MOCK_PORT:-18999}
DISPLAY_NUM=${DISPLAY_NUM:-:99}
OUT=$PWD/test/screenshots
WORK=$(mktemp -d)
MOCK_PID=
XVFB_PID=
APP_PID=
cleanup() {
    [ -n "$APP_PID" ] && kill "$APP_PID" 2>/dev/null || true
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    [ -n "$XVFB_PID" ] && kill "$XVFB_PID" 2>/dev/null || true
    rm -rf "$WORK"
}
trap cleanup EXIT INT TERM

mkdir -p "$OUT"
./test/make-media.sh >/dev/null
make -s build/host/myswitch >/dev/null

python3 ./test/mock_cms.py --port "$MOCK_PORT" >"$WORK/mock.log" 2>&1 &
MOCK_PID=$!
i=0
until curl -sf "http://127.0.0.1:$MOCK_PORT/sub.json" >/dev/null 2>&1; do
    i=$((i + 1)); [ "$i" -gt 100 ] && { cat "$WORK/mock.log"; exit 1; }; sleep 0.1
done

mkdir -p "$WORK/home/screens"
cp assets/ui_font.ttf assets/ui_font_cjk.ttf "$WORK/home/"
cat > "$WORK/home/config.json" <<JSON
{"native":true,"tvbox":"http://127.0.0.1:$MOCK_PORT/tv","core":"","token":"","volume":80,"seekStep":10}
JSON

Xvfb "$DISPLAY_NUM" -screen 0 1280x720x24 >"$WORK/xvfb.log" 2>&1 &
XVFB_PID=$!
sleep 1

hover() {
    DISPLAY=$DISPLAY_NUM LD_LIBRARY_PATH=$HOME/hostdeps/usr/lib/x86_64-linux-gnu \
        "$HOME/hostdeps/usr/bin/xdotool" search --name MySwitch windowfocus 2>/dev/null || true
}
key() {
    hover
    DISPLAY=$DISPLAY_NUM LD_LIBRARY_PATH=$HOME/hostdeps/usr/lib/x86_64-linux-gnu \
        "$HOME/hostdeps/usr/bin/xdotool" key --clearmodifiers --delay 40 "$1"
}
shot() {
    key F12
    sleep 0.6
    latest=$(ls -t "$WORK/home/screens"/*.png 2>/dev/null | head -1)
    [ -n "$latest" ] && cp "$latest" "$OUT/native-$1.png" && echo "   $OUT/native-$1.png"
}

MYSWITCH_HOME="$WORK/home" DISPLAY=$DISPLAY_NUM ./build/host/myswitch >"$WORK/app.log" 2>&1 &
APP_PID=$!
sleep 3
hover
shot home

key Return          # load the subscription, then the mode
sleep 4
shot feed

key Return          # first card -> detail
sleep 3
shot detail

i=0
while ! grep -q "player: open" "$WORK/app.log" 2>/dev/null; do
    key Return
    sleep 2
    i=$((i + 1))
    [ "$i" -gt 4 ] && break
done
sleep 2
key Return          # pause -> overlay stays for the shot
sleep 1
shot play

echo "== app log"
grep -E "native:|player: open|toast|feed:" "$WORK/app.log" | tail -8
