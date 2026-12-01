# Multi-target image build for the realm stack. The zig-toolchain base builds one
# binary; pick the runtime with --target:
#
#   docker build -f deploy/Dockerfile --target realmd -t realmd:latest .
#
#   realmd     — clean-room Zig realm server (bnetd + MCP realm on one port). Static musl
#                binary shipped in scratch: a few-MB image, zero runtime deps.
#   d2ingress  — the same shape: the stateless game-traffic gateway, static musl in scratch.
#   e2e-runner — tools/stress-e2e, built to run ON the compose network.
#
# The game server is d2linux (engine/ in the repo root), not an image: it needs the
# proprietary 1.14d install, runs on the host, and is supervised by systemd. The
# wine-era `gs`, `gs-native` and `d2host` targets went with apps/d2gs and apps/d2host.
#
# --target realmd builds only the realmd binary (pg is a lazy dep, never pulled by
# the others); --target d2ingress builds only the gateway. Neither builds the other's.

# shared toolchain base: zig + the source tree
# Pinned to the BUILD platform, not the target: every stage below cross-compiles with -Dtarget, so
# the toolchain never needs to match what it produces. On an arm64 developer machine that is the
# difference between a native build and an emulated one.
FROM --platform=$BUILDPLATFORM alpine:3.20 AS zig
RUN apk add --no-cache curl xz
ARG ZIG_VERSION=0.16.0
# --retry, because ziglang.org is one small server and this matrix asks it for 55 MB several times
# at once: a dropped connection failed a whole image build in 14 seconds while the identical
# download in the job beside it succeeded. --fail so an error page is reported as one instead of
# being piped into tar, which fails several layers later as a corrupt archive.
RUN ZA="$(uname -m)" && \
    curl -sSL --fail --retry 5 --retry-delay 3 --retry-all-errors \
      https://ziglang.org/download/${ZIG_VERSION}/zig-${ZA}-linux-${ZIG_VERSION}.tar.xz \
      | tar -xJ -C /opt && ln -s /opt/zig-${ZA}-linux-${ZIG_VERSION}/zig /usr/local/bin/zig
WORKDIR /src
COPY build.zig build.zig.zon ./
COPY apps ./apps
COPY packages ./packages

# Every `zig build` below goes through this, so a dependency host having a bad day is retried
# rather than reported as a broken build. See the script for why it retries the fetch and nothing
# else.
# chmod, because COPY preserves the source mode and the exec bit is easy to lose
# in transit (it is 0644 in some checkouts of this repo), which fails the RUN
# below with "Permission denied" (exit 126) rather than anything useful.
COPY deploy/zigbuild.sh /usr/local/bin/zigbuild
RUN chmod +x /usr/local/bin/zigbuild

# build: realmd (static musl)
# Node builds the admin web UI (webui/ → one self-contained index.html), which the
# realmd binary embeds via -Dwebui=true. The UI is served on the health/admin port.
FROM zig AS build-realmd
ARG REALMD_TARGET=x86_64-linux-musl
RUN apk add --no-cache nodejs npm
COPY webui ./webui
COPY apps/realmd/assets/bnserver-D2DV.ini /src/bnserver-D2DV.ini
RUN mkdir -p /data/bnftp && cp /src/bnserver-D2DV.ini /data/bnftp/
RUN zigbuild realmd-bin -Dtarget=${REALMD_TARGET} -Doptimize=ReleaseSafe -Dwebui=true

# build: d2ingress (static musl)
# The game-traffic gateway: token-translating poll() splice proxy fronting the GS
# fleet, with its own async redis client. No pg dep — never pulls it.
FROM zig AS build-d2ingress
RUN zigbuild d2ingress -Dtarget=x86_64-linux-musl -Doptimize=ReleaseSafe

# realmd: static binary in scratch (default target)
FROM scratch AS realmd
COPY --from=build-realmd /src/zig-out/bin/realmd /realmd
COPY --from=build-realmd /src/bnserver-D2DV.ini /data/bnftp/bnserver-D2DV.ini
# The only client-facing port: BNCS login + MCP realm, muxed as real bnet does it. 8080 is bound
# too (health probes, admin API, web UI) but is deliberately NOT declared: it is cluster-internal
# and never belongs on a public Service.
EXPOSE 6112
ENTRYPOINT ["/realmd"]

# d2ingress: static binary in scratch
FROM scratch AS d2ingress
COPY --from=build-d2ingress /src/zig-out/bin/d2ingress /d2ingress
# Client-facing game traffic (REALMD_INGRESS_PORT, default 4000).
EXPOSE 4000
ENTRYPOINT ["/d2ingress"]

# e2e-runner: tools/stress-e2e, built to run AS A CONTAINER on the compose network
# (see deploy/compose.e2e.yaml) rather than against published host ports — no exposed ports,
# no wait-for-host-port shell loop, it dials realmd/gs-native by their compose service names.
# Not part of the realmd / d2gs / d2ingress deploy set; CI-only (and useful for local dev
# without wine — see run-stress.sh for the bash equivalent this ports).
FROM zig AS e2e-runner
COPY tools/stress-e2e ./tools/stress-e2e
# Forces the (lazy) clientless dependency to fetch and the binary to build now, at image-build
# time, instead of on every container start. --rounds 0 --wait-ms 0 is a deliberate no-op run
# (the round loop never executes and the readiness probe is skipped), so this needs no realm
# to actually be up yet.
RUN zigbuild stress-e2e -- --rounds 0 --wait-ms 0
ENTRYPOINT ["/src/zig-out/bin/stress-e2e"]
