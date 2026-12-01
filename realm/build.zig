const std = @import("std");

// The repo is laid out as apps/ + packages/:
//
//   apps/realmd    -> realmd, the realm server (bnetd + d2cs + d2dbs in one binary)
//   apps/d2ingress -> d2ingress, the stateless ingress for game traffic
//   packages/*     -> what more than one of those needs, each one its own module
//   tools/*        -> everything that is built to be run by hand, not deployed
//
// d2linux (engine/) is the game server and lives in its own tree; nothing here targets
// the x86-windows injected DLL pair any more.
pub fn build(b: *std.Build) void {
    const optimize = b.standardOptimizeOption(.{});

    // The native host target, for everything that is not injected into Game.exe.
    // Cross-compile for deploy with `-Dtarget=x86_64-linux-musl` for static Linux binaries.
    const host = b.standardTargetOptions(.{});

    // ── packages ─────────────────────────────────────────────────────────────────
    //
    // Target-less modules: each compiles in its importer's context, which is what lets
    // realm_proto and obs go into BOTH the x86-windows DLL and the native binaries.

    // The realmd <-> d2gs wire contract (protocol + the shared guild model), imported by both
    // ends of the realm link so the two agree on the wire by construction.
    const realm_proto = b.addModule("realm_proto", .{
        .root_source_file = b.path("packages/realm-proto/realm_proto.zig"),
    });

    // The Redis wire format as a pure codec — no sockets, no libc — so the x86-windows DLL can
    // speak it with its own Winsock while the native binaries use realm_infra's. One
    // implementation rather than a second one growing inside the DLL.
    const resp = b.addModule("resp", .{
        .root_source_file = b.path("packages/resp/resp.zig"),
    });

    // Per-thread trace/span context. Shared by the DLL and the host binaries because a trace
    // that stops at the process boundary is not a trace — the id a client's join is stamped
    // with in realmd is the id the game server logs it under.
    const obs = b.addModule("obs", .{
        .root_source_file = b.path("packages/obs/obs.zig"),
    });

    // The engine's host-facing contracts. The server callback table is the same 16 slots from
    // 1.10f's D2Game.dll to 1.14d's monolith, so one definition serves the injected DLL and any
    // other host that drives a D2Game build; only the per-slot stack-arg counts differ per version.
    // It needs the fastcall shim builder, which stays with the DLL that has always owned it.
    const fastcall_mod = b.createModule(.{ .root_source_file = b.path("packages/d2engine/fastcall.zig") });
    const d2engine = b.addModule("d2engine", .{
        .root_source_file = b.path("packages/d2engine/d2engine.zig"),
    });
    d2engine.addImport("fastcall", fastcall_mod);

    // The game server's side of the shared store: the ops a GS needs of the realm — fetch and
    // save a character, advertise itself, take create/join requests, report events. Domain ops on
    // the outside, redis on the inside. It lives here rather than inside apps/d2gs because a
    // second game server already re-implemented it once (apps/d2gs-native/store.zig) and a third
    // is now driving the pre-1.14 DLLs; the protocol is the same for all of them.
    const gs_store = b.addModule("gs_store", .{
        .root_source_file = b.path("packages/gs-store/gs_store.zig"),
    });
    gs_store.addImport("resp", resp);

    // Host-side infrastructure (net/log/config/lock/store types) for the NATIVE binaries.
    // Deliberately NOT given to the DLL, so libc-socket / POSIX code never enters that build.
    const realm_infra = b.addModule("realm_infra", .{
        .root_source_file = b.path("packages/realm-infra/realm_infra.zig"),
    });
    realm_infra.addImport("obs", obs);

    // One dependency on libd2, and one import from it. The library re-exports every layer off
    // a single `libd2` module, so what this repo consumes reads as libd2.formats / libd2.bnet
    // rather than a list of module names that has to be kept in step with the library's own
    // layering. Naming a layer costs nothing until it is used.
    //
    // formats is the clean-room 1.14d file formats — the realm's .d2s handling comes from there
    // rather than a second copy here, because the header layout, the checksum and the fresh
    // character writer are all already modelled there and two implementations of a byte format
    // is one more than can stay correct. bnet is the Battle.net logon protocol, for the same
    // reason: it was three byte-identical copies across two repos before it moved.
    const libd2 = b.dependency("libd2", .{ .target = host, .optimize = optimize }).module("libd2");

    // The concrete persistence backends (fs/redis/pg) behind the store facade, imported by
    // realmd. Includes the Postgres client, so the pg dependency lives here (lazy, only fetched
    // when a step builds realmd). The d2ingress does NOT use this: it talks to redis directly
    // with its own async client, so it never pulls pg.
    const realm_store = b.addModule("realm_store", .{
        .root_source_file = b.path("packages/realm-store/realm_store.zig"),
    });
    realm_store.addImport("realm_infra", realm_infra);
    realm_store.addImport("resp", resp);
    if (b.lazyDependency("pg", .{ .target = host, .optimize = optimize })) |pg_dep| {
        realm_store.addImport("pg", pg_dep.module("pg"));
    }

    // apps/d2gs (the wine-era injected dbghelp.dll + d2gs.dll) is gone:
    // d2linux (engine/) replaced it. Only realmd is built here.

    // ── apps/realmd ──────────────────────────────────────────────────────────────

    // Web UI: -Dwebui=true builds webui/ (Vite + React → one self-contained
    // dist/index.html) and embeds it; otherwise embed a stub page so plain builds
    // need no Node. webui.zig @embedFile's the "webui_blob" import either way.
    const webui_enabled = b.option(bool, "webui", "Build and embed the admin web UI (requires Node)") orelse false;
    const webui_blob: std.Build.LazyPath = if (webui_enabled) blk: {
        const cmd = b.addSystemCommand(&.{ "sh", "-c", "set -e; npm --prefix \"$1\" ci && npm --prefix \"$1\" run build && cp \"$1/dist/index.html\" \"$2\"", "realmd-webui", b.pathFromRoot("webui") });
        cmd.has_side_effects = true; // npm/vite do their own incremental builds
        break :blk cmd.addOutputFileArg("index.html");
    } else b.path("apps/realmd/webui_stub.html");

    // The realm as a package. Everything realmd needs is attached HERE rather than to the
    // executable, so a downstream realm gets a working module from one addImport instead of
    // having to rebuild this wiring — and cannot get it subtly wrong.
    const realmd_mod = b.addModule("realmd", .{
        .root_source_file = b.path("apps/realmd/realmd.zig"),
        .link_libc = true,
    });
    realmd_mod.addImport("realm_proto", realm_proto);
    realmd_mod.addImport("realm_infra", realm_infra);
    realmd_mod.addImport("realm_store", realm_store);
    realmd_mod.addImport("libd2", libd2);
    realmd_mod.addAnonymousImport("webui_blob", .{ .root_source_file = webui_blob });

    // Our own realmd is that package with no extensions — the same arrangement a downstream
    // realm builds, so the extension path cannot rot without this binary noticing.
    const realmd = b.addExecutable(.{
        .name = "realmd",
        .root_module = b.createModule(.{
            .root_source_file = b.path("apps/realmd/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    realmd.root_module.addImport("realmd", realmd_mod);

    b.installArtifact(realmd);

    // `zig build realmd-bin` — install ONLY the realmd binary (no windows DLLs).
    // Used by the realmd container image.
    const realmd_bin_step = b.step("realmd-bin", "Build only the realmd binary");
    realmd_bin_step.dependOn(&b.addInstallArtifact(realmd, .{}).step);

    // The worked example of a realm with extensions, built exactly as a downstream builds one:
    // its own root file naming its own modules, against the same `realmd` package. It declares
    // EVERY hook, which is what makes it a drift guard — the stock binary above compiles the hook
    // fan-out away (empty registry), so without something that actually instantiates them, a hook
    // whose signature changed would break nobody's build here and everybody's downstream.
    // `zig build test` depends on this, so that breakage lands on us instead.
    const realm_example = b.addExecutable(.{
        .name = "realm-example",
        .root_module = b.createModule(.{
            .root_source_file = b.path("examples/realm-extension/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    realm_example.root_module.addImport("realmd", realmd_mod);
    const realm_example_step = b.step("realm-example", "Build the example realm (every extension hook, compiled)");
    realm_example_step.dependOn(&b.addInstallArtifact(realm_example, .{}).step);

    // ── apps/d2ingress ────────────────────────────────────────────────────────────
    //
    // The cloud-native game-traffic gateway: a token-translating, fully non-blocking poll()
    // splice proxy fronting the GS fleet. ZERO heap, bare libc sockets, and its OWN async redis
    // client (route lookups over a non-blocking redis connection in the same poll loop) — so it
    // imports neither the store package nor the pg dependency.
    const d2ingress = b.addExecutable(.{
        .name = "d2ingress",
        .root_module = b.createModule(.{
            .root_source_file = b.path("apps/d2ingress/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    d2ingress.root_module.addImport("realm_infra", realm_infra);
    b.installArtifact(d2ingress);

    // `zig build d2ingress` — build + install ONLY the d2ingress binary.
    const d2ingress_step = b.step("d2ingress", "Build the d2ingress game-traffic gateway");
    d2ingress_step.dependOn(&b.addInstallArtifact(d2ingress, .{}).step);

    // ── tests ────────────────────────────────────────────────────────────────────
    //
    // Zig collects `test` blocks only from files in a test artifact's ROOT module, so a package
    // is tested only by an artifact rooted at its own barrel — importing it from somewhere else
    // runs none of its tests. Hence one artifact per package rather than one big root.
    const test_step = b.step("test", "Run the unit tests");
    // The extension surface is only type-checked where something declares the hooks; see the
    // realm-example comment above.
    test_step.dependOn(&realm_example.step);

    const clock_tests = b.addTest(.{ .root_module = b.createModule(.{
        .root_source_file = b.path("packages/clock/clock.zig"),
        .target = host,
        .optimize = optimize,
    }) });
    test_step.dependOn(&b.addRunArtifact(clock_tests).step);

    const realm_tests = b.addTest(.{
        .root_module = b.createModule(.{
            .root_source_file = b.path("apps/realmd/realm_tests.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    realm_tests.root_module.addImport("realm_proto", realm_proto);
    realm_tests.root_module.addImport("realm_infra", realm_infra);
    realm_tests.root_module.addImport("realm_store", realm_store);
    realm_tests.root_module.addImport("libd2", libd2);
    test_step.dependOn(&b.addRunArtifact(realm_tests).step);

    // The RESP codec. Worth its own test binary rather than riding along with realmd's: it is
    // IO-free by design, so it is the one piece of the store path that can be tested exhaustively
    // without a server — and it is about to be compiled into the DLL, where a framing bug is far
    // harder to see.
    const resp_tests = b.addTest(.{
        .root_module = b.createModule(.{
            .root_source_file = b.path("packages/resp/resp.zig"),
            .target = host,
            .optimize = optimize,
        }),
    });
    test_step.dependOn(&b.addRunArtifact(resp_tests).step);

    // The health vocabulary, asserted as whole documents: every server renders these names and a
    // panel breaks silently when one of them moves.
    const gs_health_tests = b.addTest(.{
        .root_module = b.createModule(.{
            .root_source_file = b.path("packages/gs-health/gs_health.zig"),
            .target = host,
            .optimize = optimize,
        }),
    });
    test_step.dependOn(&b.addRunArtifact(gs_health_tests).step);

    // d2ingress's pure wire logic (the 0xAF greeting strip it applies to the GS→client splice),
    // rooted at the binary itself with its infra import.
    const ingress_tests = b.addTest(.{
        .root_module = b.createModule(.{
            .root_source_file = b.path("apps/d2ingress/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    ingress_tests.root_module.addImport("realm_infra", realm_infra);
    test_step.dependOn(&b.addRunArtifact(ingress_tests).step);

    // The packages: realm_infra's lock/logger/config, realm_store's RESP codec and fs backend,
    // and realm_proto's wire types.
    inline for (.{
        .{ "packages/realm-infra/realm_infra.zig", true, false },
        .{ "packages/realm-store/realm_store.zig", true, true },
        .{ "packages/realm-proto/realm_proto.zig", false, false },
        // The native host's crash reporter. Rooted here rather than at main.zig because that one
        // runs the game; this is the part with logic worth asserting.
        // Which saves have already been sent to the store. Pure logic, and the thing standing
        // between an idle server and a redundant write per player per 45 seconds — and, in the
        // other direction, between a changed character and a save that never leaves the disk.
        // Saves the store refused, kept until it takes them. Pure logic, and the difference
        // between a redis blip costing a delay and it costing a player's session.
        .{ "packages/gs-store/savequeue.zig", false, false },
        // Which players this server still has in its games, repeated to the realm so a seat whose
        // leave notice was lost does not outlive the player.
        .{ "packages/gs-store/presence.zig", false, false },
        // The store client's reply parsing: a blocking pop's answer read whole, or the queue's
        // connection desyncs.
        .{ "packages/gs-store/gs_store.zig", false, false },
        // The engine callback contract: its layout asserts are the point, and they fire at
        // compile time on any target, so they are worth checking here and not only in the DLL.
        .{ "packages/d2engine/d2engine.zig", false, false },
        // Fog's bit stream. It is the codec the engine serialises the world with, and it is pure
        // logic, so it is asserted here rather than only inside the Windows DLL that exports it.
        .{ "packages/d2fog/bitstream.zig", false, false },
        // Does our Fog export everything the engines import? Checked against a committed manifest
        // rather than the DLLs, so it runs on a machine with no game files.
        .{ "packages/d2fog/ordinals.zig", false, false },
        // The account/character seat table both game servers key their saves by. Pure logic with
        // a swappable clock, and the piece that decides which key a character's save is written
        // under — get it wrong and a player is silently rolled back, which is exactly the bug
        // these tests are here to keep out.
        .{ "packages/gs-seats/gs_seats.zig", false, false },
        // Does every engine we claim to serve have the measurements that claim rests on? Reads
        // deploy/e2e-engines.txt at compile time. A test root of its own on purpose: the claim is
        // about our confidence, not about anything d2host does at runtime, and folding it into the
        // d2engine module made a test-expectations file a compile input to every shipped image.
        .{ "packages/d2engine/served.zig", false, false },
        // The Pandemonium Event's decisions: when an uber boss calls a minion and which level a set
        // of keys opens. Each rule takes its rolls from the boss's seed in a fixed order, and these
        // tests pin that order, which a refactor of the engine glue could otherwise quietly change.
    }) |spec| {
        const mod_tests = b.addTest(.{
            .root_module = b.createModule(.{
                .root_source_file = b.path(spec[0]),
                .target = host,
                .optimize = optimize,
                .link_libc = true,
            }),
        });
        mod_tests.root_module.addImport("obs", obs);
        mod_tests.root_module.addImport("resp", resp);
        mod_tests.root_module.addImport("fastcall", fastcall_mod);
        mod_tests.root_module.addAnonymousImport("served_engines", .{ .root_source_file = b.path("deploy/e2e-engines.txt") });
        if (spec[1]) mod_tests.root_module.addImport("realm_infra", realm_infra);
        if (spec[2]) {
            if (b.lazyDependency("pg", .{ .target = host, .optimize = optimize })) |pg_dep| {
                mod_tests.root_module.addImport("pg", pg_dep.module("pg"));
            }
        }
        test_step.dependOn(&b.addRunArtifact(mod_tests).step);
    }

    // apps/d2gs-native (the wine-free Mach-O game server) is gone: d2linux
    // (engine/) replaced it.

    // stress-e2e — a round loop against a REAL GS (clientless's d2-realm/d2-session,
    // not FakeGS): each round spawns --clients threads that log in once and play --runs games.
    // Manual: `zig build stress-e2e -- --rounds N --clients N` against a running realm+GS.
    // Lazy: only fetches/builds clientless when this step is actually requested.
    if (b.lazyDependency("clientless", .{ .target = host, .optimize = optimize })) |clientless_dep| {
        const stress_e2e = b.addExecutable(.{
            .name = "stress-e2e",
            .root_module = b.createModule(.{
                .root_source_file = b.path("tools/stress-e2e/main.zig"),
                .target = host,
                .optimize = optimize,
                .link_libc = true,
            }),
        });
        stress_e2e.root_module.addImport("d2-realm", clientless_dep.module("d2-realm"));
        stress_e2e.root_module.addImport("d2-session", clientless_dep.module("d2-session"));
        // addInstallArtifact directly, not the installArtifact sugar: that attaches to the
        // DEFAULT install step, which every other `zig build <target>` invocation also runs —
        // this tool is lazy and CI-only, so it stays out of that.
        const install_stress_e2e = b.addInstallArtifact(stress_e2e, .{});
        const run_stress_e2e = b.addRunArtifact(stress_e2e);
        if (b.args) |args| run_stress_e2e.addArgs(args);
        const stress_e2e_step = b.step("stress-e2e", "Round-loop real-GS stress test");
        stress_e2e_step.dependOn(&install_stress_e2e.step);
        stress_e2e_step.dependOn(&run_stress_e2e.step);
    }

    // gamestress — create N games against a RUNNING realm/GS (manual: `zig build gamestress`).
    // Used to verify the empty-game reaper fix (the GS shouldn't OOM past ~8 games).
    const gamestress_mod = b.createModule(.{
        .root_source_file = b.path("tools/gamestress/main.zig"),
        .target = host,
        .optimize = optimize,
        .link_libc = true,
    });
    const realmclient = b.createModule(.{ .root_source_file = b.path("tools/e2e/realmclient.zig") });
    realmclient.addImport("libd2", libd2);
    gamestress_mod.addImport("realmclient", realmclient);
    const gamestress = b.addExecutable(.{ .name = "gamestress", .root_module = gamestress_mod });
    const run_gamestress = b.addRunArtifact(gamestress);
    b.step("gamestress", "Create N games against a running realm (reaper stress test)").dependOn(&run_gamestress.step);

    // bnftp-probe — clientless BNFTP discovery client (point it at a real bnet,
    // optionally via SOCKS5). Manual: `zig build bnftp-probe -- [opts] <host> ...`
    const probe = b.addExecutable(.{
        .name = "bnftp-probe",
        .root_module = b.createModule(.{
            .root_source_file = b.path("tools/bnftp-probe/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    probe.root_module.addImport("libd2", libd2); // the BNFTP wire, shared with realmd's server side
    b.installArtifact(probe);
    const run_probe = b.addRunArtifact(probe);
    if (b.args) |args| run_probe.addArgs(args);
    b.step("bnftp-probe", "Probe a real Battle.net server's BNFTP (optionally via SOCKS5)").dependOn(&run_probe.step);

    // checkrev-probe — clientless BNCS *version-check* client (selector 0x01): runs
    // SID_AUTH_INFO -> compute response (the same libd2.bnet the DLL uses) -> SID_AUTH_CHECK
    // against a real bnet and prints the result code. Separate from BNFTP.
    const crprobe = b.addExecutable(.{
        .name = "checkrev-probe",
        .root_module = b.createModule(.{
            .root_source_file = b.path("tools/checkrev-probe/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        }),
    });
    crprobe.root_module.addImport("libd2", libd2);
    b.installArtifact(crprobe);
    const run_crprobe = b.addRunArtifact(crprobe);
    if (b.args) |args| run_crprobe.addArgs(args);
    b.step("checkrev-probe", "Replay the BNCS version-check against a real Battle.net").dependOn(&run_crprobe.step);

    // char-forge - a .d2s of a given class and level from the game's own tables (tools/char-forge)
    {
        const realm_d2s = b.createModule(.{
            .root_source_file = b.path("apps/realmd/d2s.zig"),
            .imports = &.{.{ .name = "libd2", .module = libd2 }},
        });
        const forge_root = b.createModule(.{
            .root_source_file = b.path("tools/char-forge/main.zig"),
            .target = host,
            .optimize = optimize,
            .link_libc = true,
        });
        forge_root.addImport("libd2", libd2);
        const exe = b.addExecutable(.{ .name = "char-forge", .root_module = forge_root });
        b.step("char-forge", "build the character save writer").dependOn(&b.addInstallArtifact(exe, .{}).step);
        const forge_tests = b.addTest(.{ .root_module = b.createModule(.{
            .root_source_file = b.path("tools/char-forge/forge.zig"),
            .target = host,
            .optimize = optimize,
            .imports = &.{ .{ .name = "libd2", .module = libd2 }, .{ .name = "realm_d2s", .module = realm_d2s } },
        }) });
        test_step.dependOn(&b.addRunArtifact(forge_tests).step);
    }

    const run_realmd = b.addRunArtifact(realmd);
    run_realmd.step.dependOn(b.getInstallStep());
    if (b.args) |args| run_realmd.addArgs(args);
    const run_step = b.step("realmd", "Run the realm server");
    run_step.dependOn(&run_realmd.step);
}
