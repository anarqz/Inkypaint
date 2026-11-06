# Raiders boot compatibility audit

This audit compares the working Eglantine boot path with Inkypaint's runtime before another game compile. It records required behavior and remaining gaps; it does not equate an emulator's placeholder response with a confirmed console protocol.

## Reproduce the reference inventory

```sh
python3 tools/eglantine_boot_audit.py /path/to/eden_log.txt --seconds 60 --out /private/path/boot-audit.json
```

The inspected log identifies Eglantine `nx2-f1f2c8bc52-nx2`. Its first 60 seconds contain 17,754 service/kernel log events and 83 distinct source-method pairs. The source comparison uses the clean local Eglantine checkout at `7e976fab25`; these are different revisions, so source-only behavior is distinguished from observed calls. Eglantine now lives at <https://github.com/GRID0-net/GRID0-eglantine>.

The inventory deliberately omits log payloads, credentials and full messages. Missing entries mean only that this log window did not record the operation. Normal SVC calls were not all enabled in this log, so this is not an exhaustive syscall trace.

## Compatibility matrix

| Area | Reference evidence | Inkypaint status and next work |
|---|---|---|
| CPU authenticated returns | Raiders loader executes `RETAB`; SDK uses PAC/AUT hints. | Implemented with authentication disabled at EL1; step and whole-function tests pass. Enabled-key authentication remains outside this model. |
| CPU RCpc loads | Static executable scan finds LDAPR-family instructions throughout main and SDK; a live boot reached LDAPRB. Arm's Cortex-A78C profile includes RCpc. | CPU profile corrected; diagnostic module compiled with RCpc enabled. Original Switch feature gating remains tested. |
| CPU pointer stripping | Loader's return-address validation executes XPACLRI; SDK also contains XPACI. | Implemented and tested for 39-bit Switch 2 canonical addresses; the refreshed diagnostic module proceeds through startup. |
| CPU generic PAC | Static SDK scan finds PACGA. This is distinct from disabled-key PAC/AUT hints. | Implemented QARMA5 with the virtual CPU model's immutable zero APGA key; published cipher-vector and AOT/JIT instruction tests pass. Address authentication remains disabled separately. This is not a recovered game or device key. |
| Application CPU cores | Raiders NPDM permits cores 0–5; a live worker requests affinity bit 5. | Expanded scheduler storage to eight cores, with per-platform NPDM validation retaining the original four-core limit for Switch. Core-5 contention/migration tests pass; live startup now accepts the 0x3f application mask and proceeds to resource loading. |
| SDK identity | SDK middleware label is `nnSdk-Generic_21_4_4`. | Parser now recognizes it; regression tests pass. Recognition alone does not verify every SDK structure layout. |
| Process queries | Eglantine boot requests InfoType 29–33. Its graphics emulation reserves a remote region. | Native NVN owns host graphics resources, so there is no guest remote allocation; explicit zero region/usage and 4 KiB guest-page answers pass validation tests and the next live boot reached applet initialization. Do not copy Eglantine's remote addresses into a different memory model. |
| Application proxy opening | `appletOE` command 10 returns the application proxy, like command 0. | Implemented and tested through IPC dispatch. Live boot proceeds to further applet calls. |
| Additional applet objects | Proxy command 40 returns an opaque interface; 60 returns the graphics-scale controller. | Both now return actual interface objects. Command 40's name/operations are UNCONFIRMED, and unknown operations explicitly fail. Tests check object lifetime and the scale controller's 12-byte reply. |
| Applet scalar replies | ApplicationFunctions 320/321 return u16/u8; Eglantine returns zero. | Explicit widths and initialized values implemented and tested. Meanings remain UNCONFIRMED; these responses are emulator-reference behavior, not a claim about Nintendo's service semantics. |
| Graphics scale | Eglantine's reconstructed controller command 10 supplies 10 plus two zero words; SDK accepts 10/20/30. | Base mode reply implemented. Meaning of the trailing words remains UNCONFIRMED. |
| Audio service entry | Switch 2 `aud:u` command 2 returns the existing audio renderer manager; command 1 exposes audio output. | Added typed entry point reusing the implemented manager lifecycles. Factory/IPC tests pass. A later live trace shows command 2 has zero input bytes; its declaration now follows that trace. Command 1's selector remains UNCONFIRMED. This does not establish audible Raiders playback yet. |
| Built-in fonts | Live boot uses pl command 2010 with a four-byte request and then command 2000 for shared memory. | Added typed 24-byte descriptor replies and shared font memory using the existing licensed stand-ins. Compact zero-type/zero-flag input works in a fresh boot, which advances into audio initialization. Nonzero input type/flag numbering remains UNCONFIRMED. Generated IPC layout and font range tests pass. |
| Audio device controls | Boot queries/sets output-volume auto-tuning. | Still requires explicit state/behavior review; generic success is not evidence of implementation. |
| Graphics boot | SelfController 2000 supplies a raw graphics session. Boot uses gsv TIPC 115, 201/202/204, 401/402/497, 1101/1102, 1402 and 1501/1502. | Added SDK 21.4.4 native graphics lifecycle hooks for allocator registration, initialization, finalization and pool accounting, including the remote (null, 0) pool form seen live. Their lifecycle and buffer-boundary tests pass. The gs lifecycle check now consults the native record instead of the SDK backend flag, and live startup proceeds to native NVN device/window creation. Remaining private SDK paths may still require review; no raw graphics session has been fabricated. |
| Display service | Boot obtains `vi2` interfaces and uses their command chains. | SDK 21.4.4 native display hooks now cover all 13 display functions imported by main, plus teardown. They use process-owned opaque tokens and the existing real vsync kernel event; SDR/VRR capability replies match the current native swapchain. Lifecycle/event/output-boundary tests pass, and a live boot creates a three-texture NVN window. Gameplay and frame presentation remain unverified; extended interval hints are recorded while NVN controls native pacing. |
| Driver metadata | NVN2 procedure table has 731 entries; API is 231.39. | Version reader fixed to stop at RETAA/RETAB instead of reading the next function. Regression tests pass. New procedure signatures and object footprints still need verification. |
| NVN2 program builder | Live boot calls ProgramBuilderSetDefaults/SetShaders and InitializeFromBuilder; SDK 21.4.4 setters and getters reveal the field widths and offsets. | Builder state, device preservation, debug metadata, sample shading and native initialization are implemented and tested. Ray-tracing and subroutine requests are retained as metadata but explicitly refused at initialization. Live boot advances into shader archive loading. |
| Shader controls and ISA | NVN2 uses a different control-section layout and 128-bit Ampere instructions. | Compact version-201 vertex/fragment/compute controls now parse, and source ISA survives deferred binds and replay. The adapted Eglantine Ampere lowerer is connected to graphics/compute shader loading, with ScarletNX-specific scheduling/relocation tests and source-byte cache invalidation. Task/mesh pseudo-operations and differing bound texture banks are explicitly rejected pending support. Live boot passes the old shader-archive crash, but no rendered Raiders frame is verified yet. |
| Memory capacity/layout | Reference implementations use a Switch 2 application pool and larger virtual regions. | Added a 16 GiB heap region and the reference emulator's 9809 MiB application pool for Raiders; the exact hardware pool remains UNCONFIRMED. Allocation/accounting tests pass and a live diagnostic boot now allocates its 3200 MiB heap. That retry disables automatic host-memory fitting with a command-line override: fitting below the game's fixed 6480 MiB reservation still needs a policy before default launch is ready. Physical memory demand during gameplay is not established. |

