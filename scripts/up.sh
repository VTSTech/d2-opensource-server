#!/bin/bash
# up.sh — (re)build + start the private realm deterministically.
#
# Always goes through `down` first: a game server's fleet id and its game records
# live in redis, so an in-place recreate can leave a stale fleet entry that routes
# creates to a dead server. down/up wipes that state; PG data survives via the
# pg-data volume. Downtime is ~10 seconds.
#
# The game server is d2linux (the open-source engine in engine/) running
# on the HOST, not the gs-native container. It is started after the realm stack is
# healthy and waits for redis to be reachable.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
D="$ROOT/realm/deploy"
Q="$ROOT/engine"
D2LINUX="$Q/build-i386/d2linux"
GAME_DATA="${D2_GAME_DATA:-$HOME/workspace/D2_MPQ}"
D2LINUX_GAME_PORT="${D2LINUX_GAME_PORT:-4010}"

[ -f "$D/.env" ] || { cp "$D/.env.example" "$D/.env"; echo "==> wrote $D/.env — set D2_LAN_IP to this host's LAN IP!"; }
cp "$D/compose.override.yaml" "$D/compose.override.local.yaml"  # gitignored; the checked-in one is the template

# The override publishes redis on the host so d2linux (off-container) can reach it.
# If the running redis predates that, force-recreate it so the port actually binds.
cd "$D"
# d2linux (on the host) is the only game server; the wine-era container GS is gone,
# so there is no profile to keep out of the fleet any more.
docker compose down
docker compose up -d --build
echo "==> waiting for healthy..."
for i in $(seq 1 60); do
  ok=$(docker compose ps --format '{{.Health}}' 2>/dev/null | grep -c healthy || true)
  [ "$ok" -ge 2 ] && break
  sleep 2
done
docker compose ps

# --- d2linux (the open-source game server) -------------------------------------
# This is the linux/amd64 path: d2linux is an i386 ELF (the 481 decompiled game
# TUs assume the 32-bit MSVC x86 ABI, and D2LINUX_ARCH=native builds the host
# skeleton without them), so it needs an amd64 host with i386 multilib. The Pi
# (arm64) does not use this script — it has its own compose and Dockerfiles.
if [ ! -x "$D2LINUX" ]; then
  echo "==> d2linux not built at $D2LINUX"
  echo "    build it with: cmake --build $Q/build-i386 --target d2linux"
  exit 1
fi

# Stop any previous instance so its fleet entry cannot outlive it.
pkill -9 d2linux 2>/dev/null || true
sleep 1

# d2linux runs on the host, so it reaches redis either on the published port or,
# when the override did not apply, on the container's network address.
REDIS_HOST=127.0.0.1
REDIS_PORT=6379
if ! (exec 3<>/dev/tcp/$REDIS_HOST/$REDIS_PORT) 2>/dev/null; then
  REDIS_HOST=$(docker inspect deploy-redis-1 --format '{{range .NetworkSettings.Networks}}{{.IPAddress}}{{end}}' 2>/dev/null || true)
  [ -n "$REDIS_HOST" ] || { echo "==> cannot reach redis (published port or container IP)"; exit 1; }
  echo "==> redis not published on host; using container address $REDIS_HOST"
fi

# The advertised address is the LAN IP (never loopback) — clients dial it.
REALM_IP="${D2_LAN_IP:-192.168.0.16}"
[ -f "$D/.env" ] && REALM_IP=$(grep -E '^D2_LAN_IP=' "$D/.env" | cut -d= -f2-)
[ -n "$REALM_IP" ] || REALM_IP=192.168.0.16

rm -f "$Q/build-i386/d2boot.log"
cd "$Q"
D2LINUX_GAME_PORT=$D2LINUX_GAME_PORT setsid nohup "$D2LINUX" --server \
  --game-dir="$GAME_DATA" --server-name="${D2LINUX_SERVER_NAME:-p3test}" \
  --realm-store="$REDIS_HOST:$REDIS_PORT" \
  --realm-ip="$REALM_IP" --realm-port="$D2LINUX_GAME_PORT" \
  > /tmp/d2linux-run.log 2>&1 < /dev/null &

echo "==> waiting for d2linux to bind :$D2LINUX_GAME_PORT..."
for i in $(seq 1 60); do
  ss -ltn 2>/dev/null | grep -q ":$D2LINUX_GAME_PORT " && break
  sleep 1
done
if ss -ltn 2>/dev/null | grep -q ":$D2LINUX_GAME_PORT "; then
  echo "==> d2linux listening on :$D2LINUX_GAME_PORT (log: /tmp/d2linux-run.log)"
else
  echo "==> d2linux FAILED to bind :$D2LINUX_GAME_PORT — see /tmp/d2linux-run.log"
  exit 1
fi

# via bash, not ./: the exec bit is 0644 in some checkouts of this repo.
bash "$ROOT/scripts/bootstrap-accounts.sh"
