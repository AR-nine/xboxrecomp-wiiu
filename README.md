# xboxrecomp-wiiu — Static Recompilation Runtime & Dual-Screen HAL for Nintendo Wii U

**Experimental, source-level porting toolkit.** xboxrecomp-wiiu is an open infrastructure project for independently authorized original Xbox software. It combines a static-recompiler-compatible CafeOS runtime with a native Wii U graphics, input and audio HAL. It does not contain commercial games, XBE images, generated title source code, game assets, proprietary soundtracks, firmware or SDK binaries.

## Native geometry ownership

The producer probes immutable MEM2 buffers before allocating a 32-byte
vertex stream. A hit requires the complete index sequence, fetch layout,
fog and all vertex bytes to match. The key only selects candidates.
The draw pins storage through the frame fence. Mutable guest addresses
never become persistent GPU pointers. The cache remains capped at 16 MiB.
Separate bounded remap tables serve world strips and cube passes.

In a single local log, compare the cumulative `gx2_resident early_hits`
with `hits` to distinguish pre-gather reuse from post-pack reuse.
`gx2_topology` measures index reuse only. The worker can capture linear
submissions as short as 32 bytes. Queries, writes to synchronization
objects and control transfers retain the ordered path. The scalar NV2A
executor remains available for unsupported draws and recorded commands.

## Two input ports and graphics telemetry

The runtime polls KPAD channels 0 through 3 alongside VPAD. A GamePad
and a supported remote, or two supported remotes without VPAD, can expose
two XID devices. Attaching OHCI controller 1 is independent of the display
mode callback. Input enumeration alone does not select split-screen output.
When VPAD is present it owns the first logical XID. The remote keeps an
independent latch for player two. In a single view its controls can also
drive player one after 350 ms of GamePad inactivity. Split view disables
mirroring. Classic, Classic Pro, Nunchuk, sideways Wii Remote and Wii U Pro
Controller use KPAD channels 0 through 3.

A guest that has configured OHCI1 with an operational HCCA receives the
port change on IRQ9. For guests that initialize only OHCI0, the runtime
waits for the first XID to acquire an address and configuration, then
exposes the second XID on port 1 of that same hub (IRQ1). A second logical
XID therefore does not imply a second active host controller. Guest software
must reset and enumerate the device. USB transfers are never fabricated.

In an ordered log, check these events in sequence.

* `xid_sources` reports VPAD presence, a hexadecimal KPAD channel mask
  (bits 0 through 3), the first available channel and its extension.
* `xid_connected hc=1` confirms the second virtual port was attached.
* `xid_input hc=1` records an input transaction on that controller.
  A neutral report still counts. Verify button changes separately.

The Cemu core contract enumerates both virtual devices, sets addresses and
configurations and checks data transfers and interrupts. It supplies simulated
reports. A physical remote and a two-player game are separate hardware tests.

The two-slot worker can freeze a consecutive linear PUT in the free
slot after the preceding job has acknowledged its snapshot. The PFB
write-combining flush publishes CPU writes. Reads of GET and other completion
state still drain the worker. `nv2a_ahead` records successful speculative
copies. Seeing `slots=3` alone only proves that both slots were used.

Static meshes have two candidate slots per MEM2 bucket and need exact
vertex and index matches for reuse. Mutable Xbox streams keep a private
snapshot until the queued draw retires. Latte fetch interprets the packed
lanes. It must never consume guest storage after the guest has reused it.

The optional native draw transport keeps ordering with guest DMA. Native
mesh, array and inline records coexist with ordinary Kelvin packets.
`pb_routes` reports cumulative counts every 60 flips. `folded_batches`
counts existing single-range and inline packets recognized after BEGIN.
`tagged_mesh` and `tagged_batches` count port records. Scalar ENDs and
remaining state writes have separate counters. Payload runs can belong to
a tagged or folded draw. Do not sum all counters to estimate draw coverage.
`pb_site` reports the first observed length for each scalar or bulk start
offset. It omits later lengths and does not identify game call sites.

For supported interleaved layouts, GX2 fetch reads packed position, colour,
normal and UV data from a frozen snapshot. Guest RAM can change before
the GPU retires the frame. A 16 MiB cache compares complete vertex and
index data, pins matching 256-byte aligned MEM2 allocations and skips
repeated GPU uploads. `gx2_resident` and `gx2_topology` report reuse.
The remaining gather, equality checks, state changes, queries and
unrecognized packets still consume CPU time.

`gx2_cost` separates the TV residual (`tv_misc_us`), rear or second view
(`drc_us`), scanout (`scan_us`) and completion (`finish_us`). These timers
measure host work. Weight each interval by its frame count.
First-use clears can share a context restore and unretained surfaces
are freed only after a successful render fence.

In Cemu run 9512 all 22,070 checks across the runtime and port passed.
The adapter contract held a 512 MiB reserve and exercised three RGBA8 mip
chains. The separate race run sampled 355 scalar and packet starts and
reported 90.45 ms/frame of NV2A work. Large static geometry is eligible
from 192 vertices onward. The arena binding fraction was 8.4% across
the race, down from 47.2% with small meshes admitted. Timings vary with
the workload and do not establish a speedup on Wii U hardware.

## Latte vertex processing

The HAL submits object-space positions and screen-space XYZRHW to
the raster vertex shader for eligible 40-byte and 80-byte arena draws.
It selects the viewport, depth range and texture coordinate scales per
draw. Point sprites carry their original centre and four UV corners.
TV and rear-camera draws read the same immutable vertices. Each camera
projects the centre and expands the corners in its own screen space.

The compact 32-byte shader accepts compatible planar UV and diffuse
normal streams. It also handles saturated color doubling and the full
specular alpha multiplier. Translucent cube reflections keep the exact
guest evaluator. Weighted skin rows, unsupported programs, projection
with guest Q, resolve and video keep their existing dedicated paths.
If the raster pair cannot load, CPU projection remains available.

Compile `wiiu-hal/shaders/kelvin_raster.vert` with `scene.frag` for
`kelvin_raster.gsh`. Define `RASTER_EXTENDED` immediately after the GLSL
version line and pair it with `kelvin_four.frag` for
`kelvin_raster_ext.gsh`. The extended group shares its vertex and fetch
programs with the existing combiner views. Rebuild the embedded header
with `python wiiu-hal/shaders/embed_matrix.py` after baking the pairs.

`gx2_stream32` separates compact draws from additional raster VS work.
`matrix_gpu`, `screen_gpu` and `sprites_gpu` count vertices in the sampled
frame. `rear_gpu` counts additional rear submissions of the same data.
`cpu_matrix_vertices` counts the remaining CPU clip projections for
recognized matrix draws only. It excludes guest math and interpreted
vertex programs. `gx2_uniforms` reports cumulative non-adjacent block
reuse and uploads. The block index compares all native float bits and
expires before any fenced ring slot can be reused.

## Voice stop, input and command submission

The APU can reissue a pending idle notification for a locked voice whose
state is already zero after 75 voice frames (50 ms). It does not release
a guest lock or change an active voice. Game-specific status repair stays
in the port.

KPAD maps both Classic models, Nunchuk and the sideways Remote into XID.
Classic L/R and ZL/ZR share the brake and accelerator axes. The Nunchuk
stick steers. A bare Remote uses a smooth roll curve with a 0.10 dead zone
and a rotated D-pad. The GamePad remains the primary controller when
present. A remote can drive the primary port without VPAD or the second
port alongside VPAD. Check physical tilt direction and button travel on
hardware.

CPU1 acknowledges ownership of each PFIFO snapshot before CPU2 can
reuse the source. An early acknowledgement avoids an OS event. Compact
triangle lists and strips can pack extended vertices into arena storage
directly. Shared fetch programs and unchanged cube bindings survive
adjacent material changes. Blended and alpha-tested 0x61 draws use the
original evaluator for reflection vectors. The auxiliary camera rejects
offscreen sprite batches and omits particles beyond 250 world units.
The latter is a DRC detail tradeoff. Validate the glass visually on Latte.

The Cemu 2.6 run 9227 passed all 16 suites (21,684 checks including the
port). The adapter reserved 512 MiB of MEM2, expanded three RGBA8 mip
chains and completed 362 stress frames (450 GX2 frames total). The game run uses a separate
profile and does not reserve that memory.

## Rear scene, command submission and validation

The 854×480 auxiliary pass clears its own colour target to a daylight
horizon. It replays eligible depth-free perspective skies and recognizes
the dual-texture 33×8 atmosphere mesh with the mode-4 vertex program.
The latter uses depth testing on TV without writing depth. Its rendered
maps remain owned through the DRC fence. The sky uses the rotation of
the rear view with depth fixed inside the clip volume. The road and
vehicles keep their ordinary depth state. A gradient remains visible
where the scene submits no matching cover. The TV remains 1280×720.

In sampled `gx2_rear` records, `sky` counts submitted sky draws and
`sky_inside` counts those with a sampled vertex inside the frustum.
`sky_maps` is a bitmask of retained source slots. These counters check
geometry and lifetime. They cannot establish pixel colour or coverage.

The single FIFO worker now signals retirement only for a registered
waiter. Compact meshes keep first-use order through shader fallback.
Complete native array and inline records skip individual method dispatch.
Immutable display lists use four slots per set for eligible triangle and
strip index buffers. Bindings, transforms and material state remain live
outside each list. Unsupported packets keep the Kelvin path.

Cemu regression 9116 passed all 16 suites (21,559 checks), including the
748 adapter checks with 512 MiB of MEM2 held back and three RGBA8 mip
chains. The isolated profiler and package builds use separate settings.

## Dual-controller output and resource lifetime

In the default runtime a valid VPAD plus a valid channel-zero KPAD can
attach a second XID device on OHCI1. The adapter looks for complementary
depth-tested 640-wide clip bands on a full-size attachment. It accepts
two 240-line views or two 224-line views within the centered aperture.
When both are present it samples the top half for TV and the bottom half
for DRC. Each output fills its target using the original split frame.
This does not reconstruct missing vertical detail or change the game's
split-screen lens. The single-player rear pass remains independent.

XID output reports on endpoint 2 and control SET_REPORT carry two
little-endian motor strengths. The bridge uses the larger value for
a short VPAD duty pattern or a WPAD pulse on the selected KPAD channel.
Remote stop deadlines are serviced during input polling. Shutdown stops
outstanding motors. The USB test checks the report payload. Hardware
feedback, controller pairing and the game's event bindings need a console.

The renderer keeps up to 256 immutable draw lists for eligible opaque
32-byte strips and triangle lists. Two four-way sets are probed per key. A list holds a private U16 index copy and the draw
command. Material, camera and vertex buffers remain live. A hash hit
requires an exact index comparison. Conflicts retain ordinary draws.
The menu and HUD final composite reuses aligned strip geometry. The
producer recycles up to 1 MiB of retired command pages independently
of fenced vertex storage. Unregistering releases the spare pages.

On the read-only disc mount up to three CPU0 workers can each
prefetch a 256 KiB archive window with an independent file position.
On U, exclusive creates and whole-file replacements use a sibling
staging file. Final close flushes it, computes CRC32 and checks the
reopened data before a same-directory rename. Failed checks leave
the previous destination in place. This protects individual files.
Shared writes and in-place edits keep NT semantics. It supplies no
multi-file transaction or guarantee against SD power loss.

Tagged 44.1 kHz stereo SSL streams can retain a private tail with
a successor of 1 to 16 segments. Bank ownership changes only after
AX accepts the period. A new source starts with a fresh phase when
the old one drained. The contract compares 16+8 and 16+12 source
banks, rejected periods and the exact output frame counts.

Cemu run 9033 passed 21,511 checks in 16 suites. The adapter held
512 MiB of MEM2, expanded three RGBA8 mip chains, ran 361 stress frames
and completed 12 teardown cycles with a queued frame. NT tests cover
12 save publications and an interrupted write. These are lifecycle
tests. Ten consecutive full races have not been measured.

## Display aperture and auxiliary view

The bundled scene shader reads the 16 floats of `MatrixBlock` in
little-endian order. The adapter identifies its program at registration
and uses that layout even when the readback probe is disabled or cannot
distinguish its white and black controls. A Cemu boot with
`gx2_quad_variant matrix_swap=1 scene_default=1` uses this fallback.
The BC texture policy still has its own hardware check. A retired swap
or a frame counter alone cannot confirm that the display is visible.

When a wide title submits a centered 640 by 448 region in a 640 by 480
frame, the final pass samples rows 24 through 695 of the 1280 by 720
target and fills the output height. This applies the vertical correction
480/448 once. The camera, depth image, textures and guest clip coordinates
stay in the same coordinate system. Full-height frames keep all 720 rows.
Check `gx2_aperture` and `gx2_hd` alongside a picture on the TV. These
records establish the chosen rectangle and attachment sizes only.

For an independent GamePad view, publish `hal_xr_rear_heading()` as two
signed 16-bit horizontal components and `hal_xr_rear_position(float[3])`
as a Y-up world position before the flip. The frame owns a copy of the
projection. A zero heading disables this view. A port can return true
from `hal_xr_aux_mirror()` to mirror the TV during menus and unavailable
poses. The second local player's view takes precedence.

The auxiliary pass uses WHB's separate 854 by 480 color and depth
attachments. The title must admit rear geometry during visibility tests.
After the TV fence, CPU1 reuses the frame's immutable texture sources and
the owned mesh arena. It identifies the common world transform, composes
the object projection or transforms packed clip positions in place, and
rebuilds depth-tested point sprites around their projected centres.
The camera uses a 90 degree horizontal lens. Cubemap targets, screen
feedback, movies and flat HUD draws are excluded. Reflective body
materials use a diffuse pass on the GamePad. The TV reflection path
retains all six faces and uses paired arithmetic for the supported basis.

An optional `hal_xr_rear_repeat()` can request one reuse of the previous
auxiliary image. The HAL checks frame continuity, attachment identity,
the display plan and extra draws. It still submits both scanouts.
`gx2_rear_hold` gives both frame IDs. In `gx2_rear`, `inside` counts
batches with at least one sampled vertex in the rear frustum, and
`body` counts the subset using the reflective material. Neither counter
measures final pixel coverage or identifies individual cars.

## Submission and audio checks

The scissor cache lives only within a surface pass. The existing shader,
blend, depth and sampler caches keep their context-change invalidations.
The hardware default selected tile mode 4 for both HD surfaces in Cemu.
Local fetch windows and dense skinned indices reduce repeat setup.
Compatible immediate quads preserve packed color for Latte vertex fetch.
`gx2_particle_layout` reports the input mask and selected path at a new
vertex high water mark. Only `packed=1` confirms this fast path.
The interpreter remains available for unsupported programs and attributes.

Port-specific mesh, array and inline records keep ordering with state and
DMA methods. CPU1 can resume a validated linear tail after a barrier.
Jumps, mutable control flow and readbacks retain explicit synchronization.
The optional static voice run callback mixes mapped PCM16 and Xbox IMA
directly into the pending stereo period on the AX worker. Other voices,
page crossings that cannot be mapped, and guest catch-up retain the
ordinary path. Voice control and completion notifications stay with the
guest driver. The SSL tail can retain up to 16 segments during a bank
handoff without changing playback rate.

Cemu run 9016 passed 21,350 checks in 16 runtime and port suites.
The adapter completed 362 stress frames with a 512 MiB MEM2 reservation,
three expanded RGBA8 mip chains, viewport and simultaneous rear draw
checks, packed particle lanes and queue barriers. The contract also
checks one retained DRC frame and the footprint of a projected sprite.
Console frame times still require hardware telemetry.

## Wide display and the CPU1 geometry path

A title that supplies a wide camera can implement the optional
`hal_xr_widescreen()` callback and return true. The HAL then draws the
640x480 guest display and its primary scene at 1280x720. Color, depth,
viewport and scissor use the same 2x horizontal and 1.5x vertical scale.
The title owns its projection. The guest addresses, pitch, clip units,
history images and Z-pass accounting retain guest dimensions. Reflection
faces and smaller post-processing targets keep their own extents. Look
for both `gx2_hd display=1` and `display=0` to verify both allocations.

The extended Latte vertex shader handles matched three-weight deformation,
normal and light calculations, reflection, fog and particle variants. The
producer blends the matrix rows in guest order. Unrecognized programs, unsupported
state and failed conversions keep the checked CPU path. Rigid reflection
programs retain the existing direction calculation. The shader loader
keeps the aligned and padded program storage required by the console.

The FIFO worker acknowledges a validated immutable snapshot once it is
safe for the guest to reuse command memory. The producer lock orders PUTs,
so a drain waits only for the last acknowledged job. GET and reference
reads still observe completion. Both compact and extended meshes can use
a provisional arena reservation. A failed preview leaves the cursor
unchanged and uses the staging path. The extended path reports
`gx2_stream80`. The frame owner still publishes completed vertex and index
ranges to GX2 and retires their memory at the frame fence.

### Validation in Cemu

The combined runtime, HAL and downstream contract suite passed 20,284
checks in 16 executables. The adapter test held 512 MiB of MEM2, checked
three expanded RGBA8 mip chains and loaded all shader groups. The GX2
stress loop completed 362 frames in 6,016 ms. Its two deliberate owner
violations were rejected. The context finished healthy with no GPU fault.
This is an emulated resource-pressure check. Retest on Espresso and Latte
before using these timings to predict console performance.

## Optional prepared BC textures

A port can register a `HalPreparedBC` callback using
`hal_gx2_set_bc_provider` before the first guest draw. The GX2 owner
requests a tightly packed RGBA8 view on a linear BC1, BC2 or BC3
upload miss. The callback must check the source data and return a
view valid until its next invocation. Leave the provider unset to
keep the standard upload policy.

A prepared base selects RGBA8 for the whole chain. Missing or
incorrectly sized lower levels use the existing BC expansion. GX2
pitches, allocation limits, DC flushes and invalidation remain in
the HAL. No SD access or source hashing by the provider occurs on
an ordinary GPU cache hit. Fully prepared entries as small as 128
bytes can reuse the existing pinned snapshot after two exact checks.
The producer samples five words, audits the full source every 16
frames and compares active render targets exactly. A write between
sampled words may be visible only at the next audit.

Cemu 2.6 run 656 passed 10,501 checks across 12 suites including a
private port fixture. The 658 adapter checks retained 512 MiB of MEM2,
tested BC1/2/3 expansion to RGBA8 and combined a prepared base level
with a short result and missing lower levels. The renderer completed
353 stress frames in 6,014 ms without a reported fault.

## Stream recovery and frame submission

The 44.1 kHz SSL producer keeps its primed state across short drains
and pause/resume. The 250 ms deadline applies at startup and producer
changes. The mixer can restart on a single bank without changing pitch.
Tests check the next 32 output frames, rejected AX submissions, notification
order and the exact 147/160 ratio.

The Kelvin walker batches incrementing uploads of transform rows,
constants, combiner registers and complete four-component attributes.
A position W still emits its vertex before later attribute writes.
Repeated U16 pairs, U32 indices, DRAW_ARRAYS and inline vertex words can
use one check of the bound Kelvin object per packet. Successful packets
commit the final register value and count all accepted words. Short DMA
budgets, malformed indices and unsupported sequences use the scalar
path, preserving the exact fault position.

Cemu 2.6 run 676 passed 10,904 checks in 14 suites including three port
fixtures. The 625 connected checks cover packet dispatch and fault
positions. The adapter passed 670 checks while holding 512 MiB of MEM2
and exercising BC1/2/3 expansion to RGBA8.

The arena prefetches only within a checked vertex batch.
Cache writebacks still complete before
publishing the frame. Streamed draws reuse matching shader stages,
lighting and blend registers until the context changes.

Within one serialized DMA walk the last 16 NV2A writes bound the region
of a raw texture or surface snapshot that needs comparison. A new walk,
nesting or lost history requires revalidation. The journal does not claim
to track CPU writes across submissions.

The final packer primes the first four input records once per 64-vertex
tile. Per-vertex prefetch cost too much in Cemu. Run 650 passed 10,460
checks in 12 suites, including the port stop fixture. With 512 MiB of
MEM2 held, the adapter verified five mip levels each for BC1, BC2 and
BC3 expanded to RGBA8.

### Matrix submission on Espresso

The matrix packer compares W to 1 in the FPU and schedules the four
clip rows before checking their results. The PPC build retains the
previous fused multiply-add order. No arena readback, additional
texture conversion or changes to the GX2 cache flush policy are needed.

Cemu 2.6 run 664 passed 10,581 checks in 13 suites including two
private port tests. The 670 adapter checks covered the adjacent float
values around unit W, signed zero, negative W and rejection of nonfinite
inputs. The test held 512 MiB of MEM2 and exercised BC1/2/3 to RGBA8.
A separate local comparison against the prior packer produced identical
bytes for 6,912 batches (224,748 vertices, both strides and all four
color modes). Console frame times require a hardware run.

## NV097 visibility reports

Kelvin binds its report DMA object at `0x01a8`. The separate color DMA
binding remains at `0x0194`. CLEAR_REPORT_VALUE, SET_ZPASS_PIXEL_COUNT_ENABLE
and GET_REPORT handle type 1. Writes use the resolved DMA base plus the
24-bit offset and check access, limits and alignment for all 16 bytes.
The completion word is published last after a release fence.

The asynchronous GX2 adapter reports a conservative clip-area estimate
for submitted draws, with a nonzero active-query fallback. It does not
read back a hardware occlusion counter. This can overestimate visibility.
Look for `nv2a_zpass` in the log. Cemu passed 10,058 checks including
nonzero DMA base, completion, reset and invalid report requests.

## Dual-texture overlay and movie profiling

Variant 27 matches the two-stage 0x21 / 0x11102 program with RGB inputs
0xc8d80000 and 0xc9d9cc39. Its source descriptor is
`wiiu-hal/shaders/kelvin_rear.json`. Run `generate_combiner.py` with this
file and an output directory, then bake the resulting pair with CafeGLSL.
The adapter uses the existing padded 256-byte program loader. The connected
test submits the 36-word quad with BC3 textures and a destination alpha mask.

`runtime_progress` includes `xmv_ff_decode_us`, `xmv_yuv_convert_us` and
`xmv_gx2_upload_us` per profiled presentation interval frame. Decoder and
conversion hooks run in the game port. The last counter covers successful
texture cache misses matching a recent conversion destination, including
cache insertion. Cache hits and unrecognized copies do not contribute.
These counters overlap existing guest and texture timings. The optional
`xr_yuv420_argb` helper processes four luma samples per word and emits
little-endian ARGB pixels for disjoint 4:2:0 planes.

## Rear-view overlay with vertex alpha

Variant 28 handles the one-stage, single-texture program with control 1,
RGB input 0x08040000 and alpha input 0x14200000. It doubles the product
of the texture and primary RGB, then saturates it. Source alpha comes
from the primary color alone. The guest can still preserve destination
alpha while blending RGB. The connected Cemu test submits this draw
immediately after the two-texture variant 27 and checks frame acceptance.
The source descriptor is `wiiu-hal/shaders/kelvin_rear_alpha.json`.

## High-memory Z-pass reports

A low-window contiguous allocation can spill above 16 MiB. On a flat
PCI report descriptor the guest can then send GET_REPORT with the upper
address bits overlapping the report type. For the observed high byte
`03`, preserve all address bits only for a live allocation made by the
low-window fallback. Pin the record until completion, retaining the DMA
limit, permission, alignment and size checks. Ordinary type-1 reports
keep their relative 24-bit offsets. The runtime test checks that writing
to `03f97000` leaves `00f97000` untouched and that reuse by an unrelated
allocation revokes the exception. The pixel count remains an estimate.

