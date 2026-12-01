#!/bin/bash
# d2linux-run.sh — resolve the realm store address and exec d2linux.
#
# d2linux runs on the HOST, so it reaches redis either on the published port
# (127.0.0.1:6379) or, when the compose override did not apply, on the redis
# container's network address (which changes when the container is recreated).
# Resolve it here rather than hardcoding, so a compose restart cannot leave the
# game server pointing at a stale IP.
set -u
# engine/tools/; the game data and the compose env live
# one level above it, in the repo root.
Q="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$Q/.." && pwd)"
D2LINUX="$Q/build-i386/d2linux"
GAME_DATA="${D2_GAME_DATA:-$HOME/workspace/D2_MPQ}"   # the user's D2 install
PORT="${D2LINUX_GAME_PORT:-4010}"

REDIS_HOST=127.0.0.1
REDIS_PORT=6379
if ! (exec 3<>/dev/tcp/$REDIS_HOST/$REDIS_PORT) 2>/dev/null; then
  REDIS_HOST=$(docker inspect deploy-redis-1 \
    --format '{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}' 2>/dev/null || true)
  [ -n "$REDIS_HOST" ] || { echo "d2linux: cannot reach redis" >&2; exit 1; }
fi

REALM_IP="${D2_LAN_IP:-192.168.0.16}"
if [ -f "$ROOT/realm/deploy/.env" ]; then
  v=$(grep -E '^D2_LAN_IP=' "$ROOT/realm/deploy/.env" | cut -d= -f2-)
  [ -n "$v" ] && REALM_IP="$v"
fi

# The engine's own listen port comes from the environment (QSERVER_CreateAndInit),
# not from --realm-port (that is only what gets advertised to clients).
export D2LINUX_GAME_PORT="$PORT"

exec "$D2LINUX" --server \
  --game-dir="$GAME_DATA" \
  --server-name="${D2LINUX_SERVER_NAME:-p3test}" \
  --realm-store="$REDIS_HOST:$REDIS_PORT" \
  --realm-ip="$REALM_IP" --realm-port="$PORT"