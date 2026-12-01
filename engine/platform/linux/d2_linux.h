// d2linux - native Linux host layer (platform/linux).
//
// Shared declarations for the host skeleton. Milestone 0 (this tree): the
// host opens a window, presents an 8-bit palettized INDEX8 frame through the
// same surface/palette presentation model the game's pipeline uses, and
// streams silence through the audio path. NO game translation units are in
// this build yet - the port plan, shim inventory and milestone ladder live in
// docs/linux-port.md.
//
// Self-identification follows the PE line's d2boot convention: the banner
// names the build id so a console capture identifies the binary.
#pragma once

namespace d2linux {

struct HostOptions {
    bool smoke = false;       // --smoke: dummy drivers, a few frames, exit 0
    bool list_video = false;  // --list-video: compiled drivers + session, exit 0
    bool mpq_check = false;   // [d2linux M2 round 3] --mpq-check: open the data MPQs
    const char* game_dir = nullptr;  // --game-dir=PATH: chdir + registry seed
    int  smoke_frames = 3;
    int  window_w = 800;
    int  window_h = 600;
    bool server = false;      // [d2linux P3.4c] --server: the realm game server
    const char* server_name = "d2linux";  // --server-name=NAME (the hosted game)
    // [d2linux P3.5] the realm presence (see d2_linux_realm.h for the contract)
    const char* realm_store = "";   // --realm-store=host:port (the redis store)
    const char* realm_ip = "";      // --realm-ip=ADVERTISED-IP (never 127.0.0.1)
    int  realm_port = 4000;         // --realm-port=N (the port clients dial)
    int  realm_max_games = 25;      // --realm-max-games=N
};

// Returns false on a bad argument (usage already printed).
bool ParseArgs(int argc, char** argv, HostOptions* out);

// d2boot-style self-identification on stdout.
void PrintBanner(const HostOptions& opts);

}  // namespace d2linux
