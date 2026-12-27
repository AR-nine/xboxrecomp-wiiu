# Wii U HAL

Reusable graphics, texture conversion, display routing, input, and PCM output layer. The root build embeds the original `shaders/scene.gsh` (sources `scene.vert` and `scene.frag`) and builds the NV2A/AX adapters. It does not include the original lab's unrelated sample binaries, diagnostics applications or game assets. The compiled container is an original vertex/pixel shader pair, not a commercial shader asset. See root README and NOTICE for scope and provenance. Host-only tests: `cmake -S wiiu-hal -B build-host -DHAL_HOST_TESTS=ON` from root; build and use CTest.
