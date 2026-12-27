# Splatoon 3 (`0100C2500FC20000`)

The PC runner targets 11.3.0 (`v2752512`) with SDK 20.5.22. On Windows it has reached character creation, the tutorial, the city and battles. On Linux, an RX 6600 tester reached the title screen with black map geometry. [Windows build and debugger steps](../../../build.md) · [PC handoff](../../../HANDOFF.md)

## Found on this game

- [The PC native mouse camera and ui2d hooks covered two builds](../../../docs/reference/services.md#the-pc-native-mouse-camera-and-ui2d-hooks-covered-two-builds): 12.0.0 has them too.
- [A Steam Deck under Steam Input sends no motion](../../../docs/reference/services.md#a-steam-deck-under-steam-input-sends-no-motion).
- [The PC mouse did not aim](../../../docs/reference/services.md#the-pc-mouse-did-not-aim): on a build without the camera hooks the mouse now aims through motion.
- [A 16:10 screen was letterboxed, then cut at the sides](../../../docs/reference/rendering.md#a-1610-screen-was-letterboxed-then-cut-at-the-sides): the Steam Deck fills its screen in Dynamic aspect; edge UI stays in 16:9 (open).
- [PC online gate refused the LinkSol domain when the server was given as an address](../../../docs/reference/services.md#pc-online-gate-refused-the-linksol-domain-when-the-server-was-given-as-an-address).
- [A plaza post failed on the account's cached Nintendo Account info](../../../docs/reference/services.md#a-plaza-post-failed-on-the-accounts-cached-nintendo-account-info) and [libcurl's TLS handshake failed after it had succeeded](../../../docs/reference/services.md#libcurls-tls-handshake-failed-after-it-had-succeeded): plaza drawing posts work on the PC runtime (resolved; 12.0.1, Linux).
- [PC boot stalled by a shader translator that could not start](../../../docs/reference/shaders.md#pc-boot-stalled-by-a-shader-translator-that-could-not-start).
- [PC Vulkan cached images outlived their memory pools](../../../docs/reference/rendering.md#pc-vulkan-cached-images-outlived-their-memory-pools) (fix awaits a long-session check).
- [Vulkan descriptor reuse can keep a depth attachment read-only](../../../docs/reference/rendering.md#vulkan-descriptor-reuse-can-keep-a-depth-attachment-read-only).
- [Vulkan presentation can block recording on a shared queue](../../../docs/reference/rendering.md#vulkan-presentation-can-block-recording-on-a-shared-queue).
- [Vulkan uniform shadows can survive the submission that built them](../../../docs/reference/rendering.md#vulkan-uniform-shadows-can-survive-the-submission-that-built-them).
- [GPU texel reads follow the texture view](../../../docs/reference/nvn-objects.md#gpu-texel-reads-follow-the-texture-view).
- [PC boot spent in three file opens per translated shader](../../../docs/reference/shaders.md#pc-boot-spent-in-three-file-opens-per-translated-shader): 25 s to the first window from a library on an ntfs-3g drive (12.0.1, Linux).
- [PC recompiles lifted unchanged game modules](../../../docs/reference/packing.md#pc-recompiles-lifted-unchanged-game-modules).
- [Linux RomFS reads shared a single stream cursor](../../../docs/reference/services.md#linux-romfs-reads-shared-a-single-stream-cursor).
- [The first linear texture refresh reuploaded the atlas](../../../docs/reference/rendering.md#the-first-linear-texture-refresh-reuploaded-the-atlas).
- [AppImage shader extraction cannot import LZ4](../../../docs/reference/packing.md#appimage-shader-extraction-cannot-import-lz4) (resolved).
- [UBO address changes forced identical Vulkan descriptor writes](../../../docs/reference/rendering.md#ubo-address-changes-forced-identical-vulkan-descriptor-writes).
- [A pool switch replaced the whole texture resolution cache](../../../docs/reference/frame-rate.md#a-pool-switch-replaced-the-whole-texture-resolution-cache).
- [A draw waited for a pipeline behind the whole compile queue](../../../docs/reference/frame-rate.md#a-draw-waited-for-a-pipeline-behind-the-whole-compile-queue).
- [A model missing with no line saying why](../../../docs/reference/frame-rate.md#a-model-missing-with-no-line-saying-why).
- [Every draw re-read its uniforms from guest memory](../../../docs/reference/frame-rate.md#every-draw-re-read-its-uniforms-from-guest-memory).
- [Every AppImage recompile rebuilt all 542 lifted chunks](../../../docs/reference/packing.md#every-appimage-recompile-rebuilt-all-542-lifted-chunks).
- [A program whose stage is missing drew with the stages that loaded](../../../docs/reference/frame-rate.md#a-program-whose-stage-is-missing-drew-with-the-stages-that-loaded).
- [A pool created again forgets which textures it filled](../../../docs/reference/nvn-objects.md#a-pool-created-again-forgets-which-textures-it-filled).
- [A key cache keyed by shader storage returned another variant's key](../../../docs/reference/shaders.md#a-key-cache-keyed-by-shader-storage-returned-another-variants-key).
- [Vulkan replay repeated buffer lookup and vertex setup](../../../docs/reference/frame-rate.md#vulkan-replay-repeated-buffer-lookup-and-vertex-setup).
- [The Windows Vulkan replay timer fails to link](../../../docs/reference/frame-rate.md#the-windows-vulkan-replay-timer-fails-to-link).
- [Vulkan presentation competed with rendering for frame slots](../../../docs/reference/frame-rate.md#vulkan-presentation-competed-with-rendering-for-frame-slots).
- [Vulkan passes reload attachments in the same layout](../../../docs/reference/rendering.md#vulkan-passes-reload-attachments-in-the-same-layout).
- [Dynamic aspect backing exceeds the guest graphics heap budget](../../../docs/reference/rendering.md#dynamic-aspect-backing-exceeds-the-guest-graphics-heap-budget).
- [Ultrawide presentation stretches layout draws](../../../docs/reference/rendering.md#ultrawide-presentation-stretches-layout-draws).
- [Texture readbacks published before CPU-visible events](../../../docs/reference/nvn-objects.md#texture-readbacks-published-before-cpu-visible-events).
- [Command-buffer fences must reach guest sync objects](../../../docs/reference/nvn-objects.md#command-buffer-fences-must-reach-guest-sync-objects).
- [Async Vulkan buffer retirement follows submitted fences](../../../docs/reference/rendering.md#async-vulkan-buffer-retirement-follows-submitted-fences).
- [Vulkan allocation pressure during startup](../../../docs/reference/rendering.md#vulkan-allocation-pressure-during-startup).
- [Vulkan host memory imports and texture transfer ranges](../../../docs/reference/rendering.md#vulkan-host-memory-imports-and-texture-transfer-ranges).
- [AMD Windows depth/stencil clear fault](../../../docs/reference/rendering.md#amd-windows-depthstencil-clear-fault).
+- [AMD Windows clears depth and stencil with a draw](../../../docs/reference/rendering.md#amd-windows-clears-depth-and-stencil-with-a-draw).
- [Vulkan clears through compressed texture views](../../../docs/reference/rendering.md#vulkan-clears-through-compressed-texture-views).
- [AMD driver workarounds from Longshot](../../../docs/reference/rendering.md#amd-driver-workarounds-from-longshot).
- [AMD gather rounding at texel edges](../../../docs/reference/rendering.md#amd-gather-rounding-at-texel-edges).
- [Radeon attachment feedback and cold-cache draws](../../../docs/reference/rendering.md#radeon-attachment-feedback-and-cold-cache-draws).
- [Shader modules declare NaN and infinity kept](../../../docs/reference/rendering.md#shader-modules-declare-nan-and-infinity-kept).
- [Graphics pipeline libraries need independent interpolation](../../../docs/reference/rendering.md#graphics-pipeline-libraries-need-independent-interpolation).
- [A dynamic state named by two pipeline library subsets](../../../docs/reference/rendering.md#a-dynamic-state-named-by-two-pipeline-library-subsets).
- [A viewport or scissor larger than the render target](../../../docs/reference/rendering.md#scissor-larger-than-the-render-target).
- [A copy region outside its image](../../../docs/reference/rendering.md#a-copy-region-outside-its-image).
- [A depth or stencil copy that a driver does not blit](../../../docs/reference/rendering.md#a-depth-or-stencil-copy-that-a-driver-does-not-blit).
- [AOT fiber switches preserve the native continuation](../../../docs/reference/threads.md#aot-fiber-switches-preserve-the-native-continuation).

## RADV ink re-entry and decals (current)

An offline 12.0.1 range route paints, leaves the ink for about 2.6 seconds, and returns holding ZL. On the RX 5600 XT, the pre-fix snapshots showed the wake and part of the squid at the surface. Frames 2470 and 2530 after [resetting Vulkan uniform shadows on submission changes](../../../docs/reference/rendering.md#vulkan-uniform-shadows-can-survive-the-submission-that-built-them) show the squid submerged with the ink tank visible, in line with the December 5 runner. A repeat with physical input devices hidden also showed the squid submerged. The end positions and camera angles vary between runs.

The black decals come from [the default for an unwritten fragment input](../../../docs/reference/rendering.md#a-missing-fragment-input-can-need-a-zero-w). In the offline 12.0.1 title shot, the Hoian material wrote the black shapes after the surrounding walls rendered. Outputting the base texture alone showed the colored stickers. Replacing just its unwritten lighting weight restored the shaded decals. Using zero for all unwritten W inputs removed the submerged ink-tank gauge, so the profile limits the zero default to the measured shader location. On the RX 5600 XT the targeted change restored color on the plaza walls and the weapons-range walls. The squid still submerged after re-entry and the gauge was visible in both range comparison frames. The plaza's 30 fps target is intentional.

The test used an offline copy of the prepared save. The lobby disconnected before reaching Regular Battle or the locker room, so the magenta tile, locker sticker coverage and online match re-entry remain open.

With the fixed profile at 1920×1080, the weapons-range shooting and refill route averaged 16.67 ms per frame over frames 1921–2760, with a maximum of 16.71 ms. That timed stretch began after range entry and ran without screenshot capture. A trial that used page-indexed writes to rebuild inline uniform shadows raised median recording time from 4.73 to 4.91 ms across the same reporting windows and was dropped.

## Open

**Ink swimming is broken after leaving ink and returning** (reported in battle; squid at the ink
surface instead of submerged, ink wake still playing). Not reproduced by the offline `shoot-refill`
route in either `shader_spilling_rate` setting. The state is read back from the ink map, so the
readback paths are the place to look: [Where to look next for the ink state](../../../HANDOFF.md#where-to-look-next-for-the-ink-state)
lists the five places the guest can be left with stale ink bytes, the buttons to script the sequence
(ZL `0x100`), and how to dump frames. A `guest_sourced` guard on pool flushes (only images whose
contents came from guest memory are replaced) is in the tree but did not fix what the player sees.

**A Windows RX 570 (4 GB, AMD driver 2.0.279, 0.4.0) dies loading the city after the tutorial**
(reported 2026-12-16). The log stops at pool 1,811 of the city load, before any crash line; a Linux
run reaches 2,800–3,400 pools by the plaza. Leads: that run created 1.5 GB of CPU no-access pools,
which the runtime places in device-local memory, beside 1.4 GB of cached images on a 3.2 GB heap,
while Linux runs of the same build ask for CPU-cached pools (`0x64`/`0xa4`, not `0x61`/`0xa1`); the
player had changed graphics settings (14 quality hooks). Why the flags differ is open. The next log
from a build with the [Windows crash reporting](../../../docs/reference/rendering.md#windows-deaths-that-left-no-crash-report)
names the exit code; `DM_PC_NO_VRAM_POOLS=1` keeps those pools out of video memory as a test.


On 12.0.1 at 1280×720 with a Ryzen 5 5600X and RX 5600 XT (RADV 26.2.8), the
packaged Linux launcher ran a copied-save weapons-range route with
`DM_PC_ASYNC_PRESENT=1`, a warm pipeline cache, and scripted shooting and ink
refills. Over frames 2161–4800, the mean paced interval was 16.674 ms, median
Vulkan recording time was 7.78 ms, and the longest interval was 28.51 ms.
The 28.51 ms window had the same cache and pipeline counts as the preceding
window. Range entry also had a 465 ms hitch. The baseline script remained in a
heavier 50-pass scene, so its frame times cannot establish a speedup for this
weapons-range workload. Salmon Run pacing still needs an online run.

On Splatoon 3 12.0.1 at 1280×720 on the RX 5600 XT (RADV 26.2.8), a copied save
and a scripted city → Equip → city route reproduced the dark wipe and the black
frame on exit with a warm pipeline cache. Both the baseline and updated builds
showed Equip at frame 1160, a black frame at 1410, and the city at 1540. The
length of the black interval and the user's Salmon Run frame pacing remain open.
An exact byte comparison for dirty atlas bands was rejected after it scanned
the 20 MiB atlas more slowly than the prior hash on this machine.

On the RX 5600 XT with Mesa RADV 26.2.8, a paired offline 1080p character-creation route in 12.0.1
used the same starting pipeline cache for both runs. Across the six 120-present windows ending at
2520 through 3120, descriptor writes fell from 32,640 to 27,240 per window and median reported queue
wait fell from 5.56 to 1.89 ms. An 876 ms frame still occurred in the optimized run as cached textures
grew from 1,156 to 1,179. A separate upload trace found individual initial non-ASTC texture uploads
taking up to 43 ms. The cause of the 876 ms frame and sustained shooting and battle pacing are open.

The optimized runner's scripted tutorial entry at 1080p docked still recorded peaks above 22 ms.
Handheld mode rendered at 1280×720 and stayed below a 16.70 ms measured maximum across the nine
120-present windows ending at 4440 through 5400. Earlier windows still had spikes, including 19.68 ms
in the window ending at 4320. The docked TV picture setting changes the initial window dimensions
while the guest continues rendering at 1920×1080.

The RADV report needs a run with the float-controls declaration: the world drew black with monolithic
pipelines, and pipelines from libraries brought it back with green splotches and black flickers in the
distance. `DM_PC_NO_FLOAT_CONTROLS=1` turns the declaration off for a comparison run. The enemy-ink
state still reads wrong. The December 1 RX 5600 XT run logged no CPU-visible transfers on the traced
copy and clear paths. The occlusion log captured early reports of 0 and 52 samples, then hit its cap
before the later bursts of queries. The next run can trace those later results and show whether the
game uses recorded fences to wait for them.

The RX 5600 XT and the RX 5700 XT report the same device ID and driver, and the fault reproduces on a
development machine, so it can be chased without a tester. The GPU faults with
`VK_DEVICE_FAULT_ADDRESS_TYPE_WRITE_INVALID_EXT` a few pages past an image and the engine first sees
`VK_ERROR_DEVICE_LOST` at the next `vkCreateGraphicsPipelines`; the last draw is the ink-map program
`Hoian_Proc` (`98e2a4ad905ea380` / `3b71e49c04dd6edd`) into a mip-chained RGBA8 target. Ruled out by
run: `VK_EXT_robustness2`, concurrent pipeline creation, buffer and image retirement lifetimes,
device-local pools, feedback snapshots, and every AMD safe-mode gate (`DM_PC_AMD_FULL=1` faults the
same). Fixed and kept: the copy regions, the resolve legality check and the viewport/scissor clamp
above, none of which stops this fault. The validation layer loads now (manifest plus the registry
value described in [rendering.md](../../../docs/reference/rendering.md#the-validation-layer-and-an-elevated-loader))
and reports no VUID before the run stops, so the layer is a tool for API misuse only. The breadcrumbs
(`VK_AMD_buffer_marker`, `DM_PC_GPU_MARKERS=1`) put the fault at a **render-pass boundary**: the last
completed marker is a `pass end` in every run, whatever follows it. Next: name the pass in its marker,
then restructure that pass's store.
[RX 5700 XT logs](../../../HANDOFF.md#rx-5700-xt-depthstencil-clear-crash)