## Contiguous guest memory

Import 166 first honors the requested inclusive physical range. For valid
low-memory requests below 16 MiB, exhausted low pages trigger a compatibility
retry up to the end of Xbox RAM. The retry can exceed the caller's upper
bound. It preserves alignment, the low bound, the arena limits and ownership.
Look for `mm_contiguous_fallback` in telemetry. Callers requiring a strict
physical ceiling should use the range allocator directly. Import 171 releases
the full owned run. Adjacent free pages can satisfy one larger request.

The Cemu import contract exercises reuse, spill, double free, adjacent
pages, total exhaustion and inverted bounds with a four-page arena across
the 16 MiB boundary. All 298 import checks passed.

## Frame arena on Espresso

Each contiguous vertex and index run is written back once. For split
frames the producer uses nonblocking writebacks until the final run,
which completes the cache barrier before the frame is queued. The GX2
consumer still invalidates every used range. Arena allocations validate
alignment once and derive aligned fetch windows and index offsets.
Public mesh calls continue to check external pointers.

Dense batches of up to 32,768 vertices check two 16-bit indices with one
packed subtraction. Larger batches retain full-range checks. Unaligned
streams and odd tails retain the scalar path. Frame publication happens
outside the vertex submission timer, so compare total frame time as well.

## Bring-Up Showcase

![Car selection with real-time lighting and reflections in Cemu](docs/screenshots/select-car-bringup.png)

Kelvin pixel uniforms are packed as little-endian float words at the GX2
upload boundary. This preserves the sunlit material tint and the fractional
bloom weights when the CPU supplies big-endian floats. Vertex data still
uses the fetch shader's own byte order. The renderer unpacks the NV097
bump matrix from register order 00, 01, 11, 10.
Contracts cover independent S and T offsets and palette and lower-level changes
in rectangular Morton mip chains alongside BC1, BC2 and BC3 uploads.

### Color continuity across flips

The GX2 owner retains up to four full-size pitched color targets, keyed
by guest address, dimensions, pitch and format. A partial draw or depth
clear can load the last GPU color if the complete queued guest snapshot
still matches. A full color clear takes precedence. Guest writes and
overlapping attachments invalidate the old view. The presentation log
distinguishes allocation reuse (`rt_reused`), preserved color on partial
updates (`rt_preserved`), CPU reseeding (`rt_reseeds`) and sampling a
previous target (`rt_feedback`). The adapter contract cycles A/B/A/B
against a separate scene target and changes a single byte of the snapshot.

### Reflection maps

The three cube combiners project the interpolated direction onto its
dominant axis. Vanishing directions select the center of the negative X
face. The six separate 2D views use linear edge clamping and only LOD 0.
Ordinary 2D bindings keep their own samplers. A separate pool retains up
to twelve rendered Morton faces up to 512 by 512 pixels across flips.
A clear replaces the old contents. A partial update can reuse the previous
color when the complete guest image matches. A known face stays live
when a flip writes it without sampling it. The reflection, gloss and
lacquer shaders reserve GX2 units 4 through 9 for the faces. Material and
post-processing passes use units 0 through 3. Changing the base paint
texture therefore leaves all six face descriptors intact.

Within a frame, a complete set of GPU-backed views can be reused while
the ordered source attachments and alpha interpretation match. A write
to a cube target invalidates the set, including in-place rewrites. The
next reader makes the ordered color-to-texture transition for all faces.
Previous-frame views, guest RAM and feedback copies use the normal
per-draw validation path.

The adapter contract rewrites all six faces between draws in the same
frame, changes T0 independently, updates one face in a separate flip
without a consumer, clears depth and changes a final texel in RAM. It
also checks sampler locations in all three compiled shader containers.
`gx2_frames` reports cumulative cube draws (`cube_groups`), view reuse
(`cube_hits`), group rebinds (`cube_rebinds`) and writes retained for a
future flip (`cube_deferred`). Compare deltas over the same interval.
Context resets can require rebinding even when the views are reused.

### Points and particle sprites

NV097 POINTS accepts individual vertices, indices and inline packets.
The native GX2 point path uses the guest size in eighths of a pixel,
scaled for the host viewport. Points ignore polygon culling. The fixed
function T3 × primary color path also supports sprites with no UV array.
It builds two triangles per sprite with full image coordinates and the
original center depth, reciprocal W and blend state. The T3 combiner
can run with T0 off (0x8000) or an unused T0 enabled (0x8001).
Distance attenuation and smooth point coverage are not emulated.
The connected Cemu contract draws five cases in a single flip,
including 58 inline particles with T0 and T3 active. The first draw of
each point type is logged as `gx2_points`.

Each SET_VERTEX_DATA position commit snapshots all 16 float4 attributes.
The first 1,024 vertices fit in the original inline storage. Larger batches
grow geometrically to 65,536 vertices (16 MiB) and reuse the allocation
until shutdown. The connected contract submits 65,536 XYZW positions
across 256 DMA submissions of 256 vertices each, then draws an indexed T0
point using the restored array state. The original INLINE_ARRAY payload
limit is unchanged. `nv2a_immediate` logs new high-water marks above 1,024.

### Guest dispatch

Sealing the call table builds a two-level index. The upper address bits
select a 4 KiB executable page and the byte offset selects an entry on
that page. Single-target pages need no second allocation. Every lookup
checks the exact VA and dispatch reads live execute permissions. Kernel
tokens use a separate ordinal array. Duplicate registrations prevent sealing.

Translated calls and floating-point RAM operations reuse the function's
attached CafeOS context. Fallible host callbacks retain their own fault
boundaries. REP MOVS and STOS batch whole elements within checked RAM
pages and preserve directional overlap across physical aliases. Device
accesses and split elements stay on the bus path. Timer deadlines,
VBlank behavior and cooperative interrupt polling are unchanged.

### Vertex and DMA submission

The synchronous Kelvin walker validates the DMA aperture before reading
aligned little-endian words directly from RAM. Non-incrementing index and
inline packets keep scalar dispatch for the first and last words so method
state, telemetry and precise error positions survive batching. Other sinks
and live kernel exports keep the scalar path.

Fixed-function and programmable draws share a read-only span check for
each vertex stream. Sparse indices can skip protected pages, and a short
final attribute never reads its padding. Lowered matrix programs with
FLOAT3 positions, optional packed normals, byte colors and FLOAT2 UVs
decode validated streams in batches. Repeated indices reuse the first
packed vertex. Flat shading, constant attributes and protected holes
retain scalar handling. The GX2 packer checks exported lanes for nonfinite
values and preserves the distinct alpha rules for doubled diffuse colors.

The producer writes native vertices and indices to a frame-owned MEM2
arena. Its first allocation uses the previous frame's size plus headroom.
Growth adds a run without moving already queued geometry. The adaptive
arena limit (up to 48 MiB) and 128 MiB pending queue limit include reserved space.
The GX2 owner invalidates each populated run once. Aligned draws share a
view of up to 65,536 vertices. The producer rebases their indices during
the snapshot. A draw that cannot fit starts a fresh view. Consecutive
draws reuse slot zero while address, byte extent and stride (32, 40 or
80 bytes) match. Restoring a GX2 context or
using the portable uploader breaks this reuse. A successful completion
fence releases storage. A failed fence quarantines it until a later sync.
The portable uploader handles allocation fallback. Resolve commands
keep their little-endian layout. No guest pointers survive submission.

The presenter tries the PFIFO lock without blocking. When the DMA producer
holds the lock while waiting for queue space, the presenter can still drain
the queue. The next successful tick updates PCRTC from elapsed time and
services PVIDEO. Synchronous MMIO and explicit ticks keep their locking.

The cumulative `telemetry=gx2_arena` counters report streamed draws,
attribute bindings issued and skipped, and populated runs flushed.
Compare deltas over the same presented frames. `vtx_submit_us` includes
producer draw preparation. The presenter's `gx2_pack_us` now covers
publishing the runs without expanding compact vertices or copying meshes.

The walker batches complete incrementing Kelvin packets for program rows,
non-matrix constants, attribute offsets and formats, and XYZW positions.
A packet must fit the DMA and instruction budgets. The walker validates
the full range before updating PGRAPH and the method shadows. Partial
or unsupported packets return to scalar dispatch for precise errors.
Deferred render state uses a bit set to avoid scanning every register at END.

### Video and SIMD

The generated-C path on Espresso rounds in-range CVTPS2PI lanes using
a signed binary64 bias. Truncation, unordered inputs and overflow have separate
contract cases. A word-aligned MMX or XMM transfer within a normal page
checks access once and transfers little-endian lanes. Cross-page accesses
and devices use the original bus operations.

After generating split CafeOS C with cached contexts, run
`python tools/recomp-cafeos/fold_mmx.py <generated-directory>` before
building. This optional pass fuses a register-only CVTPS2PI, PSRAD,
PACKSSDW, PACKUSWB, PUNPCKLBW and PUNPCKLWD sequence into a two-lane
conversion. It preserves both filler fields and skips aliased registers,
variable shifts and intervening labels. Running it twice leaves the
second output unchanged. The vector contract compares the fused result
with all six reference operations, including half ties, nonfinite inputs,
nonzero fillers and shifts at and above the lane width.

The same pass recognizes two full four-pixel Q15 color conversions used
during XMV playback. It combines six byte expansions into one call and
retains the guest matrix coefficients, wrapping PMADDWD, filler bits,
optional alpha mask and final MMX/XMM register values. It does not
change guest memory accesses, timing or stream selection. The vector
contract compares 1,024 sets of register inputs with the individual
instructions. From `tools/recomp-cafeos`, run
`python -m unittest test_fold_mmx` to check matching and near misses.

To compare XMV runs, use the actual method and draw counts per video
frame from a steady section of the log. For example, run
`python tools/xr_clip_profile.py intro.xmv run1.log run2.log --commands 190 --draws 2`.
The tool sums time and presented frames across matching intervals,
including zero-progress intervals, and weights guest time by profiled
frames. Mixed loading and video intervals are excluded. The result is
specific to the chosen workload, host and emulator settings.

For linear BGRA textures GX2 selects R and B through the texture view.
An exact, tightly packed texture image can serve as the retained cache
key. A changed pixel in a reused guest buffer still forces a fresh upload.
Packed YUY2 and UYVY use one chroma calculation per pixel pair. The last
odd pixel, source padding and segmented reads are covered by the adapter
contract.

### Texture snapshots

The adapter can borrow a checked RAM span during capture. Within a
synchronous DMA walk the same Morton or compressed image can reuse an
immutable snapshot. The P8 key includes palette location and length.
When the RAM epoch changes, the adapter compares every palette entry and
mip index before reusing a P8 expansion. Segmented readers use the copying
path. A validated color attachment stays valid until the epoch changes.
The alias check still inspects newly appended draws.
On the GX2 owner thread, an address bucket narrows the search for retained
textures. Reuse across frames requires matching layout, sampler state and
all image bytes, including the tail of the last mip.

For timing comparisons, use a steady camera segment and check the matrix
vertex and offscreen pass counts per presented frame. Divide the change in
`presented` by elapsed seconds. Weight the interval means in
`runtime_progress` by `profile_frames`. DMA packet processing contributes
to `nv2a_pb_parse_us`, while `nv2a_vertex_us` includes unpacking, program
evaluation and vertex submission.

## PCM output on Wii U

The default entry point services the APU and AC97 on a CafeOS worker every
2 ms. The VP mixes mono and stereo PCM through the guest scatter/gather
table, accounting for pitch, loop bounds and the first two volume controls.
It combines these samples with SSL audio in 32-frame periods, then clamps
the sum to signed 16-bit stereo. The worker never runs inside the AX callback.

The mixer walks bit sets of active and releasing voices. It caches pitch
steps and gains, then processes packed PCM in runs of up to 32 output
frames. Each run stops at a page boundary or the end of the voice buffer.
Fractional pitch survives page changes and loop wrap. An SSL run stays
within one descriptor. Fades and bank transitions keep their
sample-accurate path. A rejected AX submission leaves the SSL cursor and
completion notifications pending for retry.

The sndcore2 app frame callback feeds two looping AX voices for TV and DRC
from a 32,768-frame queue. Each device ring holds 8,192 samples per channel.
A manual pump remains available if callback registration fails.
`telemetry=ax_output` reports callbacks, retired source frames, frames
with nonzero PCM before device gain, queue depth and underruns. These
measure AX consumption. Host output routing and speaker volume are separate.
Ports that compile the mixer with `XR_PORT_NATIVE_SFX` can supply
`xr_port_mix_sfx` for static S16 and Xbox IMA voices. The callback maps
validated guest pages during one CPU0 tick and adds to the pending AX
stereo periods before the shared clip. Returning false selects the core
mixer and requires leaving the bus untouched. DirectSound controls, VP
positions and completion notifiers stay with the guest and core. The
stereo mix omits GP effects and HRTF.

The streaming mixer crosses segment and SSL bank boundaries within one
32-frame period. It commits cursors and notifiers only after the sink
accepts the mix. SSL never stretches, loops or accelerates PCM to
compensate for a late guest update. Untagged voices keep guest pitch.
A continuous producer can opt in with `xr_apu_watch_ssl_pcm`, a live
generation callback and the native sample rate. At 44,100 Hz, the
fractional cursor advances exactly 147 frames per 160 AX frames, carrying
phase across descriptors. Only at producer startup, the first ready
bank starts a **250 ms** prefill deadline on the APU monotonic clock.
If the other bank arrives first, playback starts immediately. Otherwise
the mixer can consume the ready bank alone, so a producer waiting for
its completion can queue more audio. EOF and release bypass this wait.
Two empty banks still use the existing interrupt recovery path.
A refill or pause within the same track preserves priming and pitch phase.
The next ready bank can feed the very next 32-frame mix, even after an
AX retry. A full voice restart or a new producer starts a fresh prefill.

The deadline belongs to the voice and source generation. Waiting and
rejected AX submissions advance neither the cursor nor the guest notifier.
`XrSslPlayback.single_bank_starts` counts accepted fallbacks. The first
eight per registration log `telemetry=ssl_single_bank` with the configured
wait threshold. Rebuild callers together with the updated playback struct.
The Cemu contract covers both two-segment single-bank orders, descriptor
rewrites, an AX retry and EOF during prefill. In each case 3,528 source
frames produce 3,840 AX frames with exactly one completion.

When the successor bank contains one to eight segments, the mixer can
stage four to sixteen full 2,048-frame stereo segments in a private
128 KiB reserve. It waits for AX to accept the first period and checks
the entire span before returning the bank to the guest. This buys up to
743 ms at 44.1 kHz. If the reserve allocation or descriptor
checks fail, direct playback continues. A last packet without a successor
fades to silence over 2 ms. A refill fades back in. Other voices continue.

`xr_apu_ssl_playback` counts accepted source movement in Q16 and AX output
frames, prefill attempts, drains and reserve fills. `ssl_packets` counts DMA
completions. `ssl_starvations` includes other voices and remains separate
from AX underruns. Legacy paced, guarded and burst counters stay at zero.
The Cafe contract checks 28,224 source frames over 30,720 output frames,
pause, EOF, bank order, rejected AX submissions and immediate guest reuse
of a retired bank while its saved PCM still plays.

## Architecture

```
Independent x86 XBE / analysis              (external, not included)
             |
       xboxrecomp --cafeos-tls              (external generator + patch)
             |
      generated C + explicit native hooks  (external)
             |
   PowerPC compiled application (RPX/WUHB)
             |
   CafeOS guest ABI / NT subset / XBE loader
          |             |             |
      MEM2 RAM       NV2A subset     PCM / ADPCM
      LE access      GX2 adapter     AX adapter
                       |             |
                    TV + DRC      sndcore2/AX
                        \         /
                         VPAD/KPAD
```

The original Xbox CPU code is translated **ahead of time** to C and compiled to the Wii U's big-endian PowerPC 750CL ISA. There is no runtime x86 interpreter/JIT in this project. Xbox memory, selected kernel services and selected device behavior still have to be modeled: the project is *not* an emulator-free implementation of the entire console. GX2, AX and CafeOS are used directly for native output and platform services.

### Scope/status

| Layer | Available | Important limits |
| --- | --- | --- |
| CPU ABI, memory | checked LE scalar lvalues, 64 MiB MEM2, mirrors, SSE/MMX/x87 subset, atomic helpers, CafeOS thread-specific contexts | not a complete x86 instruction/FP/atomic-order implementation; no desktop TLS binary ABI |
| XBE / imports | checked section mapping, data-section reference and reload, BSS, entry decoding, thunk binding, initial TLS, sealed native dispatch, 158 callable kernel ordinals and 14 default-available data exports | one loaded image, no TLS callbacks, no arbitrary dynamically loaded code, no full Xbox kernel |
| Kernel / VFS | handles, events, semaphores, wait, allocation, managed guest workers, initial suspended starts, recursive mutants, alerts, cooperative DPC queue, guest IRQL and interrupt synchronization, relative timers, typed device records, bounded IRP dispatch and packet queues, page permission checks, synchronous file/directory IO, D/T/U/Z mappings | no full driver/IRP stack or physical MMU, APC or forced thread cancellation; unsupported NT options rejected |
| NV2A | ported register handlers, bounded pushbuffer walker/executor subset, decoded draw bridge, bounded CPU vertex-program evaluation, FLOAT2/inline vertices, clipped draws and channel masks, textures/BC1-3/Morton/mips, restricted exact combiners | no full PFIFO scheduler, complete shader/combiner translation, IRQ delivery or arbitrary render state support |
| Audio | stereo PCM16 queue and AX, bounded voice mix/ADPCM decode helpers, media callback interface | no complete MCPX DSP/APU model; no built-in music library implementation or title soundtrack hooks |
| Input/display | native TV + DRC, VPAD/KPAD, dual-display state, touch routing | second camera/semantic split-screen and media transport require explicit application integration; not inferred from guest data |

`XR_FULL_KERNEL` is explicitly `FALSE`; `-DXR_REQUIRE_FULL_KERNEL=ON` rejects the bundled partial core. No claim that arbitrary Xbox programs, production titles, or all commercial games boot. Real Wii U hardware testing is still needed.

### Renderer bring-up (Cemu 2.6)

The connected contracts use synthetic vertex data and BC3 blocks, covering screen-space FLOAT2, program-mode outputs, a nonzero clip origin, RGB-only writes, alpha blending, partial clears, and equivalent register-combiner expressions. The final regression passed 7,401 checks across 11 suites. In an external-title integration run the NV2A executor consumed 92 pushbuffers and 23,977 methods with zero rejected methods. The GX2 adapter accepted 126 draws, presented 21 frames containing 60 guest draws in total, dropped 23 frames due to queue pressure, and reported no render errors. These are command/fence-level observations, not proof of pixel correctness: the optional linear GX2 color-target readback remained unchanged in Cemu (four attempts, 576 sampled pixels each). No screenshot or game assets are included. Additional hardware MMIO and kernel compatibility work remains; full gameplay and real hardware are not validated.

## Repository layout

- `xboxrecomp-wiiu-core/`: CafeOS runtime, explicit guest ABI, starter and independent contracts.
- `wiiu-hal/`: portable HAL and Wii U GX2/AX adapters; original GLSL plus one compiled vertex/pixel shader container.
- `tools/recomp-cafeos/`: patch and wrapper for a compatible external xboxrecomp checkout, not a second engine distribution.
- `third_party/xboxrecomp-runtime/`: minimal open upstream headers and portable C sources required to build, with original license texts and a checksum manifest. No generated programs or model assets.
- `build_port.ps1`: Windows PowerShell/MSYS2 build driver for independent compatible source projects.