## Next verification gate

Finish the remaining CPU and graphics-initialization decisions identified above, then refresh the diagnostic module once and retry on workspace 1 using an isolated copy of the Eglantine save. A successful compile or service unit test is not boot or gameplay proof. Keep the existing optimized artifact and original save intact.

### Texture initialization trace

`nvnDeviceGetFlags` now returns the flags retained by native device initialization, matching the existing builder getter's representation. UNCONFIRMED: the NVN2 getter's one-device-pointer/32-bit-return ABI follows the API naming and existing flag representation; a static driver body or call-site argument/result trace should confirm it before claiming validated support. This addition has not been built or run under the static-only constraint.

The `tile-writes` diagnostic reached repeated 16-byte BC-format (`0x4b`) reads from one texture at `(0,0,0)`.
Matching writes advanced along another texture's right edge: `(8188,3956,0)` at write 1024 and
`(8188,8052,0)` at write 2048, each `4x4`. This establishes progress through border tiles; it does not establish
completion of initialization or a rendered frame. The original helper request logged earlier used the opposite
source/destination labels; the NVN API read/write traces above identify the actual direction.

The run's process was absent on inspection, but its wrapper did not leave an exit-status file. Do not count that
run as a clean exit. Future performance work must preserve repeated-read visibility when the source changes;
a cached block without invalidation is not equivalent to NVN readback semantics.
