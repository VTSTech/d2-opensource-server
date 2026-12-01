# external/

`SDL/` is a git submodule (https://github.com/libsdl-org/SDL), pinned by
`.gitmodules`. It is not vendored here.

    git submodule update --init --recursive

The build links the vendored SDL3 static library from it.
