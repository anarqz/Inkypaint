# Splatoon 3 (`0100C2500FC20000`)

The PC runner targets 11.3.0 (`v2752512`) with SDK 20.5.22. On Windows it has reached character creation, the tutorial, the city and battles. On Linux, an RX 6600 tester reached the title screen with black map geometry. [Windows build and debugger steps](../../../build.md) · [PC handoff](../../../HANDOFF.md)

## Found on this game

- [Vulkan passes reload attachments in the same layout](../../../docs/reference/rendering.md#vulkan-passes-reload-attachments-in-the-same-layout).
- [Texture readbacks published before CPU-visible events](../../../docs/reference/nvn-objects.md#texture-readbacks-published-before-cpu-visible-events).
- [Async Vulkan buffer retirement follows submitted fences](../../../docs/reference/rendering.md#async-vulkan-buffer-retirement-follows-submitted-fences).
- [Vulkan allocation pressure during startup](../../../docs/reference/rendering.md#vulkan-allocation-pressure-during-startup).

## Open

The AMD map and enemy-ink fixes need gameplay confirmation. The RX 5700 XT tester reported a VRAM spike and driver reset during startup and the log ends before Vulkan reports an error. [AMD tester report](../../../HANDOFF.md#fedora-build-and-rx-5700-xt-startup-report)
