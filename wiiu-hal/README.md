# Wii U HAL

Reusable graphics, texture conversion, display routing, input, and PCM output layer. The root build embeds the original `shaders/scene.gsh` (sources `scene.vert` and `scene.frag`) and builds the NV2A/AX adapters. It does not include the original lab's unrelated sample binaries, diagnostics applications or game assets. The compiled container is an original vertex/pixel shader pair, not a commercial shader asset. See root README and NOTICE for scope and provenance. Host-only tests: `cmake -S wiiu-hal -B build-host -DHAL_HOST_TESTS=ON` from root; build and use CTest.

GX2 ownership and context-list diagnostics
-----------------------------------------
GX2 submission is restricted to the initializing CPU1 thread. The NV2A
producer remains CPU-only and queues copied data; foreign-thread HAL
render calls are rejected before any GX2 command. The owner checks WHB
context-state alignment, command-list size, suspicious zero prefixes,
and a checksum of the immutable shadow display lists. A later mismatch
stops rendering instead of submitting that list. Never flush GPU-written
shadow register storage as CPU data. Initial WHBGfxInit itself creates
and submits its contexts before HAL can inspect them.

GX2R vertex/index allocation alignment is checked; CPU-written buffers,
textures and shader programs are explicitly invalidated. Uniform slots
are aligned to 256 bytes and fenced before reuse. Resource retirement
flushes/fences the GPU; a FALSE DrawDone with no unretired submission is
accepted by comparing timestamps. WHB's TV/DRC depth buffers already use
FLOAT_R32 (0x80e); use depth-only clears for this format and keep the
normal WHB target/context ordering. A color-only NV2A clear no longer
implicitly clears depth. The Vulkan D24 capability warning is not itself
evidence that the WHB target uses D24.

Independent Cemu 2.6 Vulkan tests: lab shader 25/25 (362 stress frames
in 6014 ms), repository shader 25/25 (361 in 6001 ms). Both rejected
two CPU2 calls and completed with zero render errors. Default-main
synthetic XBE: guest thread exited normally; two actual GX2 frames and
137 owner-loop iterations during the CPU2 spin. No GPU command-buffer
error was observed in these runs. The context-list header was c0012800
and size 704 bytes, matching the context-list layout in the failure
report, not proving how the original list was damaged. No production
XBE or commercial RPX was tested. These guards cannot protect raw GX2
calls outside the HAL or prevent arbitrary CPU memory corruption.
