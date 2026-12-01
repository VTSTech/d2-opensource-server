# Pinned upstreams

This repo does not vendor upstream clones — it pins them and carries a small, documented
patch set (`deploy/`, `tools/`). Check out each pin beside this repo (sibling directories).

| Repo | Pin | Role |
|-|-|-|
| `jaenster/d2-dedicated-server` | **b661cac** ("Merge pull request #55 ... pandemonium-event") | realmd (Zig, MIT) + gs-native (the Mach-O game-server loader) + compose stack. Local clone: `../d2-dedicated-server` |
| `VTSTech/D2VP-QoL` branch `linux` | **930302f** | `d2linux`: the open-source native port of the 1.14d engine (Phase 3 vehicle; SDL3 submodule `6f8e908` = release-3.4.18). Local clone: `../d2vp-qol` |
| `libsdl-org/SDL` | release-3.4.18 | vendored SDL3 for d2linux (submodule of the above) |

## Our patch set on top of d2-dedicated-server/deploy

- `compose.override.yaml` — LAN advertise (never 127.0.0.1), REALMD_ADMINS, D2GS_MAX_GAMES=2,
  **postgres volume mount** (upstream declares `realmd-data` but never mounts it — accounts would
  not survive a `down`).
- `Dockerfile` patch (see `deploy/dockerfile-arm64+localdata.patch`): realmd cross-target args +
  local game-data source (no mirror dependency).

## Known upstream issues we route around

- `D2GS_MAX_GAMES > 1` admission shortfall (~half of parallel creates refused; `native-vs-wine.md`).
- gs-native's gsid derives from container hostname+port: recreating the container changes it and
  the stale fleet entry routes creates to a corpse. After recreating gs-native, do a full
  `down`/`up` (wipes redis fleet state; PG data survives via `pg-data`).