## Prerequisites

Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) and its stable [wut](https://github.com/devkitPro/wut) packages. From the devkitPro shell, use its package manager (on Windows `pacman`, on supported Linux distributions `dkp-pacman`):

```sh
pacman -Syu --needed wiiu-dev
```

Ensure CMake, Ninja and `powerpc-eabi-cmake` are on PATH. For the code generator, install Python 3 and its upstream Python requirements (including Capstone). Git is required to apply the patch. Cemu is optional for testing; no emulator binary is bundled.

## Build the runtime and contracts (no XBE required)

```sh
powerpc-eabi-cmake -S . -B build-contract -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/WiiU.cmake" \
  -DXR_CAFE_CORE_TEST=ON -DHAL_ADAPTER_CONTRACT_TEST=ON
cmake --build build-contract
```

The build defaults to the bundled minimal runtime. The current core also
requires `src/apu/apu_regs.h`. If the snapshot lacks that header, pass
`-DXBOXRECOMP_DIR=/absolute/path/to/xboxrecomp` to the configure command.
The runs below used a matching local checkout for the runtime headers
and portable sources. Keep the CafeOS core selected. If the local
nested Ninja compiler probe fails, set `-DCMAKE_C_COMPILER_FORCED=TRUE`
and the CXX equivalent for external builds. Compilation and linking
still run normally.

The RPX contracts are named `xr_*_contract.rpx` or `xr_*_subset.rpx`. Launch with Cemu, with an isolated writable SD mount. Each writes a small text report to SD. None uses protected game content; tests generate their own synthetic data. Portable HAL host tests can be configured independently via `cmake -S wiiu-hal -B build-host -DHAL_HOST_TESTS=ON` and run with `ctest --test-dir build-host --output-on-failure` after building.

## Optional AOT generator mode

Use the patch in `tools/recomp-cafeos/upstream.patch` against a compatible external xboxrecomp checkout. See [patch notes](tools/recomp-cafeos/README.md) for provenance, version limitations and commands. The new `--cafeos-tls` option emits a small header shim importing `xr_cafe_recomp_types.h` rather than native `__thread` globals. The existing desktop mode is unchanged. Generated files must be compiled using the portable header (do not reuse desktop objects).

For the included independently authored contract, run the fixture generator and the wrapper with the synthetic analysis directory:

```sh
python xboxrecomp-wiiu-core/tests/portable_codegen/make_fixture.py build-fixture
python tools/recomp-cafeos/recomp_cafeos.py /path/to/patched-xboxrecomp \
  "$(pwd)/build-fixture/fixture.xbe" --split 1 --all \
  --gen-dir "$(pwd)/build-fixture/gen" --disasm-dir "$(pwd)/build-fixture" \
  --func-id-dir "$(pwd)/build-fixture" --abi-dir "$(pwd)/build-fixture" \
  -o "$(pwd)/build-fixture/report"
```

The wrapper passes `--cafeos-tls` to upstream `tools.recomp`. Configure the optional generated-code contract with `-DXR_PORTABLE_CODEGEN_DIR=/absolute/path/to/build-fixture/gen`, then build `xr_portable_codegen_contract`. The fixture verifies direct call/RET, register aliases, endian-safe memory access, two independent thread contexts, and ELF-to-RPX conversion. It is not a title conversion pipeline or a complete recompiler distribution.

### CafeOS flag liveness

Apply [dead-flags.patch](tools/recomp-cafeos/dead-flags.patch) last in the
[generator patch sequence](tools/recomp-cafeos/README.md#block-local-flag-elimination)
and regenerate the split C sources. The pass removes overwritten integer
flag computations inside a basic block, avoids duplicate ALU memory reads
and reuses a published frame until it can change. The test suite covers
all 16 integer branch conditions, partial flag writes, join edges, MMIO
and frame publication.

A local 24,002-function build emitted 1,787,693 physical lines across
97 numbered C files, down from 1,870,670. The Cemu 2.6 regression ran
8,313 checks in 11 suites, including the regenerated portable ABI fixture.
Source size and guest frame throughput are measured separately.

## Integrating an external independent program

For compatible, independently authored or authorized source projects, specify a directory outside this repository. It must contain C/C++ sources that obey the portable generated-C ABI; alternatively it can contain a CMakeLists.txt defining a `game_recomp` STATIC or OBJECT library. The source tree must supply its own application entry point or an explicit `xr_default_program` descriptor (see `xboxrecomp-wiiu-core/include/xr_default_main.h`). The optional default entry point mounts SD, loads a supplied XBE data image, registers callback functions, starts a guest worker and keeps GX2/input/audio presentation on the owner thread. No image or app data is bundled. Unresolved imports, unsupported helper operations and hardware state are not automatically fixed.

```sh
powerpc-eabi-cmake -S . -B build-external -G Ninja \
  -DGAME_RECOMP_DIR=/path/to/independent-sources \
  -DGAME_RECOMP_EXTRA_DIR=/path/to/independent-adapter \
  -DXR_ENABLE_DEFAULT_XBE_MAIN=ON
cmake --build build-external --target xboxrecomp_wiiu_app
```

The target produces `xboxrecomp_wiiu.elf`, `.rpx` and `.wuhb`. If your application has its own `main`, omit the starter option. For CMake-based external projects, `GAME_RECOMP_ENTRY` can specify an explicit entry source. `GAME_RECOMP_EXTRA_DIR` is optional, and its adapter objects link directly into the application rather than being skipped in an archive. Use an application-specific mount root and explicit `xr_default_program` callbacks; no data is copied to SD by the build.

### Windows

From PowerShell in this repository:

```powershell
.\build_port.ps1 -UseDefaultMain
```

Without external paths it builds the included independent default-main smoke project. For a compatible external project use:

```powershell
.\build_port.ps1 -SourceDir C:\path\to\sources -ExtraSourceDir C:\path\to\adapter `
  -UseDefaultMain -BuildDir .\build-external
```

Optional `-DevkitPro` overrides the default `C:\devkitPro`. `-SkipCompilerProbe` is a workaround for the local MSYS2 probe issue only. The UTF-8 `build_port.log` captures native output and exit status; warnings do not abort the build. A nonzero native exit status does. The script does not generate source or copy XBE/game assets.

## Running on a Wii U with Aroma

The default entry point uses the application directory in
`xr_default_program.app_relative`. The following layout matches the
external `takedown_weewoou` build. Other programs supply their own
directory and XBE path.

1. Back up the existing saves and log. Copy the release WUHB into
   `sd:/wiiu/apps/takedown_weewoou/` on a writable SD card. Aroma launches
   the WUHB directly. The separate RPX is optional.
2. Place the complete, matching, authorized data tree under `game/`.
   Keep all original filenames and subdirectories. The build packages
   the application only.
3. Launch the application from the Wii U Menu under Aroma. Before
   retrying a failed launch, copy `xr-default-main.log` off the card.
   The next launch opens it for writing and truncates the previous log.

| Path relative to the app directory | Purpose |
| --- | --- |
| `takedown_weewoou.wuhb` | Aroma application |
| `game/default.xbe` | Guest executable at the root of drive D |
| `game/Data/`, `game/Graphics/`, `game/ovid/`, `game/pveh/`, `game/sound/`, `game/Tracks/` | Examples from the original data tree |
| `keys.bin` | Optional XRK1 file, if supplied for this application |
| `T/`, `U/`, `Z/` | Writable guest storage. Preserve existing files, especially profiles in `U/`. |
| `xr-default-main.log` | Generated startup and runtime diagnostics |

### Reading a black-screen startup log

The SD mount must succeed before the runtime can write a file. The
initial entry and mount attempts also go to `OSReport`. A missing or
empty file alone cannot identify an allocation failure. Check the app
directory, SD write access and free space first.

* `main.enter`, `log.open unbuffered=1` and `sd.mounted` confirm that the
  log opened. The mount line gives the actual CafeOS path. Startup
  checkpoints flush stdio and request filesystem sync where supported.
* `boot_heap` records each base heap before guest RAM, around WHB graphics
  setup and before pool selection. Frame heaps report the remaining
  interval. Expanded heaps report total free bytes and the largest
  4 KiB-aligned allocation. MEM1 can be fully assigned to WHB after
  display setup. `known=0` means the allocator did not expose reliable
  figures. In that case `gx2_pool heap_bytes=0` selects the low tier.
* `boot_alloc` records instrumented startup allocations with their byte
  counts, addresses and results. Check the last stage, any `ok=0`
  retries and the first `error=` record together. The guest still needs
  **64 MiB of contiguous MEM2**. A smaller guest address space would
  break address translation.
* `GX2Init.begin` and `GX2Init.returned` bracket WHB graphics setup.
  `GX2SwapScanBuffers.ready` confirms the first WHB swap and completion
  fence. The owner can swap an empty display while the guest starts.
  `guest_frame.presented` confirms a guest frame, which can still be a
  clear. `gx2_prepare` records the surface, queue depth and first draw
  before WHB setup and texture uploads. The first three queued frames
  and the first frame with geometry get a checkpoint. Clear-only frames
  allocate no fallback texture. Untextured draws share one immutable
  white pixel until adapter shutdown.
* `boot_scanout` records the first two post-presentation ticks and the
  completions of guest frames two and three. If two clears are followed
  by a wait, `phase=waiting_for_geometry` records polls 4, 16 and 64
  while the presentation count remains at two. Compare `elapsed_ms`,
  kernel calls and returns, VFS counts, DMA PUT and GET, and push-buffer
  counters. `ticked=0` means a busy PFIFO mutex skipped one poll.
  Equal PUT and GET with `pending=0` can occur while the guest loads data.
  `guest_last_va` is a sampled address and cannot identify a crash alone.
* Check the first three pairs of `gx2_first_draw` and `gx2_draw_retired`
  records for actual geometry. The extra per-draw waits and SD
  checkpoints stop after those three draws. Compare the executable lengths
  (`vs`, `ps`, `fetch`) with their `*_alloc` storage sizes and `*_addr`
  addresses. The scene VS, PS and fetch program use 192, 80 and 64
  bytes respectively. Each occupies a zero-padded 256-byte allocation.
  The loader flushes and invalidates the full ranges before binding.
  Draws require 64-byte vertex and 32-byte index bases and the alignment
  GX2 reports for each texture surface (`tex_align`).
* A console log showed that the legacy 32/400 pair still stalled at
  frame 3 after alignment and export fixes. `shader.clip_replaced_by_scene`
  means both legacy signatures matched and the loader selected the
  scene pair before building the fetch layout. This pair uses the
  original MatrixBlock and WHB fetch configuration. Already transformed
  clip positions receive an identity matrix.
* On the first primary presentation the renderer checks a private 64 × 64 target.
  `gx2_quad_control` reports white and black clear results, followed
  by the result for six unindexed vertices. `gx2_quad_probe` reports
  the same white rectangle using four vertices and six indices.
  Compare `linear_white` and `white` only if both `linear_valid` and
  `valid` are 1. Both controls must match and each read must return a
  full sample grid. Otherwise a failed copy could resemble a black draw.
  No diagnostic pixels reach scanout.
* The Aroma trace with 576 black samples on geometry frames 8, 32,
  64 and 128 passed both clear controls and retired the first draw.
  A retired fence confirms command completion only. Draws now set
  rasterizer, clip and polygon state explicitly after utility passes.
  If both draw paths return solid black on a verified target, the
  diagnostic retries with reversed 32-bit words in the base shader's
  MatrixBlock. Each retry starts with a verified black clear.
  `gx2_quad_variant matrix_swap=1 scene_default=0` means both retries
  produced solid white. With `scene_default=1` the adapter uses the
  bundled shader's byte order without a verified white result. The original
  `gx2_quad_probe` values describe the baseline. Check the later
  `gx2_probe_result` samples and the TV for actual game output.
  Lighting blocks and pixel constants are unchanged.
* The next Aroma trace still showed black for both matrix orders.
  Float streams now request 8-in-32 endian conversion explicitly.
  Target binds restore the full AA mask and disable alpha-to-coverage.
  The private `gx2_quad_coverage` draws isolate two more variables.
  Read `white` only with `valid=1` and `ones_white` with `ones_valid=1`.
  The first uses the SET logic operation to write white wherever a
  fragment reaches the color buffer. The second uses normal COPY with a
  texture view selecting constant one for RGBA, retaining vertex tint.
  White in both tests with a black baseline implicates texture sampling.
  No coverage points upstream of sampled color or to disabled writes.
  Neither test changes the guest texture or the scanout image.
* The next hardware capture returned zero lit samples even with SET
  and constant-one texture channels. The HAL now restores default GX2
  state and disables stream-out when restoring a view after utility
  passes. It rebinds color, depth, viewport and scissor afterwards.
  `gx2_quad_position` tests the same 192-byte scene vertex program
  with only POS0 redirected from the matrix result R0 to input R1.
  This keeps the original shader mode, fetch, ALU and termination.
  Only the exact bundled program qualifies. Two verified black baseline
  draws and two verified white retries are needed for `enabled=1`.
  The override applies only to identity matrices on this shader.
  Invalid readback leaves the original program active. Check the
  subsequent game probes at frames 32, 64 and 128 separately.
* The subsequent Aroma run had no lit samples with R1 either. The
  private `gx2_native_probe` now exports a constant center point with
  POS0=(0,0,0,1), point size 32 and SET color logic. This isolates position
  data while still executing fetch and the shader pair. Treat `center_lit`
  as meaningful only if `center_valid=1`. The renderer also explicitly
  disables stencil for this non-stenciled path.
  A second test loads the same embedded scene program with WHB's GFD
  metadata and fetch generator, then publishes padded copies of its
  three programs. `loaded=1` means it was available. Only two complete
  white results after verified black baselines enable that group
  (`enabled=1`) for subsequent base draws. This leaves other shader
  groups untouched. Confirm game output separately at frames 32 and 64.
* A later hardware run returned `center_valid=1 center_lit=0` and
  both WHB scene draws stayed black. Default entry now starts with an
  independent TV and GamePad check before NV2A or guest execution.
  Two RGB triangles appear for about 0.8 seconds. The first hardware
  run had 0 lit samples on the left and 84 on the right on both views.
  Only the right draw explicitly restored the target after readback.
  Now both use the restored context. The left relies on the automatic
  restore after copying and the right repeats the bind explicitly.
  Both snapshots and diagnostic copies restore color, depth, viewport,
  scissor and binding caches. The private quad now runs once even if
  the first presentation contains only a clear. It creates the same
  white pixel later reused by untextured draws.
  Both use a standalone register-mode shader pair, XY and RGBA floats,
  no textures, no uniform blocks, and no indices.
  In `gx2_triangle phase=end`, `retired=1` means the diagnostic completed.
  Interpret left/right lit counts only for views with `tv_valid=1` or
  `drc_valid=1` (black clear and complete readback). The scanout
  check is excluded from guest presentation counters. If the probe
  stalls, save the SD log and create an empty `skip-triangle.txt` next to
  `xr-default-main.log` on the SD card to bypass it on the next boot.
* The next Aroma capture confirmed 84 lit samples on each half of both
  displays. The indexed and linear scene probes each returned 576 white
  samples with swapped MatrixBlock words. The first guest draw then
  stalled after its state fence (42 vertices, 42 indices, 256 x 256 BC3).
  This identifies the submission, not the cause of the stall.
  When both matrix retries succeed, `gx2_upload_policy bc_to_rgba=1`
  expands BC1, BC2 and BC3 directly into pitched RGBA8 surface storage
  on cache misses. This costs more texture memory. Guest cache keys and
  mip levels are preserved. Unverified readback keeps native BC uploads.
  For the affected draw check `gx2_first_draw` for `fmt=1a` and pitch
  in pixels, then look for `gx2_draw_retired n=1` and later frame probes.
* The first diagnostic draw fences the state setup once before issuing
  the draw. A timeout in `phase=geometry_state` precedes the draw command.
  If `gx2_state_retired frame=3` appears followed by a timeout in
  `phase=geometry`, the GPU processed the state submission but did not
  retire the draw. Keep the complete SD log for diagnosis.
* During startup, pair each `gx2_prepare` with `gx2_present_result`
  for submissions 1–8, 16, 32, 63–68 and every eighth submission from
  72 through 224. The latter records the
  surface, draw count, errors and GX2 fault code after presentation.
  The first geometry submission is logged even if it comes later.
  At submissions 63–68, `gx2_released` follows frame cleanup. During
  loading, `gx2_loading_draw` identifies the first submission of each
  guest texture format below 32 and its GX2 format. This marker precedes
  the draw and does not prove GPU completion.
* `gx2_probe_result` samples the TV target on geometry frames 8, 32,
  64 and 128, stopping when samples differ. A black first frame can
  occur during a fade. `readable=0` means the copy could not be verified.
  A successful fence alone does not establish that pixels are visible.

* On a delayed fence, `gx2_fence_wait` records the phase and the submitted
  and retired timestamps before one extra wait for the same submission.
  `gx2_fence` reports the result. If `recovered=0`, the owner stops
  presenting and keeps in-flight buffers until process exit. For
  `error=gx2_context_or_fence` with `reason=3`, include the last draw
  number and fence phase when reporting a console failure.
* `AvSendTVEncoderOption` (ordinal 2, option `0x0F`) returns zero in the
  output word for progressive display field parity. It leaves the selected
  display mode unchanged. Unknown encoder options still fail explicitly.
* For the first `PsCreateSystemThreadEx` (ordinal 255), `child.group.begin`
  follows argument validation. `child.stack_tls.begin`, `child.host.begin`
  and `child.wait_ready` mark guest stack setup, host thread creation and
  the wait for attachment. `child.attached` and a successful
  `kernel_return ordinal=255 dispatched=1 eax=00000000` confirm completion.
  These records can appear on either side of the initial display swap.

### Optional Wii U LAN diagnostics

On a trusted private LAN, run `python tools/xr_lan.py 192.168.1.20`
on the PC, replacing the example with its current LAN IPv4 address.
Place that address alone in a plain ASCII `debug-ip.txt` beside the WUHB
in the app's SD directory. Remove the file to disable the sender.
Only RFC 1918 addresses and 127.0.0.1 for local Cemu testing are accepted.
Allow inbound UDP 44052 from the console on the private network if needed.

The receiver writes to the log without mirroring each pulse to stdout by
default. Use `--echo` only with a terminal that drains output continuously.
Restart existing receiver processes to load this change. There is no frame
limit. The sender retries socket creation after 250 ms and replaces the
socket after eight consecutive failed sends. The pulse includes `reopens`
(successful socket recoveries) and `backlog` (queued packets). UDP delivery
is best effort. Check the SD log if packets stop during otherwise normal play.

The console sends unencrypted diagnostic records including guest addresses
and file paths. It accepts no commands. A separate worker drains a bounded
queue and sends `lan_alive` once a second with the latest frame, main-loop
phase and guest address. Compare `loops` (main loop iterations), `audio`
(completed APU/AC97/AX updates), `io` (SD log activity) and `uptime_s`
(seconds since the sender started) across consecutive pulses. The
`pcm_count`, `trace_snapshot`, `heartbeat_lock` and `heartbeat_record`
phases separate audio counters, ICALL trace reads, log acquisition and
formatting. Periodic heartbeat snapshots skip a busy trace or log to avoid
waiting on a guest thread. Final snapshots still take both locks
in sequence. A stationary
frame count with continuing pulses
means the network worker is alive. Missing pulses can also mean packet loss
or network failure. Compare the receiver's sequence gaps and sender counters
with the SD log, which also covers startup before network logging begins.
The receiver appends to `xr-lan.log` and locks onto the first sender until
Ctrl+C. Use `--output PATH` or `--seconds N` to change capture settings.

The raw `\Device\Harddisk0\partition0` device shares one SD file descriptor
across compatible concurrent opens to avoid CafeOS EBUSY. Each independent
open keeps its own position and access rights. Seek and transfer are
serialized, and the last close releases the descriptor. Successful reuse
logs `partition0_io phase=reuse`. Only a confirmed missing file allows exclusive
creation. If the SD device reports an I/O error, keep the existing image
and look for `telemetry=partition0_io` with the operation, host `errno` and
guest status. A successful later asset open means execution continued.

The unbuffered SD log keeps bounded tracing on a partition0 open. Each
OHCI, AC97, APU and NVNet device logs its first two routine register
writes. Dedicated fault and device events retain their own limits.
Allocation tracing ends at the initial swap. The display owner requests
filesystem sync at the startup checkpoints above and on early heartbeats
while fewer than four guest frames have appeared in the first ten
seconds. After startup the usual interval is five seconds. Check the
system log for flush or sync failures. A hard reset can still lose the
tail of the file.

### GPU memory budgets

The adapter selects a tier once at registration using the smaller of
reported free MEM2 and its largest aligned block. Values are ceilings
for optional storage, allocated on demand.

| Effective MEM2 | Retained textures | Vertex and index arena | Seed snapshots | Display slots | Cube faces |
| --- | ---: | ---: | ---: | ---: | ---: |
| At least 512 MiB | 48 MiB | 48 MiB | 8 MiB | 4 | 12 |
| 256 to under 512 MiB | 24 MiB | 24 MiB | 4 MiB | 4 | 6 |
| Under 256 MiB or unknown | 12 MiB | 12 MiB | 2 MiB | 3 | 6 |

Arena allocation retries with less spare capacity down to the aligned
payload, then falls back to individual mesh uploads. Texture and
offscreen allocation can retry after the GPU retires unused cache
entries. Active targets keep their guest dimensions. CPU-written
geometry, texture levels and shaders are flushed before GPU consumption.
GPU-only surfaces use the GX2 color-to-texture barrier.

The Cemu 2.6 adapter contract holds up to 512 MiB in the default heap
while exercising the renderer. It first reserves and then releases a
contiguous 256 MiB safety margin. The report records `mem2_held_mib`.
This stress fixture is excluded from release builds. Emulation does
not validate physical SD persistence or Espresso cache behavior.

## Verification

### Native indexed draws on CPU1

Ports may define `xr_port_native_draws()` and return true to opt into
`XR_NATIVE_MESH_TAG` records. This format carries a primitive, count,
inline U16 indices and a checked trailer within the original reservation.
It bypasses creation and decoding of the individual Kelvin draw methods.
The worker validates the full record before reading the indices. It uses
the same surface and material state and the same GX2 submitter as other
commands. A valid mesh in fixed-function state uses ordered method replay.
The counter `gx2_direct submitted` counts native submissions, including
when the source mesh comes from the second FIFO slot. Unmodified ports
do not recognize this private tag.

A producer can submit a triangle list or strip as one contiguous draw
on subchannel zero. The wire layout keeps the usual BEGIN, up to three
non-incrementing U16 pair runs, optional final U32 index and END. This
lets a port replace a guest draw writer while retaining the original
ring offsets, fences, surface ordering and scalar fallback.

The CPU1 worker recognizes complete draws of 3 to 1,022 indices with
programmable vertices. It computes bounds, a first-use list and dense
indices together. The GX2 path gathers each referenced vertex once into
the frame arena. Interleaved attributes share a single byte offset.
Fetch selects color order and the vertex shader handles compatible
projection and lighting. Rigid cube reflection directions stay on CPU.
The HAL rebases dense U16 pairs directly only when the committed slice
matches the producer's reservation.

Incomplete packets, branch targets inside calls, larger meshes and
other methods keep the ordered walker. Unsupported shader inputs keep
the checked vertex evaluator. An error at END is reported once with
the correct word count and shadow registers. The guest never calls
GX2 from its own thread.

`telemetry=gx2_indexed` appears on the first fused draw and every
65,536 such draws. Counters are cumulative. `indices` counts references,
`unique` counts distinct vertices within each draw and `arena` counts
direct packed-stream reservations filled successfully. These counters
measure work submitted and cannot establish image quality or GPU time.

Cemu run 730 passed 745 connected checks and 670 adapter checks.
The adapter held 512 MiB of MEM2 and expanded three RGBA8 mip chains.
Its 450 GX2 frames ended with a healthy context and zero faults.
The connected tests cover truncated packets, reserved bits, odd tails,
repeated indices and the equivalent packed vertex stream. The framebuffer
probe was unreadable in Cemu, so these checks do not verify the final image.

### CPU1 push-buffer worker

Default-main keeps Xbox threads on CPU2 and audio on CPU0. A joinable
CPU1 worker handles 32-bit USER PUT writes, including the PFIFO walk,
vertex packing and texture snapshots. Only the presenter calls GX2.
Startup falls back to inline execution if the worker cannot start.

Two slots alternate. For linear Kelvin packets of 64 bytes to 2 MiB the
worker validates a private copy before returning control to the guest.
The guest can overwrite command words then. Referenced vertex and texture
storage must remain valid until the device fence, as on asynchronous DMA
hardware. GET advances on successful execution only. Register reads,
control writes and memory teardown drain pending work. Branches, class
changes, semaphores, reports and blits retain ordered execution with
the submitting thread waiting. The adapter keeps the resulting immutable
frame alive through GX2 retirement.

`telemetry=nv2a_worker` reports the CPU, cumulative PUTs, early releases
(`snapshots`), slot mask and elapsed worker time after release
(`post_ack_us`). That last value is potential overlap. It does not measure
time saved. With parallel submission, `guest_us` is the residual interval
outside PFIFO work and cannot measure total CPU2 utilization.

The guest thread keeps its precise last function address in its own
CPU context. Heartbeat readers receive a snapshot every 128 targets,
at a memory fault and on detach. A fault report uses the exact local
address. Allow for up to 127 pending entries per thread in a heartbeat.

Cemu run 716 passed 11,553 checks across 15 runtime and integration
suites. The worker stress case used both slots on CPU1, overwrote
the original commands after 32 early releases and ran one ordered
branch submission. The adapter passed 670 checks with 512 MiB of MEM2
reserved, including three forced RGBA8 mip chains. These tests cover
submission and memory lifetime. Inspect moving reflections on Latte
to check the final image.

### GX2 vertex submission on Espresso

Compatible indexed draws use a 32-byte guest-order snapshot instead of
the expanded 80-byte matrix record. The fetch program selects RGBA from
D3DCOLOR with `GX2_COMP_MAP(2,1,0,3)` and uses identity selection for
RGBA and the four CMP bytes. The producer writes unique records directly
to the uncommitted tail of the GX2 arena. Validation failure leaves the
cursor unchanged. The draw commits the compacted size and final indices
before the existing frame flush. A detached staging allocation remains
available when there is insufficient contiguous space. The `kelvin_stream.vert`
reconstructs signed 11/11/10 normals, applies the UV offsets and evaluates
clip position, directional lighting and fog. Cube materials (`0x61`)
use the CPU lighting evaluator for diffuse color and all three reflection
coordinates before the GX2 matrix transform. This keeps the same six faces
and sampling resolution. The CPU still prepares the
four clip rows using the draw target and viewport. The vertex shader
exports signed W and leaves perspective division to GX2.

The shader uses an aligned 256-byte uniform block in Latte word order.
The immutable fetch views share the existing combiner pixel shaders.
The stream path requires checked RAM and a recognized material. If loading
fails, or the draw uses an unsupported layout, projection or texel-space
coordinates, the previous evaluator remains available. The packed
vertices stay in the same fenced arena as the index data.

`telemetry=gx2_stream32` samples one frame in 60 with matrix work. Its
`vertices` and `cpu_matrix_vertices` count the two paths separately.
The counters describe submitted geometry and do not measure GPU time.
Regenerate the embedding from the baked shader pairs with
`python wiiu-hal/shaders/embed_matrix.py`.

Cemu run 696 passed 678 connected checks, including raw record offsets,
BGRA selection, signed CMP extremes, shader alignment and block size.
The adapter also passed 670 checks with 512 MiB held. In the first twelve
race samples of run 697, 851,937 of 875,119 matrix vertices used the new
shader. This is a submission count. Verify the image and timings on Latte
before drawing conclusions about console performance.

For the fallback, the producer packs CPU-transformed positions, colors and UVs into immutable MEM2 runs. The matrix path selects the stride and common color mode per draw. It checks the exported words while writing them, so it never scans the destination again for NaNs. It preserves validation of doubled colors, signed W, cube direction and exported fog. A 512 KiB fetch window reuses the attribute binding across compatible draws. Overflow runs grow to 4 MiB subject to the existing frame budget and fragmentation retries.

Each used run still gets a producer DCFlushRange before publication and an attribute invalidation on the GX2 owner before use. These operations were already grouped by run. The change can reduce their count on overflow frames. The vtx_submit_us counter measures END work after vertex decoding and texture snapshots, excluding later cache publication and presenter work. Compare it on the same hardware and scene. The adapter suite adds 16 matrix checks, including mixed W and nonfinite values in exported and ignored lanes. The Cemu regression passed 9,728 checks across 11 suites (551 adapter checks).


A physical Wii U with the 192/80 shader pair completed all 12 startup
checkpoints through submission 128. Each of the four TV readbacks
returned 576 black samples. The log ended after geometry frame 128
without a reported fence timeout.

The experimental 32/80 direct XYZW pair passed Cemu but timed out on
the console after `gx2_state_retired frame=3`. Timestamp 22 did not
retire and execution never reached the reference quad. The build now
restores the 192/80 shader and fetch configuration used in the earlier
hardware test. Pixel visibility still requires console verification.

A later console log ended at the second clear with eight completed
push buffers, no rejection and no third-frame submission. The additional
startup samples distinguish progress between presentations. In Cemu,
kernel calls rose from 590 to 1,355 while DMA PUT and GET both stayed
at `026bf120`. The release build subsequently presented 229 frames in
20.353 seconds and opened `cri_rw30.xmv` with no dropped frames or
renderer errors. The control readbacks remained invalid in Cemu.
All 9,522 checks passed in 11 suites, including the post-clear snapshots.

The restored configuration passed 9,520 checks across 11 Cemu suites.
The WUHB presented 230 frames in 20.302 seconds and reached
`cri_rw30.xmv` without dropped frames or renderer errors. Both clear
controls failed on the emulator, so the pixel results are inconclusive.

### Earlier shader replacement tests

Cemu 2.6 passed 9,517 checks in 11 suites with the external clip
shader input. The repository's native scene input also passed the
428-check adapter contract. Both fixtures reserved 512 MiB. They
check the loaded shader pair, zero padding, surface alignment,
30 additional shader groups and the single pre-draw state fence.

The release WUHB reached the opening video with 166 presentations
in 10.146 seconds. Frame 3 submitted 42 vertices and 42 indices with
a 256 × 256 BC3 texture. Cemu retired the state setup and the first
three draws.

### Earlier race test before the shader replacement

A separate instrumented game run reserved 512 MiB before pool selection.
Cemu reported no reliable MEM2 budget, so the adapter used the low tier
with 12 MiB each for textures and the vertex arena. The game opened
`crash1.rws` successfully. The counter advanced from 959 to 1,069
presentations in the 17.249 seconds following the first `ident0.awd`
heartbeat. The full run accepted 25,297,671 NV2A methods and 2,529
push buffers with zero rejections, dropped frames or renderer errors.
The release package excludes the input and heap pressure fixtures.

Cemu reported a host XAudio2 device enumeration error. These tests
cover emulation only. On a physical Wii U, check for
`gx2_draw_retired n=1 frame=3` after the 42-index draw, followed by
the next two completions. A successful Cemu run cannot establish the
cause of a hardware fence timeout.

Previous independent Cemu regression: 575/575 core/NT/device/services/XBE/vector checks; a separate actual generated-C contract passed 15/15. These are historical results from the source modules, not a claim of arbitrary program compatibility. See `TESTING.md` for this cleaned repository's separate build and runtime results.

The cleaned publication candidate independently passed **607/607 checks** in Cemu 2.6, including the adapter and generated-code fixtures. See [TESTING.md](TESTING.md) for details and limitations.

## Licensing and contributions

New universal glue is prepared under MIT, with upstream MIT copyright notices preserved. The NV2A extraction retains its original LGPL notices and the upstream LGPL-2.1 license text; review `NOTICE.md` and `third_party/xboxrecomp-runtime/NOTICE`. Do not assume that the entire tree is MIT. When distributing binaries, review all applicable third-party terms and provide the relevant source/material needed for compliance. Only the original diagnostic GLSL/GSH is packaged; no sample shader with unclear redistribution terms is included. Review provenance and rights before publication. Contributions should be original or appropriately licensed and must not include commercial game assets, extracted code, credentials, firmware, or proprietary SDK components.

Developer XRK1 fixtures for independently authored homebrew can be generated
with `python tools/make_dev_keys.py "X:\wiiu\apps\xboxrecomp\keys.bin"` (the
directory must exist). The script generates six XRK1 records (636 bytes):
five random nonzero records and ordinal 355 (XePublicKeyData), a 284-byte
RSA1 public-only test key matching the existing independent RSA/SHA-1
contract (2048-bit modulus, exponent 65537). No actual console keys,
private key or signing capability are included. It refuses to overwrite
existing files unless `--force` is explicit. The fixed public test record
is not a production trust anchor. Run `python tools/test_make_dev_keys.py -v`
to check the generator and matching signature vector. See the core README
for the XRK1 specification and cooperative DPC
limitations. The current independent Cemu regression passes 1960/1960 checks; this is
not verification of a production-title boot.
Default-profile import audit: **142/147** registered subsets; **0 missing functions**, five optional external XRK1 data exports. Read-only Cemu preflight agrees with the CSV; it does not execute guest code. With the six-record developer fixture, a synthetic data-only XBE carrying the same 147 ordinal IDs binds 147/147 imports in Cemu 2.6 (zero missing). The independent import/crypto contract also passes 231/231 checks.

Added bounded guest FPU snapshots, cooperative HAL shutdown callbacks, exclusive GPU RAM reservation, strict standard RSA verification and DES/EDE3 CBC, and returning-handler SEH subsets. See core README for exact limits; bounded IRP dispatch, device packet queues and checked page permissions are now implemented. Contiguous runs can survive allocator recreation within the same MEM2 mapping; automatic image relaunch, a physical MMU and full driver compatibility remain absent.


The default starter now writes live, flushed bring-up telemetry to
`xr-default-main.log`: ICALL and kernel thunk progress, VFS calls, untranslated
instructions, NV2A methods/push-buffer walks, and AX PCM frames. It emits
bounded first-occurrence events, periodic heartbeats and a final snapshot.
The managed entry uses checked CafeOS slots 10/11 and a non-executable
guest return sentinel below the TLS area. See the core README for exact
counter semantics, stack and logging limits. A synthetic default-main
smoke ran successfully in Cemu with a live heartbeat and normal exit.

The kernel initialization update adds bounded NT reserve/commit/decommit
and top-down allocations, canonical guest critical-section addresses,
low-byte BOOLEAN shutdown registration handling, and root-level virtual
firmware termination. The first 20 kernel errors include pre-call
registers and stack arguments; NtAllocateVirtualMemory also reports
the initial base and size when readable. See the core README for limits.
Cemu 2.6 independent regression: **2094/2094**; original synthetic
default-main smoke exited normally. This does not claim title compatibility.

The native-path and MXCSR update adds the 201 object-directory export,
native drive aliases and read/write sharing checks, current-thread
pseudo-handle duplication, virtual AV queries, orderly worker draining,
and opt-in MXCSR lowering. It also reports failed pointer-returning
allocations and supports bounded contiguous-allocation cache hints.
See the core README and tools/recomp-cafeos/mxcsr.patch for limits.
Eight independent Cemu 2.6 suites passed **2269/2269**; the original
default-main smoke also exited normally. No production-title boot
was verified in this update.

Backup-intent directory opens (NtOpenFile/NtCreateFile) now lazily
materialize writable mount roots; the virtual EEPROM profile provides
factory AV and game-region DWORDs 0x103/0x104. Cemu 2.6 regression:
**2536/2536**, including 1661 kernel-data checks. The independent
default-main smoke exited normally. Registered ordinal counts are unchanged.

Image-backed DOS symbolic links now accept read-only ANSI_STRING inputs
and explicit bounded D/T/U/Z mappings without host links or alias chains.
See the core README for mount restrictions and fallback semantics.
Cemu 2.6 independent regression: **2674/2674**, including 275 XBE
checks; the independent default-main smoke exited normally.

NtCreateFile now supports explicit directory CREATE/OPEN_IF on writable
mounts with real directory handles and FILE_CREATED/FILE_OPENED results.
Kernel error telemetry captures arg0 through arg8. Cemu 2.6 regression:
**3065/3065**, including 2052 kernel-data checks. The independent
default-main smoke exited normally.

The shared NT file-open option mask now accepts Xbox free-space query
(0x4000) and additional local compatibility hints. The directory create
with 0x4021 and subsequent volume query pass in Cemu 2.6. Independent
regression: **3403/3403**; the default-main smoke exited normally.

The regular-file NtCreateFile subset now supports all six dispositions,
including exclusive create, open-if without truncation, and checked
overwrite/supersede on writable mounts. SYSTEM/HIDDEN are accepted
compatibility attribute bits. Cemu 2.6 regression: **4407/4407**;
the independent default-main smoke exited normally.

Native Harddisk0 partition0 now opens a lazily provisioned 4 KiB
virtual image with a BRFR marker and upstream-compatible LBA 4 table.
FATX dollar-prefixed names remain legal; missing child opens preserve
NAME_NOT_FOUND, and the virtual EEPROM profile includes 0x0A.
Cemu 2.6 independent regression: **4756/4756** (3743 kernel-data checks).
See the core README for the virtual image and compatibility limits.
The independent default-main smoke reached guest_thread=started and exit=0.

Default-main now pins its owner to CPU1 and guest workers to CPU2.
Heartbeat/final include guest_last_va, separately from the thunk-capable
ICALL trace. Partition0 sequential IO, exact counts, file position and
EOF were verified. Cemu 2.6 regression: **4885/4885**; the synthetic
2.3-second busy-loop smoke kept the owner running at about 60 FPS and
exited normally. See the core README for diagnostic limitations.

Guest stacks now use dedicated allocations with software-enforced guard
pages; native worker stacks have separate canary red zones and SP checks.
Standalone diagnostics can trace ICALL, kernel and file I/O activity
after opening partition0. The default SD entry keeps bounded tracing. Cemu 2.6 independent regression:
**4957/4957**. The synthetic smoke read 512/512 bytes, recorded all 26
repeated thunk entries/returns, advanced 138 frames during guest spin and
exited normally. See the core README for protection and trace limitations.

GX2 HAL now enforces CPU1 ownership, resource alignment and explicit
cache invalidation/fences, plus immutable WHB context display-list checks.
Default-main logs real GX2 submission counts, context addresses and fault
codes (1=TV, 2=DRC list changed, 3=GPU fence). Independent Cemu 2.6 Vulkan
stress: 25/25 for each shader variant, 362 and 361 frames over six seconds;
no PM4 parser error. The independent XBE also exited normally. See the HAL
README for depth format, timestamp fallback and diagnostic limitations.

CafeOS generated memory now uses checked typed bus loads/stores via the
third optional generator patch (memory-access.patch); REP transfers
are checked per element. Memory faults unwind to the translated entry
as STATUS_ACCESS_VIOLATION and produce flushed mem_fault telemetry.
Regenerate CafeOS C sources before building with the new memory ABI.
Cemu 2.6 independent regression: **5699/5699**; the three-function
generated fixture and default-main NV2A BOOT_0 probe passed. The actual
partition0 layout matches upstream and no existing image was rewritten.
See the core README for device, legacy-pointer and mapping limitations.

XBE TLS now follows the native negative-index convention: FS:[4] marks the
end of the TLS block, KTHREAD.TlsData names its first pointer slot, and
each worker gets its own initialized template and zero-fill. The requested
PsCreateSystemThreadEx TlsDataSize includes that slot. Independent Cemu 2.6
regression: **5876/5876** across nine suites; default-main TLS worker/parent
probes passed, with 9 accepted NV2A commands and a normal exit. See the core
README for scope and limits.

Guest stacks now reserve an additional RW page above the logical Xbox top
while retaining both guard pages and native TLS indexing. Memory-fault logs
include a checked ESP word and validity flag. The bus also supports explicit
AC97/OHCI/NIC backend bindings; default-main still has only the NV2A subset
attached, so absent devices fault rather than pretend to work. Independent
Cemu 2.6 regression: **5913/5913** across nine suites.

KeTickCount (156) is live from initialization, updated each default-main
loop and on checked reads, with coherent LE atomic snapshots and zero
skipped on ULONG wrap. HalDiskCachePartitionCount (40) reports the upstream
retail count of 3 logical cache partitions. Other retail metadata keeps
valid zero fields. Independent Cemu 2.6 regression: **5944/5944** across
nine suites.

NV2A now accepts width-aware LE MMIO across the 16 MiB aperture, including
PRAMDAC/PFIFO byte accesses, W1C lane masks, live PTIMER and approximate
PCRTC polling. USER DMA_PUT can invoke the bounded single-channel linear
RAM DMA subset with validated PRAMIN descriptors. Unknown registers use
private shadow storage, not full hardware behavior. Cemu 2.6 independent
regression: **6072/6072** across ten suites.

NV2A PFB WBC (FD100410) self-clears the flush trigger (bit 16) while
preserving other written bits. HalReadWritePCISpace (46) provides a
checked virtual bus 1/device 0 PCI configuration image without a
bound port bus. Optional wbinvd.patch adds a CafeOS memory fence.
Independent Cemu 2.6 regression: **6093/6093** across ten suites,
including the regenerated WBINVD fixture. PCI configuration storage
does not emulate AGP mappings or real hardware writes.


MmMapIoSpace (177) / MmUnmapIoSpace (183) now manage VA-only MMIO aliases
outside RAM and preserve the native MmClaimGpuInstanceMemory (168)
reservation. The same checked bus handles direct and aliased registers,
including PFB WBC and USER DMA_PUT. Independent Cemu 2.6 regression:
**6140/6140** across ten suites. Optional devices still require backends;
see the core README for supported physical windows and protection flags.


Physical USER DMA bootstrap now accepts 28-bit RAM end pointers backed by
a pinned guest allocation, including initial zero GET without a DMA
descriptor. Doorbell, PFB WBC and spin-wait telemetry explain blocked and
rejected submissions. The independent Cemu 2.6 regression passed
**6169/6169** across ten suites; a physical USER stream presented one
frame with GET=PUT, 9 accepted methods and a normal exit.

### Autonomous Cemu 2.6 bring-up regression

Four successful external-program build/run iterations advanced the initial
160-word DMA submission from 5 to 34 accepted methods (12 to 53 words
walked before rejection). DMA bindings now defer aperture checks to use,
bounded PCI unified-RAM DMA is supported, and Kelvin XF context and
provisional boolean 0x16BC state are retained. The independent contract
regression passed **7146/7146** across eleven suites, with 942 NV2A checks.
The external runtime still rejects Kelvin method 0x1D80 (parameter 1);
no complete pushbuffer or presented frame was observed in this run.
See the core README for the rendering subset restrictions.

### Six-iteration Kelvin bring-up

Cemu 2.6 regressions passed 7178/7178 checks across eleven suites.
The first real 160-word DMA stream completed (physical GET=PUT), and
the guest proceeded into the next submission. Accepted NV2A methods
increased from 34 to 270; the second stream reached word 216 before
rejecting Kelvin 0x036C with parameter 0xFFFFFFFF (stencil read mask).
The last run had one accepted and one rejected stream, zero presented
frames and zero unimplemented instructions. New state includes Z
compression, bounded XF program/constants, NV04 pattern, current
vertex attributes, transform-mode selection and line/polygon settings.
Programmable rendering, native compressed depth readback and nonfilled
primitive rendering are not implemented. See the core README for contracts.

### Eight-iteration second-buffer bring-up

Cemu 2.6 passed **7240/7240** checks across eleven suites. The external
program advanced from 270 to 700 accepted NV2A methods and from one to
eight fully executed DMA streams, with zero rejected or unknown methods.
The second stream completed all 857 words (GET=PUT=0x026BEFE4).
Stencil/alpha byte masks, swath width, stipple, two-sided lighting and
the two-bit Z/stencil occlusion selector are retained. Combined clear
updates a bounded logical Z24S8 stencil plane and forwards depth clear
to GX2; packed RAM readback and stencil-enabled rasterization remain
unsupported. GPU IRQ delivery at blocking guest waits runs the connected
ISR on the guest worker, preserving registers and IRQL; it is not
asynchronous instruction-level preemption.

The final game run returned STATUS_SUCCESS from KeWaitForSingleObject,
completed 577 kernel calls, and ended on a protected guest memory write
fault (VA 0xF2DD6000, size 4). No guest frame was presented; no PCM
frames were submitted. There were 11 VFS opens (10 successful, one
invalid path) and no observed successful optical-disc data-file opens.
The runtime shut down with exit=1, not a native Cemu access violation.
### Eight-iteration WC, device and kernel bring-up

Cemu 2.6: **7320/7320** contract checks across eleven suites, up from
7240. The 64 MiB WC aperture 0xF0000000 maps the same physical RAM and
page permissions as 0x80000000; no host cache-mode or native tiling
semantics are claimed. Runtime now initializes two disconnected OHCI
root hubs, MCPX APU control registers and a bounded VP configuration
subset. USB TD execution, APU voice playback and DSP execution remain
unimplemented. Undocumented VP configuration words at 0x2A0–0x2B0
are stored with explicit unmodeled-effect telemetry.

The kernel accepts MEM_NOZERO as a hint (fresh pages remain zeroed),
allows nested workers after natural root return, resolves the current
thread pseudo-handle and imported object-type addresses, and handles
the XDK DOS-device namespace root -3.

The final game heartbeat at 6200 ms reported 18440 ICALLs, 1511 kernel
calls, 12 VFS opens (11 successful and one missing optional update
metadata file), 700 accepted NV2A methods, 8 completed pushbuffers,
zero rejected NV2A methods, zero unimplemented instructions, 358
host-loop frames, zero guest frames presented and zero PCM frames.
The earlier WC and APU VP faults are gone. The next guarded fault is
an AC97 MMIO read at 0xFEC0012C, guest VA 0x002FE478. A secondary
guest worker remained active until the 10-second Cemu harness stop.
Cemu reported OSExitThread holding mutexes; no GPU command-buffer
error or native access violation was observed in the final log.
No code generator changes were needed in this cycle.


## AC97 bring-up cycle (Cemu 2.6)

Seven complete build/regression/game iterations, with all three core
source trees synchronized. Contract checks increased from 7320 to 7370
(11/11 suites). The AC97 mixer and checked PCM descriptor DMA now route
through MEM2 and AX; codec-ready/warm-reset/semaphore behavior, the MCPX
digital DMA bank at 0x170 and vector 6 interrupt status are modeled.
KDPC accepts the physical RAM alias while guarding the low virtual
page; guest-owned recursive critical sections are released at worker exit.
KeInitializeInterrupt marshals KIRQL and ShareVector as bytes.
VP voice-list activation, initial envelopes and pause state are ported;
reserved zero configuration resets are accepted with bounded diagnostics.
APU voice rendering, DSP execution, compressed digital audio and variable
sample rates are not implemented.

The final game heartbeat at 6186 ms: 18923 ICALLs, 1920 kernel calls,
13 VFS opens (12 successful), 700 accepted NV2A commands, 8 completed
pushbuffers, 0 unsupported NV2A methods, 0 unimplemented instructions,
359 host-loop frames, 0 guest frames presented and 4096 PCM frames.
First successful D: access: D:\Sound\DSP\B3XboxFx.bin; NtReadFile returned
success. Guest audio worker last observed at MmGetPhysicalAddress
(ordinal 173); no repeated APU poll threshold or new guarded memory
fault was logged. Both final runs reached the same stage without
material forward progress, so the cycle stopped as requested.
No native GPU command-buffer error, exception or OSExitThread
holding-mutexes warning in the final Cemu log. No code generator changes.

## DSP bring-up cycle (Cemu 2.6)

Five complete build/regression/game iterations (44–48), 7393/7393
contract checks in all eleven suites; synchronized three core trees.
NV1BA0_PIO_FREE at 0xFE820010 is FIFO capacity (0x80), not the frame
counter. Monotonic scheduled VP/GP and EP periods run at 1500 and 187.5 Hz.
GP scratch command 2/3 loads checked 24-bit state words through GPSADDR
scatter/gather entries into the GP X window, then clears the doorbell.
This is not DSP instruction execution or effects/audio rendering.
Two real guest state loads (2529 and 604 words) completed.
The backend handles zero VTXBUF_VALIDATE and triangulates ordered quads;
an inline quad with GX2 draw/present is covered by the connected contract.

Final game heartbeat (6215 ms): 48603 ICALL, 8844 kernel calls,
15 VFS opens (13 successful), 1059 NV2A methods accepted, 8 completed
pushbuffers, 2027 rejected/retried pushbuffers after the latched error,
0 unknown methods, 0 unimplemented instructions, 359 host-loop frames,
0 guest frames presented, 4096 PCM frames.
Successful D: opens: D:\Sound\DSP\B3XboxFx.bin and D:\Data\Global.txd.
The final two runs rejected END (0x17FC=0) at word 466 of the same
pushbuffer, with identical accepted count. Detailed deferred-state
diagnostics show a 2F position, inline attributes 0/1/2, partial matrix,
nonzero viewport origin, transform mode 6 and DXT5 texture state;
the current renderer explicitly rejects this state. Stopped per
the repeated-blocker rule without silently bypassing render validation.
No new guarded memory fault or native GPU command-buffer error and
no code generator changes. Cemu uses the isolated portable test profile;
last_run.log and per-iteration logs are retained in the build workspace.

### Offline Ethernet and queued presentation bring-up (2026-12-28)

The MCPX NVNet device exposes the 64 KiB register window with byte/word/dword
access, ring configuration, W1C status and a disconnected MDIO PHY. It does
not transmit real packets or implement descriptor DMA. The GX2 adapter uses
a bounded FIFO (64 frames / 64 MiB) instead of replacing the pending frame;
overflow is observable rather than blocking the guest while it holds GPU locks.
The first Cemu run after these changes recorded 65 presented frames, 189 draws,
zero dropped frames, 136 completed pushbuffers and 36288 accepted NV2A methods
with zero rejected methods. 7430/7430 contract checks passed. The void
RtlLeaveCriticalSection import guards invalid ownership without unlocking
another thread's mutex; a guarded-leave diagnostic remains visible.
Immediate file I/O now completes an optional referenced event after the IOSB;
a non-null APC routine remains unsupported. Memory statistics and the offline
factory MAC have fixed-size outputs, and the partition0 detailed trace is bounded
while heartbeat and unique VFS diagnostics remain active. 7487/7487 checks passed
across eleven Cemu suites. These checks do not constitute visual confirmation
of a game menu or functional online networking.

Follow-up: independent U/V wrap, mirror and edge-clamp addressing now map to
GX2 sampler modes. Read-only depth tests with stencil disabled may retain the
NV2A early-occlusion selector without demanding native early-test scheduling.
Both changes passed 7487/7487 checks (11 suites each). In the final 25-second
Cemu launch (last heartbeat at 21241 ms), the runtime reached 156 presented
frames, 619 submitted/presented draws, 91318 accepted NV2A methods, 318 completed
pushbuffers, zero NV2A/pushbuffer rejections, zero dropped GX2 frames and zero
render errors. It opened 54 VFS paths/operations (including the frontend and
XMV video resources). The presentation count continued increasing during the
video-loading phase, but slowly; frame readback was unavailable (four attempts),
so visible menu/video content and full playback correctness remain unverified.
PCM output count was 4096 and did not establish sound playback correctness.
The guest did not exit or fault, and no code generator change was needed.
Guarded critical-section leaves still occur, and full EEPROM read and an AV
query remain unsupported. Standard missing-file/EOF statuses are not bypassed.
Reports: build workspace autonomous-cycle/reports/iteration-54 through 57,
including extended runs; last_run.log contains the last extended run.

### Hardware video overlay and PCM streaming

PVIDEO uses the upstream NV2A register layout: BUFFER at 0x8700, STOP
at 0x8704, BASE0/1 at 0x8900/04 and LIMIT0/1 at 0x8908/0c (relative to
0xFD000000). The supported YUY2 overlay path validates RAM spans, handles
both banks, converts limited-range BT.601 YUY2 to RGBA8 with fixed-point
nearest sampling, and queues owned textures for presentation on the GX2
owner thread. Color-key composition and retention of the underlying 3D
image outside the overlay are not implemented. `pvideo_frames` counts
successfully presented overlay frames, not guest register writes.

The bounded APU persistent SSL subset submits mono/stereo S16 PCM slices
from guest RAM to AX and updates the DMA cursor, notifier and cooperative
interrupt only after successful submission. DSP processing and arbitrary
voice formats remain incomplete. Guest XDK code owns XMEDIAPACKET status;
this implementation does not synthesize packet completion statuses.

Cemu 2.6 regression: 7529/7529 checks for PVIDEO, followed by 7574/7574
checks for the PCM SSL path (11 suites each). Synthetic connected tests
present both overlay banks. In the final isolated 45-second game launch
(last heartbeat at 41227 ms), the runtime presented 160 frames and 627
draws, completed 326 pushbuffers and accepted 92078 NV2A methods, with
zero GPU rejections, dropped frames, render errors or memory faults.
The XMV file opened successfully, but the log recorded only 16 PVIDEO
initialization writes, no BUFFER submission and zero overlay frames.
Two real SSL bank completions were recorded and PCM count rose to 8576.
Framebuffer readback was unavailable; visible video, playback rate and
complete audio synchronization are not established by this run.
Reports: build workspace autonomous-cycle/reports/iteration-58 and 59,
including extended logs. No code generator changes were required.

### Kelvin packed-video textures and independent host input

Stage-0 linear YUY2 (0x24) and UYVY (0x25) use the portable BT.601
texel decoder, respect the packed 4:2:2 row pitch and snapshot guest rows
into owned RGBA8 textures. Bounds are checked before DMA and expansion.
Linear 0x12/0x24/0x25 UVs are converted from texel to normalized coordinates.
The first drawn texture format is logged with width, height and pitch;
`yuv_draws_presented` counts successfully presented textured GX2 draws.
The connected test executes both packed formats with padded source rows,
checks known synthetic colors and verifies successful GX2 presentation.

VPAD/KPAD reads now share a mutex-protected, 4 ms rate-limited cache.
`hal_input_read_buttons` refreshes on demand and consumes a separate A/Start
edge latch; it does not wait for GX2 presentation. The embedded Xbox XDK
XInput path still requires guest USB/XID transport: the existing OHCI
subset has no connected guest USB devices or descriptor execution. The
host latch is not wired to an XInput guest function, and skipping the film
with a controller is not yet established. The generated C uses Release
-O2 without LTO already. The observed 0x00367BC0 calls KeInsertQueueDpc;
it is not established as a codec hot loop and no generator changes were made.

Cemu 2.6: 7598/7598 contract checks, eleven suites, zero unexpected Cemu
errors. In the isolated 45 s game run (last heartbeat 41280 ms), 160 frames,
627 draws, 92078 accepted NV2A methods, 326 completed pushbuffers, zero
rejections/dropped frames/render errors/memory faults. After opening XMV,
the first newly observed texture format was 0x12 (640x480, pitch 2560),
not 0x24/0x25; zero YUV draws and PVIDEO frames were observed. PCM counter
8576 and final VFS path englis30.xmv. No speed improvement was established;
framebuffer readback remained unavailable. Reports: autonomous-cycle/
reports/iteration-60 and iteration-60-extended, with last_run.log holding
the final extended run.

### Xbox XID input over MCPX OHCI

The default entry attaches one virtual Xbox Controller S to USB0 port 0.
The OHCI subset handles bounded non-isochronous ED/TD traversal, control
SETUP/data/status, USB and XID descriptors, configuration/address,
GET_REPORT/capabilities, periodic interrupt IN and completion writeback.
DMA buffers may span two physical pages and are validated against guest RAM;
resident low-page buffers are reached through the physical mirror, not CPU
virtual NULL. Fixed image/kernel DMA pages are not reclaimable allocations.
Rumble OUT payloads are accepted but no native motor output is implemented.
The VXID input callback constructs little-endian reports from VPAD or a
compatible KPAD using the existing A/Start edge latch, D-pad, face buttons,
shoulders, triggers and signed stick axes. VPAD/Pro triggers are digital;
Classic analog trigger values are retained. The guest still controls when
it consumes input; no synthetic or automatic button press is inserted.

The RGBA upload path retains meaningful A8 alpha and handles LIN_X8R8G8B8
(0x1e) as opaque. For LIN_A8R8G8B8 (0x12), opacity is forced only when blend
and alpha test are disabled and guest alpha writes are masked. Sampled RGB
and A=0 counts are available in kelvin_linear telemetry. Contract tests
exercise real GX2 draws, the XID device and configuration descriptors,
SET_ADDRESS, XID descriptor, interrupt distribution, done-head/IRQ and
synthetic A/Start/stick values including in the physical low-page buffer.

Cemu 2.6: 7670/7670 checks, eleven suites in both iterations 61 and 62.
In the final isolated 45-second launch (last heartbeat 41256 ms), the guest
completed enumeration at address 1 with one port reset, one configuration,
8 logged neutral input reports (logging is capped), and no ordinal 175 pin
errors or memory faults. One correctly reported short-data underrun (CC=9)
occurred during the oversized configuration descriptor request; enumeration
continued. USB IRQ execution exposed untranslated CLI/STI (9976 calls),
which remain a code-generator/interrupt-semantics task. No physical button
press or menu/race control was verified in the isolated profile.
The XMV linear texture samples initially had zero RGB, later 699/1200 and
317/1200 nonblack pixels; all sampled alpha bytes were nonzero. This does
not establish visible video because framebuffer readback remained unavailable.
Final counts: 159 presented frames, 625 draws, 91888 NV2A methods, 324
pushbuffers, zero GPU rejects/drops/render errors, 8576 PCM samples and 54
VFS operations. See autonomous-cycle/reports/iteration-61 and iteration-62
(including extended log); last_run.log contains the final run.

### Cooperative guest interrupt enable (CLI/STI)

CafeOS code generation lowers CLI/STI to per-thread EFLAGS.IF updates, a
compiler fence and the runtime interrupt-enable API. Pending IRQs and DPCs
are deferred while IF is clear; STI (and an enabling POPFD) re-evaluates pending
levels subject to IRQL and ISR/DPC guards. This is cooperative delivery, not
host interrupt masking or cycle-accurate x86 STI interrupt-shadow emulation.
See tools/recomp-cafeos/cli-sti.patch and test_cli_sti_codegen.py.

Cemu 2.6 contract regression: 7679/7679 checks across all eleven suites,
including CLI deferral, STI delivery and POPFD restoration. Python codegen:
3/3 tests. The complete local CafeOS regeneration translated 24002/24002
functions, with 97 source chunks and zero translation failures; CLI/STI are
no longer unimplemented in the emitted code. Other statically unsupported
mnemonics are not covered by this change.

The isolated Cemu 2.6 game run (45 seconds, final guest heartbeat 41180 ms)
reached the XMV stream: 971154 ICALLs, 46600 kernel calls, 54 VFS operations,
159 presented frames, 625 draws, 91888 NV2A methods, 324 pushbuffers and
8576 PCM samples. No unimplemented-instruction events (previously 9976),
no memory faults, no GPU rejects/drops/render errors. USB enumeration and
8 capped neutral XID reports still succeed; the same oversized descriptor
short-data completion and the same six pre-existing kernel status errors
remain. Real A/Start presses, menu entry and framebuffer visibility were not
verified. The six status errors and XMV decode speed are not fixed by CLI/STI.
The game RPX/WUHB built successfully and were tested using an isolated Cemu
profile; the default user profile SD copy was denied by filesystem permissions.

### Guest RAM and decoder throughput

Each attached guest CPU context keeps the base addresses of RAM and the
page-permission array. Rebuild every consumer of `CPUContext` with the same
header. Aligned 8/16/32/64-bit accesses to ordinary low and physical RAM
load the current permission byte with acquire ordering. Only default and
read/write pages qualify. The cold out-of-line bus helpers check page zero,
mirrors, WC mappings, kernel data, other permissions, unaligned accesses
and MMIO, including NV2A and APU registers.

For large generated programs, let the compiler share the scalar load
and store helpers within each translation unit. Forcing both helpers
inline at every call site can substantially increase RPX code size
and relocation work. A port can compile just the generated units with
`-Os` and keep speed optimizations on native routines. Validate the
uncompressed code section and launch on hardware as well as in Cemu.

The vector contract checks all 256 protection bytes, permission changes
after attachment, aliasing, byte order, a page split and separate MMIO
callbacks. On PowerPC the aligned 32-bit path uses `lwbrx` and `stwbrx`.
The address and permission checks still precede the memory instruction.
Generated functions cache their thread's CPU context locally. Normal ICALL
telemetry stops taking the logging lock after the initial trace budget.
The optional sampled scope profiler is address-independent.

The scalar-path regression passed 10,308 checks in 12 Cemu suites,
including 151 in the vector contract. All 37 host codegen tests passed.

#### Earlier decoder baseline

Cemu 2.6 passed 7,721 checks across 11 suites, including scalar access and
P8 paletted textures. All three cached-context tests passed. P8 texture
support was required by the subsequent game bring-up (palette expansion,
no blanket acceptance of unknown methods).

Isolated Cemu comparison (presented counter deltas during XMV, not main-loop
FPS): baseline 7 frames / 29.010 s = 0.241 FPS; final uninstrumented build
27 frames / 30.027 s = 0.899 FPS (~3.73x). At the last heartbeat within 30 s
from start, presented increased from 157 to 184. Sampled inclusive profiling
identified 002CD892 as the largest of the measured scopes (132000 calls,
2066 samples, ~93 us/sample, ~12.3 s extrapolated inclusive time); this is not
an exclusive-time measurement. The final run reached 46243 ms, 184 presented,
693 draws, 98068 NV2A methods, 374 pushbuffers, 1477491 ICALLs and 54 VFS
operations, with zero GPU rejects/drops/render errors and zero unimplemented
instructions. A new APU MMIO write fault at FE820128 (guest VA 002FA4CC)
occurred in both profiled and uninstrumented runs; video presentation then
stopped advancing. Full-speed playback or menu entry is not yet established.
Framebuffer readback remained unavailable. Reports: perf-p8-profile.log,
perf-p8-final.log, perf-p8-regression.log in the local autonomous-cycle/reports
folder. The final RPX/WUHB were rebuilt and exercised in an isolated profile;
copying to the default user Cemu SD was denied by filesystem permissions.

### MCPX VP stop/release and XMV bring-up

Upstream method 0x0128 is VOICE_OFF, not a passive mixer register. The VP
clears ACTIVE in the guest descriptor, stops its stream, validates and writes
the notifier, and queues an idle FE trap without overwriting another pending
trap. RELEASE initializes guest envelope counters, pauses while locked or
paused and advances to stop. This remains a timing/state subset, not a full
DSP or envelope audio mixer. Undocumented configuration methods in 0100..0fff
are shadowed and uniquely logged; malformed known methods still fail.

Cemu 2.6 contract regression: 7736/7736 then 7749/7749, all 11 suites.
Commits f5129a2 and 8afb489; three source trees hash-matched.

| Run | Last heartbeat ms | Presented | Draws | NV2A methods | Pushbuffers |
|---|---:|---:|---:|---:|---:|
| iteration-67.log | 61342 | 308 | 1289 | 148660 | 623 |
| iteration-67-extended.log | 146479 | 376 | 1406 | 160124 | 759 |
| iteration-68.log | 86429 | 325 | 1315 | 151308 | 657 |
| iteration-68-extended.log | 175502 | 409 | 1491 | 167850 | 825 |

The first two XMV clips completed and the third (`Titles30.xmv`) opened.
No VP MMIO fault at FE820128, no unimplemented instructions, no GPU rejects
or dropped frames were observed in these runs. Menu entry was not verified.
The final run reported 4992104 ICALLs, 190639 kernel calls, 57 VFS operations and 13056 AX samples.

A nonfatal 2 MiB VM reserve returned STATUS_NO_MEMORY: 441 free pages,
428 largest free run, 370 uncommitted reserved pages. The identity-mapped
physical/VA arena cannot safely provide a larger reservation. Correcting
this needs a separate reservation/physical mapping design and ABI/codegen
audit, not a fabricated success. Titles XMV throughput remains slow, so
future bring-up should also optimize generated decoder hot paths.

Build and regression ran using the isolated Cemu profile under the local
autonomous-cycle directory. Reports and binaries remain local, uncommitted.

### Indexed inline draws and flat shading

Indexed inline vertex streams now retain explicit indices with bounds checks. Triangle fan is triangulated; strips retain ordering and repeated indices. Programmable flat shading expands primitives with first/last provoking color and preserves strip winding. Vertex program failures identify the precise failing operation in telemetry. Cemu 2.6: 7755/7755 checks across 11 suites.


#### Cemu menu-stage verification (iteration 69)

The previous live report rejected the vertex-program batch at BEGIN_END
(primitive 6, 1280 inline words, 256 synthesized sequential indices).
Triangle strips were already routed to GX2; the programmable flat-color
restriction was removed without skipping the vertex program. Explicit
inline indices are now independently validated, and fans are triangulated.
The contract executes indexed inline strips with repeated indices and fans,
including varying flat colors and both provoking-vertex conventions.

| Heartbeat (ms) | Last VFS path | Presented | NV2A accepted | NV2A rejected | PB accepted |
|---:|---|---:|---:|---:|---:|
| 60429 | D:/tracks/_femain.rws | 321 | 208752 | 0 | 649 |
| 61445 | D:/tracks/_FEMain.xmv | 323 | 218034 | 0 | 653 |
| 74551 | D:/tracks/_FEMain.xmv | 336 | 277925 | 0 | 681 |

At the final heartbeat, 1790 draws were presented; no GX2 rejects, drops,
render errors, unsupported NV2A methods, pushbuffer rejects, memory faults,
or unimplemented instructions were reported. 59 VFS calls, 2280938 ICALLs,
97513 kernel calls, and 13056 AX samples. Cemu reported an audio-device
enumeration warning and the earlier nonfatal 2 MiB guest VM reserve failure
still occurred; neither blocked this run. Framebuffer readback is not
available under this Cemu profile, and the fully interactive menu has not
been visually verified. The menu background movie was reached.

A local-only input fixture issued normal XID A/Start reports after the
title movie opened; the fixture was removed from HAL sources and the
normal RPX/WUHB was rebuilt and restored to the isolated SD card. No game
content or code was changed. The run recorded in last_run.log is the input
fixture run, not a separate visual test of the restored normal artifact.
Cemu 2.6 contract regression: 7755/7755 checks, 11/11 suites (6720d48).
The report and artifacts remain local.


### NV097 blend state and non-indexed profile UI draws

All five ordinary NV097 equations (ADD, SUB, REV_SUB, MIN, MAX) and factors
ZERO/ONE, 0300..0308 and 8001..8004 are translated to GX2, with separate alpha
lane conversion, ARGB blend constant, and unscaled MIN/MAX. Invalid equation
8009 is rejected; signed equations F005/F006 are not emulated as unsigned.
The command queue snapshots blend state per draw, rather than applying the
previous hardcoded alpha blend. Non-indexed inline strips and fans use the
existing checked sequential-index generation; a 76-vertex / 380-word strip
with REV_SUB and destination ONE is exercised by the connected contract.
Cemu 2.6 regression: 7817/7817 checks, 11/11 suites.


#### Profile UI verification in Cemu (runs 70 and 71)

The real guest emitted the exact previously rejected batch:
    telemetry=nv2a_blend_draw eq=800b sf=0302 df=0001 prim=6 vertices=76

Both game runs passed this draw and continued presenting. Run 71 used normal
XID Start/A pulses to attempt a test-name entry/confirmation, with no guest
code or game-content edits. It did not create any new file in the isolated
UDATA/4541005b directory (only the three existing metadata/image files).
Profile-save completion and visual correctness remain unverified; no new
VFS failure or GPU/memory/codegen blocker was observed in these runs.

| Run | Last heartbeat ms | Presented | Draws presented | NV2A accepted | PB accepted | VFS calls |
|---|---:|---:|---:|---:|---:|---:|
| 70 | 160725 | 400 | 3877 | 705895 | 815 | 63 |
| 71 | 179685 | 406 | 4615 | 810281 | 827 | 63 |

Both: zero NV2A rejects, unsupported methods, PB rejects, GX2 rejects,
drops, render errors, guest memory faults, or unimplemented instructions.
Run 71: 4883248 ICALLs, 214098 kernel calls, 13056 AX samples, last VFS
path u:/ with STATUS_SUCCESS. The older 2 MiB VM reserve failure and
Cemu XAudio device enumeration warning persist; the directory scan's
STATUS_NO_MORE_FILES is expected. Framebuffer readback remains unavailable
in this Cemu profile.

Cemu 2.6: 7817/7817 contract checks, 11/11 suites (b6335eb).
Test input fixture was removed after each build, the original HAL input
source restored byte-for-byte, and the normal RPX/WUHB rebuilt and copied
back to the isolated SD. last_run.log contains run 71 with test input.
User's primary Cemu profile and saves were not modified.

### Save-game ABI and font/mesh draw compatibility

The save-game requests in the bring-up trace used CreateOptions 0x22 and
OpenOptions 0x4021, both already in the allowed mask. Xbox's 0x4000 is the
free-space-query hint; backup intent is 0x800000. NtCreateFile now validates
an optional nonnegative LE64 AllocationSize (a reservation hint, not an EOF
change; no FAT preallocation, matching upstream). NtOpenFile accepts DELETE
access and FILE_SHARE_DELETE separately from READ/WRITE, enforces sharing
conflicts, and denies mutating access to the CD mount. A synthetic save-game
fixture verifies creation, write, nontruncating reopen, DELETE-only directory
open and share conflict with the reported call shapes.

Kelvin now expands A8, L8, A8Y8, A4R4G4B4, A1R5G5B5 and R5G6B5 and their
linear twins to RGBA8 via the upstream texel decoder, preserving alpha,
linear pitch and Morton order. Linear UVs are normalized as for existing
linear textures; the existing GX2 alpha test retains the actual compare/ref.
FLOAT2/3 fixed transforms expand positions to homogeneous FLOAT4 before
perspective division, preserving accompanying attributes. Connected GX2
contracts exercise programmable FLOAT3, normals, diffuse and UV, indexed
inline geometry, alpha-test and the above font formats plus BC1/BC2. This is
not a complete RenderWare fixed-function lighting or shader implementation.

Reject telemetry is emitted at the method boundary for 0x17FC BEGIN/END,
including early context failures, with full state irrespective of trace mode.
The first rejected method also bypasses the unique-event limit. The connected
contract verifies the flushed END rejection record with tracing disabled.
Framebuffer readback is unavailable in the contract Cemu profile; actual
keyboard glyph appearance, successful profile save and menu transition need
interactive verification. Primary user saves are not modified by fixtures.

Cemu 2.6 regression 73: **7979/7979 checks**, 11/11 suites; zero unexpected Cemu errors. Save-game fixture and trace-disabled draw rejection record verified.

### Dynamic textures, volume capacity and cooperative CS polling

The fresh profile trace had zero NV2A/PB rejects, but the main game stalled
at 404 presented frames with approximately 246k kernel calls/s near
RtlEnter/LeaveCriticalSection and KeDelayExecutionThread. The tested changes
are runtime-wide, not title patches. A per-host-thread streak of 1000 outer
critical-section releases without a producer flip or blocking wait now
sleeps for 100 us **after** releasing the native mutex and registry lock;
no sleep occurs while another guest CS is held. Contention, real blocking
waits, and producer flips reset the streak. `runtime_progress` reports
`cs_poll_yields` and the texture cache counters; the first eight yields
also log the relevant guest address.

The previous GX2 adapter did not actually cache by guest address: it
snapshotted and uploaded on every draw. The new bounded, frame-local cache
compares guest offset, layout and sampler state, then a 16-sample fingerprint
and exact snapshot bytes. A sparse change at an unsampled byte still forces
a new upload. Old uploads remain valid until a GPU fence or bounded cache
eviction; no reuse across frames. Guest clip/viewport and color masks are
reset after every draw. The adapter contract draws four times at one texture
offset, changing an interior unsampled byte between draws; it verifies two
uploads, two hits, one refresh, four draws presented and no render errors.

NtQueryVolumeInformationFile supports classes 3 (24-byte size information)
and 7 (32-byte full size information) in Xbox LE format with 512-byte sectors
and 32 sectors per allocation unit. Real statvfs totals/free space are
respected; 8 GiB virtual capacity is used only when geometry is unavailable
or empty, never to override known zero free space. The isolated U: test
reports 524288 free blocks of 16 KiB. Directory FileStandardInformation now
sets Directory correctly; FileAllocationInformation (19) handles shrink
without growing EOF when reserving above EOF, as upstream POSIX does.
The file-info diagnostic records class/status/size separately from the
common error quota. The primary profile's existing SaveMeta.xbx is zero
bytes and NtReadFile returns STATUS_END_OF_FILE; this was observed, not
modified or repaired. A fresh profile attempt is still needed to establish
actual save completion. Existing file disposition/delete-on-close and the
full fixed-function renderer are not claimed by this patch.

Cemu 2.6 regression 75: 8061/8061 checks, 11/11 suites, zero unexpected
Cemu errors. Tests cover texture updates, volume classes and free blocks,
standard directory info, save metadata allocation/EOF, 1000-release CS
threshold, reset on Present/blocking wait, and nested lock safety.

Normal game smoke run 75 (isolated Cemu, 15 s): final heartbeat 11224 ms, presented=164, NV2A accepted=93802 rejected=0, PB accepted=334 rejected=0, unimpl=0, VFS calls=54, last D:/ovid/englis30.xmv. Runtime progress: texture uploads=205, hits=0, refreshes=0, CS yields=0. This run did not reach profile or menu; those require live verification.

### MCPX static voice completion clock

Static non-multipass PCM and Xbox ADPCM voice buffers now advance their CBO
sample index on the 1500 Hz VP clock (32 samples per period at 48 kHz),
including signed pitch, fractional carry, pause, voice lock, guest cursor
changes and LBO wrapping. The observed 0x5000e0c3 word is S16/B16 PCM;
ADPCM uses container 2 (e.g. 0x9000e0c3). Both use inclusive EBO in sample
units. On natural one-shot completion, the existing voice-off path clears
ACTIVE_VOICE, updates the notifier, and queues the SE2FE_IDLE_VOICE trap
and interrupt. Static PCM playback now shares the VP mix with SSL streams.
The static mixer also decodes Xbox ADPCM blocks of 64 source frames.

Cemu 2.6 regression 77: 8101/8101 checks, 11/11 suites, zero unexpected Cemu
errors. Tests independently cover static S16 and ADPCM cursor progression,
pause/resume, final EBO, notifier, IRQ/idle trap, and non-completion of a
looping ADPCM voice. The primary user's subsequent successful save is
confirmed by the presence of nonempty Profile 1 (59904 bytes) and SaveMeta.xbx
(54 bytes); the original files were not modified for this test.

### MCPX APU interrupt routing

The first static-buffer game run completed 14 format 0x5000e0c3 voices but
still polled DirectSound status with no further draws (presented=457,
989574 NV2A methods, 932 push buffers, 174 VFS calls). The guest had
registered the APU ISR on vector 5, while the cooperative runtime incorrectly
shared the APU pending level with OHCI vector 1. Use the upstream MCPX vector
5 for APU (AC97 remains 6; OHCI remains 1/9). Check the same device line both
before dispatch and between ISR calls. The new regression triggers a real
APU buffer-completion IRQ, verifies CLI deferral, delivery on STI at IRQL 5,
ISR acknowledgement, preserved guest stack/IRQL and no USB ISR invocation.
Cemu 2.6 regression 79: 8111/8111 checks, 11/11 suites, zero unexpected errors.
The live second run confirmed static voice completion followed by the
corresponding idle traps, and actual SSL PCM delivery to AX.

### Writable Z with NV2A occlusion optimizations

The second game run passed the prior DirectSound completion polling and
reached a new Kelvin draw: 24 inline words, FLOAT3 + BYTE4 + FLOAT2,
triangle strip, no texture, depth test and write enabled, method 0x1d84=3.
The deferred-state gate previously allowed the two occlusion optimization
bits only with disabled or read-only depth. Permit their use with writable
Z when stencil is off; preserve explicit GX2 depth comparison/write and
alpha test, rather than implementing hardware-specific hierarchical Z.
Stencil-enabled rasterization is still rejected. The synthetic GX2 contract
uses four vertices, implicit strip indices, the color-only combiner and
writable Z. Cemu regression 81: 8115/8115, 11/11 suites, no unexpected errors.

### Line lists and one-level mip selection

Game iteration 80 progressed to 1,165,026 accepted NV2A methods and 954
push buffers, then rejected BEGIN primitive 2 (line list). The adapter also
reported two texture rejects for MIN/MAG filter 0x02062000. Support independent
line pairs with even index/vertex counts through NV097, the vertex-program
path (including flat provoking color) and GX2_PRIMITIVE_MODE_LINES. For
textures admitted by the current executor (at most one mip level, no cube),
a mip-filter request selects level zero, including linear within-level
filtering. Multi-level mip chains and other unsupported modes remain outside
the subset. The connected test now exercises this filter on a one-level
texture and submits a two-vertex line list to GX2. Cemu regression 82:
8119/8119 checks, 11/11 suites, zero unexpected emulator errors.

### Line smoothing state on the single-sample backend

Game iteration 82 reached 471 presented frames and 961 completed push buffers
before END of a line list rejected LINE_SMOOTH_ENABLE and POLY_SMOOTH_ENABLE.
Polygon smoothing does not affect line lists; line smoothing does not affect
polygon primitives. Keep these settings and draw real lines when line smoothing
is enabled, with a once-per-runtime `nv2a_line_smooth_fallback` diagnostic.
The current GX2 single-sample rasterizer does not reproduce fractional edge
coverage, and smoothing of polygons themselves is still deferred. The connected
contract submits a line list with both selectors enabled, checks presentation,
and restores the selectors before testing unsupported state. Cemu regression
83: 8119/8119, 11/11 suites, zero unexpected errors.

### Kelvin face culling

Game iteration 83 passed smooth-line rendering and reached 1,430,000 accepted
methods, 973 complete push buffers and 475 frames before rejecting a textured
FLOAT3 triangle strip with face culling enabled. Validate NV097 front winding
(CW/CCW) and cull selector (FRONT/BACK/FRONT_AND_BACK), pass them with queued
GX2 draw state and apply per draw via GX2SetCullOnlyControl. Independent lines
are unaffected. The connected GX2 contract enables back-face culling on the
FLOAT3 strip, then disables it for the following line test. Cemu regression
84: 8119/8119, 11/11 suites, zero unexpected errors. Pixel-accurate comparison
of the full guest scene is not part of this contract.

### Kelvin eye vector setup

Game iteration 84 passed the earlier face-culling draw and reached 2,336,294
accepted methods and 1,050 completed push buffers before rejecting method
0x181C. Retain the XYZ eye vector (0x181C/0x1820/0x1824) as per-object state.
It is not consumed by explicit UV/color draws or vertex programs; fixed-function
lighting and automatic texture-coordinate modes still use their existing
unsupported-state checks. Exercise three nonzero components prior to a GX2
strip draw. Cemu regression 85: 8119/8119, 11/11 suites, zero unexpected errors.

### Bounded large DMA submissions

Game iteration 85 advanced beyond the eye-vector setup without NV097 method
rejections, but the DMA walker returned LIMIT after 65,536 words and poisoned
the executor; later kicks could not resume it. Derive the synchronous walk
budget from the validated DMA aperture (four visits per word, minimum 65,536,
maximum 4,194,304). This is still a bounded walk, not unbounded retry or
replay of partially executed methods. Log the exact aperture, GET, PUT and
budget on LIMIT; malformed commands and sink failures remain fatal. A contract
submits 65,536 count-zero headers followed by a real method and checks GET and
method state. The existing cyclic-walk limit test remains. Cemu regression
86: 8127/8127, 11/11 suites, zero unexpected errors.

### Independent Kelvin clear lanes

The car-selection bring-up reports NV097 method 0x1D94 value 0x83. Upstream
register definitions identify this as CLEAR_SURFACE (Z, stencil and alpha),
not LIGHT_CONTROL (0x0294); 0x1D9C is the vertical clear rectangle, not eye
vector. Allow any subset of the defined R/G/B/A clear bits with Z/stencil;
reserved bits remain invalid. Existing GX2 partial-clear draws use the exact
channel write mask and depth is cleared separately, while the logical stencil
plane tracks stencil clears. The connected synthetic 3D mesh contract exercises
0x83 before the indexed draw, verifies the method and stencil sample, and
presents in Cemu. Stencil rasterization/readback is still not implemented.
Cemu regression 87: 8128/8128, 11/11 suites, zero unexpected errors.

### Immutable same-frame texture snapshots

Game iteration 87 reached 2,118,468 accepted NV2A methods, 902 completed
push buffers and 417 presented frames. The alternate frontend path stops on a
four-texture, two-stage combiner draw (shader 0x8421), which the current single
texture GX2 pipeline explicitly rejects. Before that, HAL reported 19 texture
preparation failures. Reduce redundant per-frame snapshot memory for raw BC,
swizzled BGRA and linear BGRA sources by exact byte comparison (including the
existing opaque-alpha normalization) against earlier owned snapshots. Share
unchanged data within the frame, charge the memory once, and preserve distinct
snapshots for mutations. Converted YUV/palette/font paths are unchanged. Report
texture failure reason, dimensions, format, address and frame allocation size;
reason 2 is raw snapshot budget, 3 allocation, 4 guest read, 1 other validation.
The adapter contract checks two snapshot hits across four draws including an
interior-byte update, with two separate GPU uploads. Cemu regression 88:
8129/8129 checks, 11/11 suites, zero unexpected errors. Multi-texture combiner
execution remains unsupported; this change does not claim to implement it.

Game iteration 88 confirmed 2,616 immutable snapshot reuses, 7,596 guest draws
presented, 431 frames, no HAL rejections, dropped frames or renderer errors.
The same four-stage frontend draw still stops at END (0x17FC), with 1,938,244
accepted methods, 894 completed push buffers, and no unknown methods or guest
memory faults. The automated path did not reach CAR1.bgv; the 0x83 clear is
contract-tested, not yet verified on that live car-selection path. Supporting
the quad requires multiple UVs/textures and register-combiner evaluation, as
well as checking offscreen render-target dependencies; it must not be silently
reduced to a single texture. The user's original car-selection log and the two
isolated game-run reports are kept outside the repository.

### Large Kelvin batches and block-compressed mip chains

The programmable and fixed-function vertex expansion buffers now grow on demand
up to 65,536 vertices instead of being restricted by the 65,536-DWORD inline
packet storage. Flat-shaded expansion remains bounded by the 16-bit vertex
index space; larger expansions still require splitting. The GX2 adapter uses
all packed BC1/BC2/BC3 mip levels, checks the entire source range, and sets
independent MIN/MAG/mip filters and the encoded LOD clamp/bias. Multi-level
textures currently use separate immutable snapshots rather than level-zero
cache aliasing. W-buffer and partial fixed-function matrix draw rejections now
identify their reason. These restrictions are not bypassed.

Cemu regression 91: 8146/8146 checks; 11/11 suites; zero unexpected Cemu errors.
The connected test renders synthetic 1545- and 65536-index FLOAT3 strips with a
four-level BC1 texture and a 128x128 clip on the display surface. This is not a
render-to-texture test. Offscreen pass dependencies and general four-stage
register combiners are still unsupported; the car-selection trace requests
W-buffer depth through CONTROL0 bit 16, independently of mesh size.

Isolated game run 91 (154.140 s): 437 presented frames, 7756 guest draws
presented, 1,978,547 accepted methods, 901 successful pushbuffers, one rejected
END method (0x17FC), 5407 subsequent rejected pushbuffer submissions, no unknown
methods, no unimplemented instructions, no HAL rejects, no dropped frames or
GX2 render errors. VFS calls/returns 188/188; all 40 recorded D: opens succeeded.
The automated path loaded _femain.rws and _FEMain.xmv but did not reach the car
selection mesh. The first rejected draw was again the four-stage 320x240 quad
(shader 0x8421, RC_CTL 0x11102, final 0x110c0b00 / 0x1c80). No fake single-stage
substitution or ignoring render-to-texture dependencies was introduced.

### Same-frame pitched render-to-texture (first supported path)

GX2 owner-thread offscreen color/depth allocation, binding, clearing, restore,
and fenced borrowed texture views are now supported. The adapter recognizes a
fully cleared smaller pitched RGBA32 target with exact guest address, dimensions
and pitch; it retains an initial guest-byte snapshot and only samples the GX2
output from a later matching linear A8R8G8B8 texture if those bytes are unchanged.
Resources are scoped to the queued frame and bounded to eight targets. Partial
aliasing, swizzled render targets, arbitrary load/preserve operations, CPU
readback/writeback and cross-frame target dependencies remain unsupported.

The upstream NV097 register definitions identify CONTROL0 bit 16 (0x10000) as
Z_PERSPECTIVE_ENABLE, bit 12 as Z_FORMAT. The observed 0x00100001 does not set
bit 16; it remains on the ordinary Z path. No unverified W formula is inserted.
Cemu regression 92: 8153/8153 checks, 11/11 suites, zero unexpected Cemu errors.
The connected test enables depth with CONTROL0=0x00100001; adapter tests execute
128x128 and 320x240 clear/draw/sample passes on real GX2 resources. These tests
verify submission and pass counters, not a pixel-exact readback or W depth order.

### Acknowledgments & Upstream Foundations

- **xboxrecomp**: upstream recompiler, kernel and NV2A runtime interfaces,
  portable vertex/combiner helpers and register model foundations.
- **devkitPro / wut**: Wii U toolchain, CafeOS headers, GX2 and WHB APIs.
- **xemu**: open Xbox hardware-emulation research and NV2A register references
  reflected in the upstream sources.
- **OpenCE-WiiU** provided a working reference for Latte fetch shader
  initialization, program alignment and restoring GX2 render targets.
- **Cemu**: Wii U emulator used for contract and integration regression runs.
  Results are specific to the tested emulator build and are not hardware certification.

Game run 92 (144.020 s): 442 frames, 8232 guest draws presented, 2,133,062
accepted methods, 914 completed PBs, one rejected END, no unknown methods,
no unimplemented instructions, no dropped frames or GX2 errors. The same
four-texture pass still stops at END; the game did not exercise the new
single-texture RTT path (offscreen passes/samples both 0).

Regression 93: 8154/8154 checks, 11/11 suites, no unexpected Cemu errors.
Known same-frame RTT CPU/GPU byte conflicts and overlapping writes now fail
explicitly (texture failure reason 5), instead of falling back to a stale RAM
snapshot. MSAA targets remain unsupported. Draw rejection diagnostics include
color/zeta addresses, surface format/pitch, and every active combiner stage's
ICW/OCW/factors plus final constants. This is information needed for a real
four-stage shader; it does not implement that shader.
Game run 93 (148.168 s): 441 frames, 8394 guest draws presented, 2,185,669
accepted methods, 919 completed PBs, one rejected END, 4921 rejected PB attempts,
198 VFS calls, no unknown methods or unimplemented instructions, no dropped
frames, GX2 errors, or HAL draw rejections. Offscreen counters remain zero.
The exact rejected target is color offset 0x02d70000, surface format 0x113
(upstream color field 3 = R5G6B5), color pitch 0x280, dimensions 320x240.
It requires RGB565 RTT support in addition to four independent UV/sampler
streams and a genuine register-combiner implementation. Stage 0: color/alpha
ICW 0x11c8c931/0x11d8d931, both OCW 0x00000c00, C0 0x7f003f7f, C1 0.
Stage 1: color/alpha ICW 0x11ccca31/0x11dcda31, both OCW 0x00000c00,
C0 0xa8003f7f, C1 0. Final constants C0 0xbf003f7f, C1 0.
No successful four-stage submission or actual W-buffer depth-order verification
was claimed. No car-model load was observed in either of these game runs.

### Pitched RGB565 render-to-texture

The same-frame RTT pool now also accepts NV097 pitched R5G6B5 (color field 3),
with two bytes per pixel, RGB-only or RGBA clears and a native GX2 R5_G6_B5
color buffer. A matching linear texture format 0x11 borrows that surface with
opaque alpha. The exact offset, dimensions, pitch, guest byte snapshot and
format must match; known mismatches are rejected. The 320x240 RGB565 clear,
draw and sample contract uses pitch 640 (0x280); it checks submission and pass
counts, not framebuffer pixels. Cemu 2.6 regression 94: 8157/8157 checks,
11/11 suites, no unexpected Cemu errors. Multi-stage combiners are still gated.

Game run 94 (146.117 s): 434 frames, 7619 draws presented, 1,948,743 accepted
methods, 895 completed PBs, one rejected END; no GX2 errors. The four-stage
pass was still gated at that point; RTT counters remained zero.

### Four independent 2D textures and first compiled RC variant

The offline GLSL generator implements the upstream combiner register math
with simultaneous stage inputs, RGB/alpha outputs, signed mappings, dot,
mux, scale, final E/F and V1+R0. The first baked CafeGLSL GX2 GSH has four
independent sampler/UV streams, per-draw factor uniforms and a structural key
from kelvin_four.json; arbitrary new keys are NOT yet compiled at runtime.
Both inline and indexed input attributes survive the CPU vertex-program path.
The four-stage path currently accepts single-level linear RGB565 or BGRA8
textures, with exact offsets, bounds, pitch and address-mode validation.
Dither on RGB565 uses a 4x4 ordered Bayer approximation in the new shader,
not a bit-exact model of the NV2A dithering pattern. Fog input and non-2D
texture modes remain rejected. RTT remains same-frame and full-clear based.
Cemu 2.6 regression 95: 8160/8160 checks, 11/11 suites, no unexpected Cemu
errors. The adapter contract submits a synthetic 52-word quad with the
recorded combiner words to a 320x240 RGB565 surface and samples it in the
same frame. Submission/pass counters are verified, not pixel-perfect readback.

Game run 95 (150.434 s): 443 frames, 8408 draws presented, 2,187,062
accepted methods, 922 PBs, 4265 rejected PB attempts, one rejected END.
The first four-stage command passed; the next composite to 640x480 used
RGB565 stages 0..2 and BC3 stage 3, final CW0 0x0000000c, alpha ICW
0x00000000/0xdbd41010 and alpha OCW 0/0xc0. In that run both RTT counters
were still zero, so passing the command alone did not prove rendering.

### Second combiner variant and actual dependent passes

The same generator baked a second structural program (kelvin_composite.json).
Both variants use a cached GX2 shader pair, dynamic factors and four UVs.
Single-mip BC1/2/3 use the swizzled format dimensions and normalized UVs;
linear images use pitch and texel coordinates. A verified full opaque ordered
rectangle can establish a smaller target without a preceding clear. Full-size
clears also record an RTT owner; if that address is the presented surface,
a synchronized GPU copy of the active view is sampled from a separate
texture. This copy has the view's physical resolution, not an independent
native-resolution 640x480 framebuffer. CPU writeback and cross-frame
persistence are not implemented. Known unmapped GPU-source dependencies
are rejected instead of substituting stale guest bytes. Added separate
four_submitted/four_presented telemetry. Connected PFIFO contract now
executes both complete 52-dword quads, an uploaded four-UV vertex program,
packed pitch 0x0a000280, full-overwrite RGB565, a view snapshot, and a
BC3 composite. The adapter contract also checks the CPU reference formula.
Regression 96 (Cemu 2.6): 8187/8187 checks, 11/11 suites, zero unexpected
Cemu errors. Actual GPU pass counts are checked; pixel-exact readback is not.

Game run 96 (217.955 s): 470 presented frames, 9909 presented draws,
3,241,636 accepted NV2A methods, 1058 accepted PBs, zero NV2A/PB rejects,
zero unimplemented instructions. However GX2 rejected/dropped 34 frames
(detail 0x5254); four_submitted/four_presented and RTT counters were still
zero in the live run. The PFIFO passing did not establish visual correctness.
Last observed file: D:\tracks\US\C3_V1\E_djrace.xwb (success).

### Partial color-target initialization

For the smaller linear tightly pitched four-stage target, retain the full
opaque overwrite fast path. When a draw is partial or uses blending, channel
masks, alpha test or culling, seed the new render target from the captured
color bytes using an ordinary textured GX2 draw, then execute the real draw.
The RGB565 seed expands exact packed channels to RGBA8 before rasterization;
BGRA8 is rearranged to RGBA8. No depth initialization or cross-frame GPU
persistence is inferred. The connected test now draws a partial quad into
RGB565 and samples it in the subsequent four-stage pass.
Regression 97 (Cemu 2.6): 8187/8187 checks, 11/11 suites, zero unexpected
Cemu errors; the partial-overwrite connected test passes.

Game run 97 (201.686 s): 469 presented frames, 9904 presented draws,
3,147,335 accepted NV2A methods, 1047 accepted PBs, zero NV2A/PB rejects,
zero unimplemented instructions and no MMIO/memory faults. The prior GX2
0x5254 guard is no longer the blocker, but the live data now reaches a
texture dependency rejection (reason 5, format 0x12, 640x480, offsets
0x028c0000 and 0x029ec000). GX2 dropped 33 frames; four_submitted,
four_presented, offscreen_passes and offscreen_samples are still zero in
this particular live run. These counters are nonzero in the synthetic
connected contract. The source must be associated with its real color
surface across the frame, not loaded from stale RAM. No CAR1.bgv open was
observed during this automated run. The last VFS call succeeded on
D:\tracks\US\C3_V1\E_djrace.xwb, 179 VFS calls and 41 unique D: paths.
No unexpected Cemu GPU or access-violation errors; framebuffer readback
was unavailable (readable=0). Do not interpret this as visual certification.

### Native primary color attachments and feedback

A pitched BGRA8 surface matching the configured display dimensions can now
start with geometry or a partial clear. Its first writer captures the guest
color bytes. If sampled later in the same command list, the attachment uses
an independent native-size GX2 color buffer from the frame pool. Its texture
view shares storage after a color/texture invalidate and completion fence.
Switching depth offsets does not change the color key. Sampling the active
target takes a synchronized pre-draw copy shared by all feedback samplers.
The final display image is resolved to the host view after the composite.

The connected PFIFO contract uses synthetic FLOAT3 geometry at 0x028c0000
and 0x029ec000, a 320x240 RGB565 pass at 0x02d70000, and a four-sampler
composite. It covers a page with no initial clear and feedback on sampler 3.
These addresses are test inputs only. Partial overlaps and CPU changes
to a pending target are rejected. GPU contents do not persist across frames.
Depth is local to the pooled target, with no independent zeta alias model.

Cemu 2.6 regression 98 passed 8213/8213 checks across 11 suites, including 451 connected and 56 adapter checks.

Game run 98 reached CAR1.bgv after 488 frames, with 33 texture drops.
The next VSH rejection was a finite negative W at vertex zero of a 1545
index strip. The C3_V1 audio bank open succeeded.

### Attachment extent and alias diagnostics

A scissored full-width clear preserves the configured display height.
The PFIFO contract samples all 480 rows after clearing only 448 rows.
Cemu regression 99 passed 8215/8215 checks across 11 suites.
gx2_alias_failure distinguishes missing owner (1), incompatible dimensions
or layout (2), overlapping destination (3), intervening writer (4),
guest read failure (5), and changed guest bytes (6).

### Guest frame size and mesh clipping

A tightly pitched 640x480 guest display keeps its native dimensions with a 1280x720 host viewport, including 448-line clears. Swizzled 32-bit targets use the encoded dimensions. Preserve signed clip W for hardware clipping and fold the opaque, fog-disabled RGB double-modulate case into vertex color. The connected contract exercises the host/guest size mismatch and a signed-W mesh in a 128x128 target.

### Dual-stage texture mix

The 640×480 → 320×240 RGB565 → display regression includes both guest pages, clipped clears, feedback and a two-UV swizzled RGBA/BC3 mesh pass. The dual shader uses a separate structural key (project2D × 2, spare1 modulation, spare0 mix) and dynamic factors. Its draws do not increment the four-texture counters. Regenerate with generate_combiner.py and kelvin_dual.json using the shared kelvin_four.vert. Cemu passed 8215 checks across 11 suites. In run 100 before this dual-stage addition, 68/68 four-texture draws completed, with 34 offscreen passes and zero dropped frames.

### Immediate mesh input

During BEGIN/END, SET_VERTEX_DATA updates current attributes. Completing position captures all 16 inputs in bounded inline storage for the existing vertex program. END restores the original array descriptors. Mixed immediate/array batches remain unsupported. The connected test emits distinct UVs with 0x18c8 and SET_VERTEX4F before resuming indexed draws. The GX2 rejection report now includes both combiner stages, texture program, mask and blend/test enables.

### Four-stage threshold and texture tint

The threshold variant writes T0, T1, R0 and V1, then consumes the saturated V1+R0 sum. Stage and final factors stay dynamic. The connected test sends 192 words (three immediate register snapshots), four independent border-clamped UVs, full RGBA write mask and the 0x11104 program to a 320x240 RGB565 target before compositing. The tint variant handles a fog-disabled single-texture program with two RGB stages. Border modes support transparent black, opaque black and white. Cemu passed 8217/8217 checks in 11 suites.

### Extended shader base texture

Stage zero uses the Kelvin texture descriptor and the complete texture_span validation shared with single-sampler draws. Extra units retain independent range checks. The connected mesh contract exercises a 512x128 BC3 chain with ten levels through the tint shader.

### Weighted reduction and blended mesh

The connected sequence includes four taps of the 320x240 image into a 160x120 RGB565 target. A separate shader handles RGB double modulation with texture × constant alpha for blended draws. Shader selection compares all active stage input/output words, control and final words. Inactive stages and per-draw constants are excluded.

### Three-tap RGB565 filter

Texture unit counts follow the matched contiguous project2D program. The connected test filters a 160x120 RGB565 target through three UV sets and constant-alpha destination blending. The disabled texture program uses zero-initialized texture registers without reading stale memory. Baked double modulation bypasses the vertex-color fallback.

### Two-source resolve

The final immediate quad samples the native 640x480 attachment via a feedback snapshot and the filtered 160x120 RGB565 image with separate UVs. The connected test now expects two additional display draws across both pages. It verifies queue acceptance, sampled target counts and successful GX2 submission. Pixel readback is unavailable on this Cemu configuration. The texture-only R0 pass uses the existing texture shader.

### Packed vertex normals and capture budget

CMP (type 6, count 1) consumes one little-endian word. Signed 11/11/10 fields are divided by 1023/1023/511 as in xboxrecomp. Both the vertex interpreter and direct adapter use the same decoder. Frame capture is bounded at 32 MiB with a separate 64 MiB pending queue. The connected contract uses 0x1768=0x1816, a DP3 light, sixteen distinct 1024x1024 BC3 maps and a ten-level 512x128 chain in one frame.

### Vehicle reflection pass

The 0x61 program samples the base map and a single-level swizzled RGBA cube. Six individually addressable 2D faces can reuse the current frame's color attachments. Pixel selection follows nv2a_cube_face with per-face filtering (no cross-face filtering). T1.z travels in unused T2.x. The connected test uses DP3 lighting, a packed normal and eight combiner stages. A depth-tested first draw may establish a native display or swizzled attachment without a prior clear.

### Diffuse after reflection

A disabled project stage no longer samples a still-bound cube. The connected test switches from reflection to a single-sampler diffuse program and checks reuse of an unchanged BC mip chain. Every mip byte is compared before borrowing a snapshot. GX2 target rejections include pitch, format, clip, depth, shader and frame bytes.

### Swizzled RGB565 targets

Surface 0x213 uses log2 extents and two bytes per Morton texel. Initial snapshots expand to RGBA for upload, while following 0x05 samples borrow the RGB565 color attachment. The test renders a five-stage reflection material to a 128x128 image immediately below the first cube face and samples the result on the main display.

### Constant-alpha texture pass

Kelvin's T0.rgb with T0.a × C0.a maps to ordinary modulation by white with the stage factor's alpha. The connected test blends the RGB565 feedback sample with a half-opacity constant. Game run 111 progressed to TrD_ENG.xmv without a rejected NV2A method.

### Single-texture constant modulation and scanout
The generated GX2 factor shader multiplies T0 by stage constants, with independent RGB and alpha selectors for C0/C1 and either AB operand order. The connected contract draws both selectors with blending and alpha testing. Direct 640x480 display draws and resolved frames use a centered 4:3 viewport with matching scissors on TV and DRC. Offscreen targets retain native coordinates.

### Programmable vertex fog on doubled diffuse textures
For the one-stage doubled T0 × primary pass with FOG.a interpolation, the vertex path evaluates oFog with the upstream factor function and interpolates it independently of flat color. The GX2 shader mixes against the guest ABGR fog color via the unused secondary varying. Other fog programs remain subject to signature checks.

### Fog and texture alpha
Specular, tint and untextured programs with final word 0x130c0300 now select the interpolated fog factor when enabled. The adapter supplies unity when disabled. The connected regression exercises the T0.a × C0.a fog variant after the constant-alpha draw.

### Fogged constant-color materials
The haze program applies per-draw C0.rgb to texture zero before fog interpolation and takes alpha independently from C1.a. The connected contract uses different nonzero constants for the two inputs.

### Fog with separate texture alpha modulation
The veil shader preserves texture coverage by multiplying T0.a by C1.a independently of the fogged T0.rgb × C0.rgb color. The connected contract switches from constant alpha to texture alpha in one frame.

### Fogged two-stage diffuse highlights
The sunlit GX2 program doubles texture × vertex RGB, multiplies texture and vertex alpha, and adds the second stage constant scaled by that coverage before fog. The connected contract submits the two-stage command sequence with independent stage constants.

### Texture RGB with zero output alpha
A fog enable bit alone no longer blocks baked programs that do not consume FOG. The vertex stage preserves secondary color and flat shading in that case. The connected contract samples RGB565 with final RGB from SPARE0 and zero alpha.

### Signed G8B8 bump environment maps
The 0xc1 program samples signed Morton G8B8 mip levels, applies the stage-one bump matrix to the filtered offsets and samples the second texture at the displaced coordinate. Connected coverage includes three mip levels and a nonidentity matrix. Draw failures now identify additional active sampler descriptors.

### Dual-sampler crossfade and queue pressure
Two independent UV sets feed a SPARE1 alpha-weighted crossfade. The contract binds a swizzled color texture and BC3. If the flip queue reaches its memory or slot limit, the guest producer releases the queue mutex and retries for up to 50 ms. The presenter never waits for itself.

### Persistent bump state
Projective 2D and cube stages ignore the stored bump matrix and luminance parameters. The contract changes from bump to dual 2D sampling without clearing the matrix first, including nonzero methods 0x1b68 and 0x1b70.

### Passthrough lines and P8 frame memory
The streak program consumes all four T0 coordinates without sampling an image, clamps them and interpolates fog. P8 snapshots can reuse a previous frame-local allocation after comparing the palette and the complete index chain before expansion. Source snapshots count against the 48 MiB frame and 128 MiB pending queue budgets. The connected contract covers repeated P8 draws followed by passthrough lines.

### Three-stage P8 and cube reflection
The lacquer variant modulates cube RGB by C0 alpha, doubles the diffuse texture × vertex color and interpolates the two by vertex alpha. Texture alpha survives the final combiner. The connected test exercises a 19-index strip with a 512×256 P8 image and six 128×128 faces.

### Empty primitive sequences
BEGIN followed by END without submitted vertices completes without rendering. Deferred state remains live for subsequent draws. The connected test verifies that no work reaches GX2, reads back the retained state and then submits a populated draw.

### Unlit fixed-function sprites
Unlit quads with explicit texture coordinates use the screen-space composite once and ignore unused light, eye, fog-plane and texgen parameters. The flare shader doubles texture × primary RGB and retains vertex alpha. Connected coverage includes a 24-word DXT1 quad with additive blending.

### Double RGB modulation with single alpha
The modulate2 variant applies SHIFTLEFT_1 to RGB only. Connected coverage submits both windings of a 36-word FLOAT4 quad with a seven-level BC3 texture (NV2A color 0x0f). A bounded depth trace reports positive W, normalized Z and in-viewport vertex counts before clipping.

### Eye-plane clipping for fixed-function batches
The composite transform preserves signed reciprocal W and guards division close to zero. GX2 clips the resulting homogeneous triangles. A connected quad crosses the eye plane. Depth probes use separate quotas by target, normal format, vertex count and fog state.

### Indexed fixed-function flares and bright pass
The connected test exercises four explicit quad indices with FLOAT3, diffuse and UV (24 input words, 28 after projection), DXT1, backface culling and additive blending. The bright2 shader doubles texture RGB with a zero final alpha. Frame lists allow 4096 commands within the existing 48 MiB limit. Budget detail uses bit 31 for command count, otherwise requested bytes. `gx2_mesh` samples target routing for large depth-tested draws.

### Frame-local texture residency
All texture units use one 32-slot frame cache. Each draw pins its active slots until submission. Mip chains are reusable only with matching sampler state, layout and complete snapshot contents. Repeated samplers retain all mip metadata. This bounds live entries and avoids allocating new GX2 images on every material change.

### Opaque scene views
NV097 X8 views (swizzled 0x07, linear 0x1E) select constant one for alpha. RGB565 (0x11) remains a 16-bit layout. For a separate same-size source-over composite, zero-cleared 0x128 A8 storage with RGB-only writes can be viewed as opaque. Other A8 passes retain stored alpha. The connected Cemu contract verifies submission and the bound component selector. GPU pixel readback may be unavailable.

### GX2 submission and lifetime
The renderer batches mesh retirement (16 uploads or a 2 MiB threshold), fences the texture cache once at frame cleanup and uses a GPU cache transition for normal offscreen sampling. Active-target copies remain fenced. A synchronous pushbuffer walk validates GPU-owned alias bytes once per RAM epoch. New submissions, DMA copies, notifier writes and semaphore releases invalidate the comparison cache. Seeded surfaces retain full checks. Cemu regression: 8,258 checks across 11 suites.

### Two-source scene resolve on GX2

For a depth-free, unblended textured quad with the Kelvin resolve program
(0xC9D120C8, 0xD8301010), draw the scene through the clip-space texture
shader and add the filtered contribution only when C0.a is nonzero.
RGB = saturate(2 * scene + 2 * C0.a * bloom). Alpha comes from the scene.
The intermediate UNORM write may change rounding by one code value.
Other states retain the generated shader. The first four successful
submissions emit gx2_resolve with the source, destination and gain.
The connected contract checks both weights and the submitted draw path.
Submission counters alone do not verify the resulting pixels.

### Clip-space Kelvin materials

The 26 Kelvin vertex programs now export the already projected float4
position directly. All variants share the seven-attribute layout
(position, primary, secondary and four UVs) without a MatrixBlock.
The original pixel programs and combiner constants remain in use.
For unblended 32-bit targets without alpha test, the one-texture diffuse
and RGB-only products use the clip-space modulate shader. The diffuse
path doubles primary RGB and preserves texture alpha. The RGB-only
path exports zero alpha. Identity transforms reuse the uploaded buffer.

The connected test checks the layout of each embedded program. In
gx2_frames, clip_diffuse counts captured diffuse commands and
scene_resolves counts successful two-source submissions. Neither counter
measures visible pixels. A full frame queue now permits up to 1500 ms
of backpressure on the producer while the owner presents heavy scenes.

### Kelvin pixel and sampler contracts

Packed RGB565, ARGB1555, ARGB4444 and LA88 decode from little-endian bytes
before Morton addressing or pitched upload. BGRA32 is converted once on
upload. The HAL keeps separate minification and magnification modes for
single-level atlases and borrowed render targets. A change to MAG alone
invalidates the sampler binding. The adapter contract checks asymmetric
colors, alpha, a point-magnified glyph edge and six seconds of GX2 draws.

### Runtime frame timings

Each `telemetry=runtime_progress` record reports mean elapsed microseconds per
presented Kelvin frame using `OSGetSystemTime()`. Weight interval means by
`profile_frames` and skip zero-count intervals. The first partial frame and
PVIDEO are excluded. The queue carries producer timings with the frame.

| Field | Scope |
| --- | --- |
| guest_us | Time between flips outside DMA walks, including guest waits and scheduling |
| nv2a_us | DMA processing and queue waits excluding texture preparation |
| tex_us | Producer snapshot/decode (tex_decode_us) plus presenter texture binding and uploads (tex_bind_us) |
| gx2_us | Presenter time including GX2 submission, fences and swap, excluding texture binding |
| apu_us | Audio worker time accumulated between presentations, including APU, AC97 and the fallback pump |

Producer and presenter run concurrently. Adding the columns double-counts
overlap. Measure FPS from changes in presented and elapsed_ms. GX2 times
measure host-side elapsed time and do not isolate GPU execution.
The audio worker runs concurrently with both graphics threads. Compare
`apu_us` over similar presentation rates or divide accumulated worker time
by elapsed time to measure its share of a second.

#### Guest dispatch and vertex streaming measurements

The following Cemu 2.6 runs use the same controller script and race course.
The race window begins one heartbeat after the first race audio bank
appears and continues through the collision and recovery. FPS uses the
change in presented frames divided by elapsed time. Timings are weighted
by the number of profiled frames in each interval, in microseconds per frame.

| Race measurement | Before | Guest dispatch | Dispatch + vertex streaming |
| --- | ---: | ---: | ---: |
| Presented frames | 782 | 785 | 785 |
| Elapsed seconds | 181.355 | 167.900 | 161.284 |
| FPS | 4.312 | 4.675 | 4.867 |
| guest_us | 116697 | 92866 | 92189 |
| nv2a_us | 93160 | 98430 | 87200 |
| nv2a_vertex_us | 71062 | 74438 | 64470 |
| vsh_interp_us | 8680 | 10059 | 11494 |
| vtx_unpack_us | 25460 | 25281 | 30231 |
| vtx_submit_us | 36920 | 39096 | 22744 |
| gx2_pack_us | 1623 | 1740 | 29 |
| gx2_us | 14640 | 15903 | 11943 |
| tex_us | 27071 | 27403 | 31020 |
| apu_us | 10911 | 10179 | 9428 |
| Matrix vertices per frame | 63874 | 63458 | 68361 |

The final race window used 785 arena invalidations for 906,854 draws
and skipped 717,624 attribute bindings. Queue overflows, dropped frames,
render errors and AX underruns stayed at zero. There were 10 late SSL
refills. The capture covers one run per build with different vertex loads
and input timing. Submission improved, but unpack and interpreter times
increased. The menu interval before track audio loading ran at 1.33, 1.62
and 1.29 FPS respectively. The first roughly 100 frames starting at a
large immediate particle batch ran at 4.10, 4.40 and 4.74 FPS. The 60 FPS
menu and race targets and the 30 FPS collision target remain open.

#### Earlier audio and packet batching measurements

A Cemu 2.6 replay measured the opening 365 race frames before steering.
With dynamic immediate storage alone, the audio worker averaged 46.33 ms
per presented frame and Kelvin state handling averaged 8.44 ms. With
block mixing and packet batching these fell to 11.53 ms and 5.72 ms.
Vertex submission rose from 36.54 to 38.16 ms at 3.6% more matrix vertices
per frame. The two windows ran at 4.31 and 4.24 FPS. The lower worker time
did not translate to a sustained frame rate gain in this window.

Across the longer 782-frame race sample including a collision, average
throughput went from 4.04 to 4.31 FPS. Audio worker time fell from 48.66
to 10.91 ms per frame. Vertex submission was nearly unchanged at 36.92 ms
versus 36.77 ms. AX reported no underruns. Late SSL refills went from 8 to
23 in this interval. Playback still depends on timely guest refills.

The NV2A total includes four non-overlapping producer measurements.
`nv2a_vertex_us` covers END processing, vertex transforms and draw packing
excluding snapshots. `nv2a_state_us` measures method execution outside END,
raw payloads and flips. `nv2a_gx2_wait_us` measures flip queue lock and
backpressure. `nv2a_pb_parse_us` is the remaining DMA time, including
packet reads, dispatch, inline payloads and accounting overhead. Presenter
fences remain in GX2 time. Integer rounding can leave up to 3 us difference.

With frame probes enabled, `texture_rgb` reports the first ten distinct
offset/format/size combinations after conversion and before sampling.
RGB means exclude pitch padding. BC colors use decoded base-level endpoints.
The adapter checks a known asymmetric BGRA texel against RGB (255,128,64).

### Retained texture cache

The presenter keeps up to 256 guest textures and trims their combined
snapshot and GPU storage to the selected tier at frame retirement. Lookup checks
offset, layout, sampler state and a sampled fingerprint. A hit across
frames also requires byte equality of the full snapshot including mips.
Only immutable, same-frame snapshots can skip that comparison. Borrowed
render targets bypass this cache. The current draw pins its inputs.
Texture and sampler descriptors are tracked independently per slot and
invalidated on GX2 context restore. The adapter contract exercises eight
queued frames, a subsequent interior update and ten RGB probes.

### Vertex throughput

The packet executor validates each active array span once and retains the
checked sparse-read fallback. A draw-local index map avoids rerunning a
read-only vertex program for repeated indices. Smooth draws use compact
indices. Flat draws preserve the original provoking vertex. Kelvin methods
update CPU state until draw submission. Successful method telemetry uses
a batched count after the initial distinct-method sample.

The presenter packs aligned vertex and index slices into one reusable MEM2
buffer with one invalidation per frame and a completion fence before reuse.
Frames above 24 MiB of packed geometry use the bounded mesh upload path.
The FIFO holds at most 96 frames or 128 MiB of command payload.
Producer lookup uses address buckets for surface history and texture
snapshots, including secondary stages.

Cemu 2.6 passed 8,332 checks in 11 suites. In one local 3D workload, the
first approximately 30 seconds of steady rendering improved from 1.14
to 2.50 presentations/s. The longer sample averaged 2.42 presentations/s
over 263 frames, with 0 dropped frames. Input timing and scene complexity
vary between runs. These measurements do not establish pixel accuracy.

### Kelvin vertex programs

The core caches 32 decoded programs under PFIFO serialization. A lookup
compares the start slot and every instruction through FINAL. Constants
remain live across draws. The decoded CPU evaluator shares the reference
ALU implementation and preserves parallel MAC/ILU reads, R12/oPos,
relative addressing and write masks. It is for read-only draw programs.
The runtime contract compares all 112 MAC/ILU combinations at two sets
of constants and checks invalidation when FINAL is removed. Single-lane
DP3 and DP4 operations with a direct constant row bypass general operand
assembly. The contract compares each destination lane to the interpreter.
Matrix submissions pack position and varyings directly into the draw stream.
The plan records which input arrays are read by either ALU. The renderer
validates stream bounds first and decodes only the live attributes.
Single-component operations use the selected swizzle lane. The HAL
checks the complete dense 80-byte program output layout before skipping
sparse vertex lookup. Generic arrays retain the attribute decoder.

For compatible four-DP4 position programs with a viewport MUL/RCC and
MAD, the adapter folds viewport scale, offset and render-target size
into four homogeneous rows on the CPU. The adapter evaluates the rows
before upload. GX2 receives clip XYZW and performs the perspective divide.
The basic matrix path prepares color and UV offsets on the CPU.
See below for the additional lighting and fog variants.
A second supported family computes planar UV1 from position Z and X
with a shared offset and scale. The recognizer verifies the operand
sources, masks, temporary registers and instruction order before lowering.
Programs with unsupported dependencies use the CPU evaluator. The matrix path uses hardware perspective division,
so exceptional W values and rounding can differ from software RCC.
The cumulative matrix_draws and matrix_vertices fields in runtime_progress
count successful matrix submissions in presented frames.

The original matrix pairs are retained for compatibility checks. The extended pair uses
kelvin_matrix.vert and kelvin_diffuse.frag compiled with CafeGLSL v0.2.0.
The draw selects the existing pixel shader for the active combiner.
Run wiiu-hal/shaders/embed_matrix.py after changing either GSH binary.
Cemu 2.6 passed 8,674 checks in 11 suites including a matrix draw.

Cemu 2.6 performance check (baseline 146, candidate 159). The first
roughly 30 seconds of the same race audio marker measured 218,103 to
240,040 microseconds per frame in the vertex phase and 2.496 to 2.411
presented FPS. The candidate submitted 3,012,511 matrix vertices during
that window. This is a performance regression despite successful offload.
The timer also covers draw preparation and submission. Automated input
does not guarantee identical views. The final contract run passed 8,759
checks across 11 suites.

### Kelvin lighting, fog and texture reuse

Two additional vertex program families use specialized arithmetic. One
computes a directional specular term with LIT. The other transforms a
normal, evaluates a quadratic light term and computes an eye-relative
cube reflection and Fresnel alpha. The recognizer checks the MAC/ILU
dependencies, write masks and swizzles and binds the current constants.
It also supports pre-viewport linear, exponential and squared exponential
fog for compatible programs. Flat lit primitives and unrecognized
programs keep the software evaluator. This covers specific equations,
not every point light or vertex program. GX2 interpolates the material outputs and applies the selected register
combiner, including any guest-requested scaling.

The lit_vertices and fog_vertices counters count submitted vertices
in presented frames. They can overlap. The material path packs both
outputs into the vertex stream, without a lighting uniform allocation.

BC1/2/3 snapshots are reused within a serialized DMA epoch. A new walk
or GPU-side memory write invalidates that shortcut. Dynamic images,
palette changes and CPU updates across epochs retain byte verification.
A two-lane 64-bit sample fingerprint filters mismatches on the render
thread. Identical frame snapshots skip the full mip comparison. New
snapshots still require equality because a sample can miss edits.

### Projected texture coordinates and color validation

The single-stage PROJECT2D path preserves oT0.w for the unblended,
RGB-only combiner on 32-bit color targets. The vertex stream carries Q
in the unused primary alpha varying. The fragment shader divides the
interpolated S and T by the interpolated Q and exports zero alpha as
required by the combiner. Unit-Q draws retain the original modulate path.
Bake `kelvin_projected.frag` with `scene.vert` and run `embed_matrix.py`.
`projected_draws` counts successful submissions in presented frames.

The Cemu adapter contract exercises a projected triangle with varying Q
and checks asymmetric colors on the CPU side of the GX2 upload. Swizzled
ARGB/XRGB, linear XRGB and P8 must yield (225, 67, 21). Swizzled and
linear RGB565 use red and blue sentinels. D3DCOLOR is a little-endian
ARGB word, while UB_OGL already supplies RGBA bytes. A global R/B swap
would break these checks. The probes validate input data only. Confirming
the final road color requires a visible frame or framebuffer readback.

### Cemu 2.6 race samples (159 through 161)

The first complete heartbeat intervals within 30 seconds of the race
audio marker give these results. FPS uses the change in presented frames
divided by elapsed time. Phase means are weighted by profile_frames.
Times are microseconds per frame and guest and presentation work overlap.

| Run | Frames | Seconds | FPS | Vertex | Texture preparation | Texture binding | GX2 | Guest |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 159 baseline | 71 | 29.453 | 2.411 | 240040 | 58421 | 7675 | 120802 | 69772 |
| 160 lighting and BC reuse | 67 | 28.714 | 2.333 | 209311 | 58105 | 5993 | 126063 | 105031 |
| 161 projected sampling | 62 | 29.596 | 2.095 | 229267 | 63240 | 6481 | 106242 | 122686 |

The last run submitted 981,560 lit vertices, 2,826,550 fog vertices
and 372 projected draws during this interval. Binding and vertex times
improved over baseline. Texture preparation and guest time rose and FPS
regressed. Automated input does not guarantee identical scenes. Run 160
also logged two frames of material probes. The contract runs passed
8,771 and 8,786 checks respectively across all 11 suites.

### Homogeneous position contract

The passthrough shader forwards aPosition to gl_Position. The adapter
computes the same position for basic, fog, specular and cube programs.
The original lighting path reused material lanes for object coordinates.
The updated lit path keeps position separate from primary color throughout. Fog uses the depth before the viewport transform. The contract compares the four uploaded
coordinate components with nv2a_vsh_run for an asymmetric viewport and
positive and negative W. It checks the vertex shader input, without relying
on framebuffer readback. Cemu 2.6 passed 8,797 checks in 11 suites.

Frame telemetry splits nv2a_vertex_us into vsh_interp_us (software shader
execution), vtx_unpack_us (program input decoding, index reuse and output
assembly) and vtx_submit_us (remaining END work including clip conversion,
ordinary geometry and HAL queue preparation). Texture snapshots are
excluded. Each counter is averaged over the same presented frames.

### Contiguous vertex streams

The fast path reads validated contiguous FLOAT, CMP, D3DCOLOR and RGBA
streams with fixed-width loads. A 256-entry table preserves byte-to-float
normalization. Inline and sparse reads retain the checked decoder. The
adapter packs finite attribute words using one endian conversion each.

Cemu 2.6 runs 162 and 163 passed 8,797 checks each. The table uses the
first complete heartbeat intervals within 30 seconds of ident0.awd after
crash1.rws. Phase times are weighted by profile_frames, in microseconds.

| Run | FPS | nv2a_vertex_us | vsh_interp_us | vtx_unpack_us | vtx_submit_us |
| --- | ---: | ---: | ---: | ---: | ---: |
| Clip fix | 1.869 | 265453 | 4289 | 191769 | 69395 |
| Stream optimization | 3.390 | 105888 | 3979 | 64747 | 37161 |

From that marker through the final heartbeat, FPS rose from 1.821 to
3.035. The runs cover different numbers of frames and views. Run 163
recorded a single queue overflow while streaming track data, zero render
errors and zero rejected NV2A methods. The hidden run reported unreadable
framebuffer data, so these measurements cannot establish visual parity.

### GX2 presenter timing

The runtime_progress line splits gx2_us into arena upload (gx2_pack_us),
target binding, initialization, seeding and clears (gx2_target_us),
ordinary draw submission (gx2_draw_us), the final HAL completion fence
(gx2_fence_us) and remaining work (gx2_other_us). The remainder includes
resolves, resource retirement, scanout and frame pacing. Texture binding
stays in tex_bind_us. These are wall-clock costs on the presenter thread,
including any nested stalls. They do not measure GPU execution in isolation.

### Offscreen seed reuse

Partial draws can require the original guest pixels. The presenter reuses
a converted seed texture only after matching address, layout, dimensions
and every guest byte. Rendered attachments remain separate. The cache
holds up to 32 entries with an 8 MiB guest snapshot budget. GPU surface
storage is additional. Track seed_hits and seed_misses in runtime_progress.

Cemu 2.6 measured 82.3 ms of 94.6 ms in target preparation during the
first 30 seconds of a background race. A visible run with eight slots
showed the body, reflections and track silhouettes, with oversaturated
paint and flat road and building colors. It measured 108.4 ms of 127.3 ms
in target preparation and 2.32 FPS versus 3.96 in the background run.
The runs used different desktop contexts. Thirteen seed misses per frame
motivated the final capacity change. The Cemu contract cycles 13 targets
twice and changes a byte, requiring 13 hits and 14 misses. All 8,826
checks passed. The final capacity has no in-game FPS measurement yet.

### Material outputs on recognized lighting programs

The vertex packer evaluates the matched NV2A light rows on the CPU once
per unique vertex, without invoking the full interpreter. D0 receives
normalized diffuse RGB and Fresnel or LIT alpha. The cube vector travels
in T1.xy and the spare T2.x lane. Object W can no longer become primary
red. The lit_vertices counter tracks submitted vertices using these
equations, independent of where the arithmetic runs.

Cemu 2.6 passed 8,840 checks in 11 suites. The lighting cases compare
directional D0 with the instruction interpreter and exercise diffuse
levels 0.25, 0.50 and 0.75 with two reflection directions.

### World texture visibility through fog

The packed matrix path now evaluates the guest oFog minimum and the
shared NV2A fog function before submission. Secondary RGB carries the
ABGR fog color and secondary alpha carries the full interpolation factor.
The final combiner clamps that factor. Near fragments keep the stage-zero
texture contribution, including the guest UV offset. Distant fragments
converge to the fog color. The same vertex layout works for P8 and BC
textures and leaves sampler selection and the surface cache unchanged.

Cemu 2.6 passed 8,858 checks in 11 suites. Tests compare the packed fog
calculation and UV offset against the original vertex instructions, then
check the two-stage sunlit combiner with contrasting samples at three
depths. The connected test also submits that combiner to GX2. The
contract framebuffer probe reported no readable pixels.

A visible Cemu 2.6 run showed graded red paint, decals and a reflected
body in the garage, then pavement, lane markings and storefronts on the
track. A blue region remained in the near road and some views darkened
with a grainy pattern. The run logged 1,156 presentations, zero rejected
methods, zero dropped frames and zero render errors. These counters do
not detect visual artifacts. The garage sample averaged 3.56 FPS over
19.084 seconds and the race introduction averaged 2.17 FPS over 29.527
seconds. A separate emulator session was running at the same time.

## Measured runtime changes

The decoded texture LRU has 512 entries. RGBA8 expansions may retain already allocated storage up to 64 MiB. Allocation pressure restores the original tier. A 64-bit fingerprint rejects mismatches early and matching entries still require exact source bytes, including mip levels.

The BC1/2/3 compatibility decoder expands four native RGBA words per row, including clipped mip tails. Contract tests cover unaligned output, adjacent blocks and untouched row padding.

Canonical and mirrored RAM share a range test. Word-aligned vector transfers copy the guest register layout directly within a checked page. Dispatch samples record the most frequent sampled target of the busiest guest thread per poll during active polls. This estimates target frequency and does not measure exclusive CPU time.

The CafeOS MMX pass combines six adjacent register operations into a two-lane butterfly while preserving all three outputs. Aliased registers, different shifts and branch labels keep the original operations.

Vertex unpacking shares signed CMP11/10 and normalized byte tables across array and inline paths. Sampling follows work dispatched after the bootstrap thread hands off execution.

### Streamed draw submission

A programmable vertex draw skips inactive fixed-function transform registers
in 32-bit groups. The full deferred state remains intact for a later
fixed-function draw. Command pages initialize only allocated records.
Auxiliary samplers skip the matrix, combiner factors and draw state that
belong exclusively to the primary command.

Within a valid GX2 binding epoch, adjacent stream draws can retain the
pixel uniform block when the shader group, VS, PS and all 304 native
factor bytes match. A miss still publishes the new uniform with the
hardware cache flush and invalidation. External draws, probes and context
changes disarm reuse. A full viewport, scissor or RGBA mask is reused
only after a draw restored that state at the same target dimensions.
Native-size clips use integer coordinates directly. Scaled clips keep
outward rounding and the 4:3 display offset.

Cemu ran 10,386 checks across 12 suites, including 599 adapter checks
with 512 MiB of MEM2 reserved. Tests include retained XF state, a changed
factor, a shader reset, a partial clip, a write mask and a return to
full-target drawing. The adapter completed 361 stress frames with no
GX2 fault. Physical console timing requires a separate run.

The first eight late SSL refills report voice, elapsed VP periods and descriptor counts after AX accepts the mix. See the streaming mixer notes above for native-rate playback and the private DMA reserve.

Run `python tools/xr_scene_check.py TRACE MARKER [MARKER ...]` to check ordered scene markers, presentation progress and draw error counters. A particle event can mark a collision test. Verify the exit status and inspect the rendered image separately.

Run `python tools/xr_check_release.py BUILD.rpx PRESSURE.log` with the adjacent ELF and WUHB and a separate RGBA8 test trace. It checks packaging, test markers, a 512 MiB reservation, first-draw alignment and shader storage. Cemu passed 9,628 checks and an 851-frame race on native BC. Forced RGBA8 completed one 852-frame race but other extended emulator runs exited early with an access violation. Hardware validation and visual inspection remain open.

## Espresso runtime checks

An offset index accelerates repeated bindings of an immutable DMA snapshot. New snapshots still undergo exact byte verification before reuse. The GX2 owner evicts least recently used textures before admission at half the available MEM2 measured during setup, capped at 384 MiB including retained source copies. In-flight readers are fenced before eviction. Transient uploads and render targets are separate.

Scalar loads and stores specialize the common protection codes and retain acquire ordering, live exports and device fallbacks. The PFB processes every flush. Repeated identical diagnostic values skip the log lock. The vector suite checks all 256 protection bytes.

The CafeOS MMX pass recognizes repeated chroma lanes and paired MOVQ stores in color conversion units. Stores share a page check only on contiguous aligned RAM. Split and protected destinations use the original ordered bus operations. Contracts compare all intermediate lanes against scalar operations.

Checked synchronous DMA packets share a payload bounds check. Fetch stays ordered with method dispatch. Aligned index pairs use native word stores. Matrix packing skips the fourth multiply for unit W only.

Cemu passed 9,643 checks across 11 suites. With forced RGBA8 and a 512 MiB MEM2 reservation, one run exited with 0xC0000005 after 383 race frames. A repeat completed 853 race frames with zero rejected NV2A methods, dropped frames or AX underruns and six SSL starvation events. Both logs reported CPU mode 3. Long-run stability and timing on hardware still need verification.

When MEM2 accounting is unavailable, simultaneous temporary blocks establish a conservative lower bound before guest startup. The cache can retain 256 MiB with 512 MiB available. Allocation pressure reduces that limit. The 2,048 entries are populated on demand. The tex_cache eviction total includes retired movie images. Compare its delta during a stable scene. The runtime_progress breakdown separates exact snapshot checks, cube publication, upload work and publication flushes from remaining lookup and view setup. With 512 MiB held in Cemu the measured allowance was 196 MiB and the 9,645 checks passed.

Queued draws can pin immutable BC and P8 sources after exact checks of all packed levels and palette bytes. The presenter can then reuse the decoded texture without another full comparison. The tex_cache records include bc_pins and p8_pins per sampled frame. Validation on the producer contributes to tex_decode_us, so compare total tex_us across builds. A cube binding can be reused only after a successful draw with the same six render targets and unchanged binding epoch. Index rebasing handles aligned pairs, odd tails and unaligned streams.

A forced RGBA8 Cemu run with 512 MiB reserved passed 9,660 checks in the accompanying regression. The separate race run presented 855 race frames at 5.90 FPS with 102 uploads, no rejected NV2A methods or dropped frames, four SSL starvation events and no AX underruns. Average texture work was 26.80 ms and vertex submission was 21.74 ms per frame. These are emulator measurements. Verify the actual budget and frame timings on the console using tex_budget, tex_cache and runtime_progress.

### Guest timing in runtime_progress

The CafeOS cached-context prologue records completed sub_* calls. The hot_scene label follows the most recent successful XMV, RWS or BGV open. Each top10 entry contains the function name, completed calls and accumulated self microseconds separated by colons. The interval covers all guest workers and can straddle a scene change. Nested translated calls, kernel dispatch and synchronous DMA are excluded. Scheduling stalls can still count. These wall times cannot be summed to reproduce guest_us. Rebuild all generated objects after changing the context ABI.

Texture preparation includes producer-side comparisons and snapshot construction even on GPU cache hits. The tex_cache diagnostic now includes bc_verify_us for compressed source verification on the sampled frame. Row probes reject mismatches early. New source bytes must still pass exact validation, including mip tails. Different sampler views may pin the same immutable source. The pressure regression passed 9,668 checks.

### Profile-guided vector paths

The CafeOS fold pass recognizes complete SSE plane tests and 64-byte MMX streaming copies. It keeps intermediate registers, loads before stores, and falls back to individual accesses across page boundaries. The Q15 video helper specializes zero fill with replicated scale and bias. Raw 32-bit Morton sources can share exact snapshots like compressed data. The historical bc_pins and bc_verify_us counters now cover both raw paths.

Cemu passed 9,673 checks across 11 suites. With a 512 MiB reservation and expanded RGBA8 uploads, two instrumented race samples (102 and 101 frames) measured 6.30 and 7.13 FPS. Guest time changed from 87.78 to 69.41 ms and texture preparation plus binding from 31.17 to 31.02 ms. The intro sample slowed from 7.74 to 7.11 FPS. These single runs include profiler overhead and do not establish hardware performance.

### Optional guest profiling and texture reuse

Retail and LAN builds default to `top10=off`. To collect guest self time, add `-DXR_PROFILE_TOP10=1` to the C compiler flags for the entire build including generated chunks, core and default entry. Rebuild them together. Frame phase timers stay enabled in either mode.

Texture source buckets retain colliding addresses until the last owning sampler is evicted. Packed Morton mip chains and signed bump maps can reuse decoded pixels after exact validation of their original bytes. Additional retained storage counts against the cache budget. The Cemu regression passed 9,682 checks including collision and mip mutation tests.

### Optional game HLE hooks

Copy [game_hle_hooks.c.example](tools/recomp-cafeos/game_hle_hooks.c.example) to the port's extra C sources as `game_hle_hooks.c`. Link that object directly. Default main calls the optional `bool game_hle_hooks(void)` after generated functions register and before sealing. Custom launchers can call `xr_icall_install_hle(table, game_hle_hooks)` at the same point. Inside the callback use `xr_register_hle_hook(va, native_fn)`. A missing VA, kernel token, null function, duplicate or failed callback aborts the entire transaction. Each table owns its replacements. The callback must finish synchronously on its installer thread.

The native function has the generated `void(void)` ABI. Preserve guest registers and stack cleanup, including the return address. Indirect calls retain the dispatcher's execute permission checks. Direct C calls bypass that table. To cover them, run `python tools/recomp-cafeos/prepare_hle.py path/to/gen 00012340` after code generation for the selected hexadecimal addresses. Rebuild the changed chunks. Guards fall through to translated code when no replacement is installed. Leave unrelated entries untouched. Only register implementations validated for the exact guest build and calling convention.

The example is not linked into the sample builds. Cemu passed 9,698 checks across 11 suites. A separate run with expanded RGBA8 and 512 MiB held completed 105 race frames with no render errors or AX underruns and one SSL starvation. All 188 progress samples reported `top10=off`.

### Static texture verification

After two consecutive exact checks on separate frames, eligible sources of 4 KiB or more use five word probes. Full comparisons are staggered every 16 frames and resume after gaps. Interior edits outside these probes may take up to 15 frames to appear. Current and previous color target tiles, single-level uncompressed images and palettes retain exact comparisons. The diagnostic `static_hits` counts sampled checks. The per-frame `bc_verify_us` sample is already included in producer texture preparation.

Cemu passed 9,705 checks and 93 race frames under 512 MiB pressure with expanded uploads. The final zero-upload frame had 99 sampled checks and 89 microseconds of raw verification. Average race texture time did not improve in that run.

### Vertex submission on CafeOS

Dense matrix draws validate and rebase indices in one pass. The producer uses a reusable bitset for sparse draws and allocates draw records in frame-owned pages of 32. Vertex fetch views span up to 128 KiB for adjacent compatible draws. The producer still flushes each arena run before publication, and GX2 invalidates the run before use.

Cemu passed 9,712 checks across 11 suites. With 512 MiB held and forced RGBA8 uploads the final race window covered 90 frames at 7.43 FPS. Compared with the pre-cycle run, mean vertex submission fell from 17.26 to 13.42 ms and attribute binds per thousand arena draws fell from 203 to 74. Both runs used one arena flush per race frame. Mean texture time changed from 30.55 to 29.12 ms. The final run recorded one SSL starvation, zero AX underruns and no dropped frames. These are separate emulator runs with varying workloads. Hardware timings require another console run.

### Level IRQ contention on CafeOS

The cooperative interrupt pump defers a busy interrupt lock without
acknowledging the device. The next pump checks the pending level again.
KeSynchronizeExecution still runs its callback under the interrupt lock.
Explicit guest LOCK operations now wait on a scheduler mutex instead of
polling. The single-word PowerPC CAS retains sequential consistency.

The services test uses a second guest thread for ordinal 153. It verifies
32 rounds of voice completion on APU vector 5, deferred delivery during
the callback, exactly one ISR after release, guest CAS and stack and IRQL
restoration. Cemu passed 9,958 checks in 11 suites.

A separate game fixture with a 512 MiB MEM2 reservation passed loading
and ran 542 race frames with 80,750,648 accepted NV2A methods, no rejected
methods, dropped frames, render errors or AX underruns. The race window
measured 5.69 FPS versus 5.70 previously. SSL starvation events rose from
8 to 48 overall, including 40 before the race. The race window alone had
8 in each run. These are single runs. The physical console stall near
LoadScrn.bin remains to be retested. A stationary last callback address
does not establish ownership of any host lock.

### Display-only YUV420p

Publish tightly packed, even planes up to 640×480 with `hal_xr_yuv420_publish` only when the guest does not read the RGB result. The matching linear 0x12 modulate draw consumes three flushed R8 surfaces and a limited-range BT.601 pixel shader. Commands pin separate generations until retirement. Storage grows on demand up to 100 slots (about 44 MiB of payload at 640×480). Fall back to CPU conversion if publication fails. The adapter contract submits two generations at one offset.

### Espresso vertex submission

Dense matrix draws pack up to 32 vertices at a time. The adapter uses PowerPC dcbz only on entire 32-byte cache lines inside its own MEM2 output slice. The existing run-level flush, GX2 attribute invalidation and retirement fence still protect the GPU. Clip and scaled color stores use ordered float range checks. Cemu run 516 passed 10,092 checks across 11 suites including matrix parity, nonfinite input and two queued YUV generations.

### Indexed fog geometry

The lowered array path stores a 16-bit generation and a 16-bit dense vertex slot together for each guest index. It clears the 256 KiB table on wrap. This removes the previous-index and remap lookups on repeated corners. All matrix draws use the same vertex math as the reference implementation. The GX2 packing loop specializes the single-UV case with fog enabled.

A separate CPU fog branch matched 262,144 vertices byte for byte in Cemu run 522. It was removed after alternating both implementations on the same draws in run 525 revealed a slowdown. The regular build keeps the original frame fence and cache publication.

Cemu run 527 alternated the tagged remapper and the previous implementation on identical draws. After loading the track it compared 57 groups of 512 batches without a mismatch. Timings were within 1% of each other. This is not a measurement of console frame rate. Run 526 passed 10,096 checks in 11 suites. Neither the dual execution nor scripted input is included in the release packages.

## Texture lifetime and critical sections

Linear RGBA movie frames can reuse an owned GX2 allocation after its last
reader retires. Refresh requires one mip, a matching pitch and an exact
byte count. The upload flushes CPU writes and invalidates texture state.
Borrowed images and active snapshots are ineligible. Separate samplers
can retain the same immutable BC source after a byte comparison.

Guest critical sections use an address index with collision chains.
Uncontended and recursive entries try the mutex under the registry lock.
Contended entries release the registry before waiting. Repeated polling
without presentation progress can back off up to 0.8 ms after releasing
all guest sections. The LAN trace stopped presenting at frame 1775 while
the guest kept polling. This mitigation still needs a long hardware run.

Cemu regression 538 passed 10,111 checks in 11 suites, including hash
collisions and linear texture refresh guards.

### Single-bank SSL recovery

A streaming voice can consume a refilled alternate bank even when the selected descriptor is empty. Bank selection, sample position and completion are committed together after sink acceptance. The Cafe contract covers eight B segments with A empty, a rejected mix and a single completion. Repeated polling of the same released critical section backs off every 128 polls after four sustained bursts, only outside other owned sections.

### Idle traps and stream restarts

The MCPX front end keeps FEDECMETH and FEDECPARAM stable until the ISR has both acknowledged ISTS and released the trap in FECTL. Interleaved PIO still executes. The Cafe test models a guest handler reading the idle handle after an unrelated write, unlinking the old voice and starting fresh B-only PCM. It also checks the opposite acknowledgment order. Cemu run 554 passed 10,154 checks in 11 suites.

For streaming diagnostics, compare ssl_stop, apu_voice_idle, ssl_idle_ack (reads mask 1 for method, 2 for argument), wavebank_read and the next apu_voice_on. Wave bank reads are sampled at the first request, every 64th request and on short/error returns. Track selection remains guest-owned. An idle voice alone cannot establish end of track or authorize replay.

### Stopping a voice during a sound bank change

A VOICE_OFF clears ACTIVE_VOICE (0x00200000) and completes the DMA notifier once. On the next VP walk the APU corrects a stale descriptor write that restored ACTIVE without VOICE_ON. DirectSound can acknowledge the front-end trap while its voice manager is busy, before unlinking the voice. An inactive non-persistent voice still on the list can signal idle again after both ISTS acknowledgment and FECTL release. New stops take priority. Unlinking or restarting retires the retry, and a retry never consumes another SSL packet.

For a stop pending longer than 100 ms, look for `telemetry=apu_stop_wait` with the handle, descriptor state, active mask, lock, trap count and FE registers. The Cemu core contract exercises stale ACTIVE, an ignored first trap, a second voice, the DMA and SSL counters, unlink and restart. Run 569 passed 10,173 checks across 11 suites.

### Drained SSL streams

Ports can opt a voice into refill recovery with `xr_apu_watch_ssl`.
The callback runs under the APU lock. It must be a nonblocking read
of a nonzero producer generation that changes on reopen and becomes
zero on EOF. No port-specific handle is built into the mixer.

A committed final bank arms a retry after 100 ms of mixer time if both
banks stay empty. Subsequent retries back off to 500 ms and 2 s. The
APU reasserts the front-end IRQ. If a driver marks an outstanding
completion busy (`8001`), a conditional atomic update restores `0101`
without touching the two preceding bytes.

There is also a persistent-stream notification for an empty FIFO head.
Some drivers stop at a busy first bank and never examine the completed
second bank. When both segment counts are zero, the mixer can signal
the empty head if it still reads `8001` and the peer alone owns a
completion marked `0101`. This works in either bank order. It leaves
a fresh `8000` and a fully retired pair alone. A paused or locked voice
cannot retry. Release, stop, rebind, EOF and source changes cancel the
watch for that drain. Retries consume no PCM and never increment the
packet counter.

`ssl_refill_irq` logs the two status words before repair. `outstanding`
and `repaired` are bit masks (A = 1, B = 2). For example,
`bank=0 outstanding=2 status_a=8001 status_b=0101 repaired=1 empty_head=1`
signals the empty A head in front of completed B. `ssl_refill_resumed`
requires newly accepted PCM on the same source. The Cemu core contract
covers both orders, fresh status words, packet accounting and distinct
stereo samples after refill.

The expanded Cemu 2.6 regression passed 10,344 checks across 12 suites,
including 701 core checks. A separate end-to-end test lost the A status
with B completed. Before the fix 16 IRQ retries left the producer blocked.
With the fix the first retry restored A and 32 new PCM frames advanced.

The Cemu core contract (run 575, 583 checks) drops a completion,
overwrites its status, services a new bank on the retry, and verifies
new PCM, retirement and cancellation at EOF and source replacement.

### Nonempty SSL banks and invalid segments

The mixer validates each scatter/gather entry before sampling it. A
missing descriptor, zero or out-of-range sample address, zero length,
unmapped data or a cursor at or past the end retires just that segment.
The next segment starts at offset zero. A valid transition keeps its
fractional pitch. A mismatched PCM format or unsupported pitch gets
100 ms to settle. The same watchdog covers a stationary cursor during
accepted periods. Pauses, locks and restarts cancel the deadline.

Look for `telemetry=ssl_segment` with the voice, bank, segment, cursor,
descriptor address and word, PCM address, frame count and reason.
A missing completion mapping reports `wait_notifier` and retains the
bank for retry. Ownership, offsets and IRQs commit only after the audio
sink accepts the period. The empty-bank refill mechanism is separate.

The Cemu core fixture reaches frame offset 33 via a fractional pitch,
then damages bank A with one segment while B has seven. Eight cases
exercise invalid spans, lengths and stale format, an AX rejection,
the first stereo words in B and exactly one completion per bank.
