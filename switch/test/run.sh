#!/bin/sh
# run.sh - the integration test: a real Go core, a mock TVBox site, the client's
# own API layer. Builds must happen from the repository root (Go module).
#
#   ./test/run.sh            # 127.0.0.1, core on 8090, mock on 8899
#   PORT=... MOCK_PORT=... ./test/run.sh
set -eu
cd "$(dirname "$0")/.."
SWITCH_DIR=$(pwd)
ROOT=$(cd .. && pwd)
PORT=${PORT:-8090}
MOCK_PORT=${MOCK_PORT:-18999}
TOKEN=${TOKEN:-devtoken}
WORK=$(mktemp -d)
CORE_PID=
MOCK_PID=
cleanup() {
    [ -n "$CORE_PID" ] && kill "$CORE_PID" 2>/dev/null || true
    [ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null || true
    wait "$CORE_PID" 2>/dev/null || true
    rm -rf "$WORK" 2>/dev/null || true
}
trap cleanup EXIT INT TERM

echo "== build core"
( cd "$ROOT" && go build -o "$WORK/switchcore" ./cmd/switchcore )

echo "== test media"
./test/make-media.sh >/dev/null

echo "== start mock cms on $MOCK_PORT"
python3 ./test/mock_cms.py --port "$MOCK_PORT" >"$WORK/mock.log" 2>&1 &
MOCK_PID=$!
i=0
until curl -sf "http://127.0.0.1:$MOCK_PORT/sub.json" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -gt 100 ]; then echo "mock did not come up"; cat "$WORK/mock.log"; exit 1; fi
    sleep 0.1
done

echo "== start core on $PORT"
"$WORK/switchcore" -data "$WORK/data" -bind 127.0.0.1 -port "$PORT" -token "$TOKEN" \
    -info "$WORK/core.json" >"$WORK/core.log" 2>&1 &
CORE_PID=$!

base="http://127.0.0.1:$PORT"
i=0
until curl -sf "$base/api/v1/health?token=$TOKEN" >/dev/null 2>&1; do
    i=$((i + 1))
    if [ "$i" -gt 100 ]; then echo "core did not come up"; cat "$WORK/core.log"; exit 1; fi
    sleep 0.2
done
echo "core up: $(tr -d '\n' < "$WORK/core.json")"

echo "== add the mock subscription"
added=$(curl -sS -X POST "$base/api/v1/tvbox/sources?token=$TOKEN" \
    -H 'Content-Type: application/json' \
    -d "{\"kind\":\"sub\",\"name\":\"本地测试\",\"url\":\"http://127.0.0.1:$MOCK_PORT/sub.json\"}")
echo "$added"
case "$added" in
  *'"id"'*) ;;
  *) echo "adding the mock subscription failed"; exit 1 ;;
esac
sleep 1

echo "== run the client API test"
MYSWITCH_CORE="$base" MYSWITCH_TOKEN="$TOKEN" ./build/host/api_test
