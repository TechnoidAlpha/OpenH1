# Jolt Physics

A rigid body physics engine in C++17, by Jorrit Rouwe and contributors,
licensed under the MIT License (see `LICENSE`).

Upstream: https://github.com/jrouwe/JoltPhysics, release `v5.5.0`,
`v5.5.0.tar.gz` (GitHub's archive of the tag), SHA-256
`3dae862a32c9092fca5b17f8e5d32cd57e035d30c3145c00040f13ca58a866df`: the
release Chupathingy (github.com/ChupathingyCE/chupathingyce) vendors for
the same ragdolls.

`Jolt/` is the release's `Jolt` folder and `LICENSE` its `LICENSE`, both
unchanged. To update, replace both from a newer release.

The ragdolls use it (`display.ragdolls`: `port/linux/game/ragdolls.c`, in
the guest). The guest links no C++ runtime, so Jolt is built into the
64-bit hosts of the Linux, Windows and macOS builds, behind a small C face
(`port/linux/host/physics_jolt.cpp`, `port/linux/game/physics_jolt.h`)
that the guest reaches through host imports (`port/linux/src/jolt_host.h`,
`port/linux/host/host_jolt.c`, `jolt_imports.list`). The builds compile
the units `Jolt/Jolt.cmake` lists, with its defaults (no debug renderer,
profiler, object streams or asserts), less `Core/JobSystemThreadPool.cpp`
and `Physics/StateRecorderImpl.cpp`, which nothing uses: the C face steps
the world on the game's thread (`tools/build_common.py`, `JOLT_DIR`). The
Linux host links the C++ library it needs statically. Android and the
dedicated server leave the ragdolls out.

It uses the host's maths: it makes the poses dead bodies are drawn with on
one machine, never anything the game's simulation or another machine reads.
