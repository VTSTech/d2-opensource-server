# d2linux for the Raspberry Pi (arm64 host, i386 game slice).
#
# Two stages, because the game slice cannot be built on the Pi itself:
#
#   build    — a linux/386 Debian. Native i386 gcc, so no multilib and no
#              cross toolchain; the 481 game TUs compile as-is. Under binfmt
#              this runs emulated on an arm64 host, which is slow but one-time
#              and cached. This is the only stage that needs the engine source
#              and the SDL submodule.
#   runtime  — the Pi's own arch (arm64). qemu-user-static carries the i386
#              binary; the loader and the four libs it links against are copied
#              out of the builder, so there is nothing to stage by hand.
#
# The engine is configured WITHOUT a CMAKE_BUILD_TYPE on purpose (the tree needs
# the unoptimised flags) and headless: SDL_UNIX_CONSOLE_BUILD with X11/Wayland
# off, exactly what the amd64 path does for a server.
FROM --platform=linux/386 debian:bookworm-slim AS build

RUN apt-get update && apt-get install -y --no-install-recommends \
        cmake ninja-build g++ ccache git ca-certificates \
    && rm -rf /var/lib/apt/lists/*

# The engine plus its vendored SDL (git submodule — init it before building).
COPY engine/ /src/engine/
WORKDIR /src/engine

# The engine needs a vendored SDL3: the distro package is x86_64 and cannot
# enter a 32-bit link. A clone carries it as a submodule, but a checkout that
# arrived without it (no .gitmodules, or no `submodule update --init`) would
# fail configure with "needs a vendored SDL3" — so fetch the pinned release
# here instead of making the build depend on the clone being initialized.
RUN if [ ! -f external/SDL/CMakeLists.txt ]; then \
        echo "==> external/SDL missing from the build context; fetching release-3.4.18" && \
        git clone --depth 1 --branch release-3.4.18 \
            https://github.com/libsdl-org/SDL external/SDL; \
    fi

# The build dir is a BuildKit cache mount, not part of the layer: this stage is
# ~5 hours emulated, and without it a failure at TU 700 discards the whole RUN
# and starts over. With it, ninja resumes where it stopped. The binary is copied
# to a real path in the same RUN, because a cache mount is not in the image.
#
# ccache is the cross-build win. The `COPY engine/` above stamps every source
# with a fresh mtime, so ninja would otherwise recompile all ~481 TUs on each
# build even when only one changed. ccache keys on the preprocessed source +
# flags (not mtime), so unchanged TUs are cache hits. Its own cache is a second
# BuildKit mount so it survives between builds on the same host.
ENV CCACHE_DIR=/ccache
RUN --mount=type=cache,target=/src/engine/build-i386 \
    --mount=type=cache,target=/ccache \
    cmake -S . -B build-i386 -G Ninja -DD2LINUX_ARCH=i386 \
        -DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF -DSDL_WAYLAND=OFF \
        -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache \
    && cmake --build build-i386 --target d2linux \
    && cp build-i386/d2linux /d2linux

# Runtime: the Pi's own arch, carrying the i386 binary under qemu-user.
FROM debian:bookworm-slim AS runtime

RUN apt-get update && apt-get install -y --no-install-recommends \
        qemu-user-static ca-certificates \
    && rm -rf /var/lib/apt/lists/*

# Debian's qemu-user-static installs the binary as qemu-i386-static; qemu-user
# installs it as qemu-i386. Normalise to qemu-i386 so the ENTRYPOINT is the
# same on either package.
RUN if [ ! -e /usr/bin/qemu-i386 ] && [ -e /usr/bin/qemu-i386-static ]; then \
        ln -s /usr/bin/qemu-i386-static /usr/local/bin/qemu-i386; \
    fi

COPY --from=build /d2linux /d2linux

# The i386 loader and the four libraries d2linux links against. qemu -L prefixes
# the path the ELF asks for, so the loader has to sit at <sysroot>/lib/ld-linux.so.2
# (the interpreter path baked into the binary) and the libs under <sysroot>/lib,
# which is on the default search path. The loader is copied from its real path:
# /lib/ld-linux.so.2 is a symlink into the multiarch tuple, and COPY would carry
# the link rather than the ELF.
COPY --from=build /usr/lib/i386-linux-gnu/ld-linux.so.2 /i386-sysroot/lib/ld-linux.so.2
COPY --from=build /usr/lib/i386-linux-gnu/libc.so.6 /i386-sysroot/lib/libc.so.6
COPY --from=build /usr/lib/i386-linux-gnu/libm.so.6 /i386-sysroot/lib/libm.so.6
COPY --from=build /usr/lib/i386-linux-gnu/libstdc++.so.6 /i386-sysroot/lib/libstdc++.so.6
COPY --from=build /usr/lib/i386-linux-gnu/libgcc_s.so.1 /i386-sysroot/lib/libgcc_s.so.1

# The engine writes d2boot.log beside the binary; keep it in a writable place.
WORKDIR /var/lib/d2linux

ENTRYPOINT ["qemu-i386", "-L", "/i386-sysroot", "/d2linux"]
