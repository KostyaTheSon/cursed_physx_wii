# Cursed Ass PhysX Demo (Wii)

So... what did we get something for the TEV? And of course, the infamous 2014 NVIDIA NextGen PhysX Demo! It includes a... you already know in the `meta.xml`.

All the fluid physics and 3D density smoothing run on ATI Hollywood's fixed-function **TEV (Texture Environment)** combiners at a locked **60 FPS** on real 2006 Nintendo Wii hardware—no programmable shaders, no compute units, just pure TEV abuse.

## How It Works

All 1,024 particles are packed into a `64x16` `RGBA8` tile and run through 5 hardware TEV passes every frame:

1. **Drag** — multiplies `(vx, vy, vz)` by damping constants so droplets don't fly off into space.
2. **Gravity** — pulls `vy` down and clamps terminal velocity using `GX_TEV_COMP_R8_GT`.
3. **Position Integration** — steps `(x, y, z)` forward with quantized `v * dt` deltas.
4. **Basin Bounds** — swaps channels (`GX_TEV_SWAP1` / `SWAP2`) to keep particles inside the walls and floor.
5. **Sphere Collision** — checks squared distance `(dx² + dy² + dz²) * 4` against both spheres across 11 chained TEV stages.

From there, the particles get binned into a `24x48x24` grid packed into a `240x120` (`10x5`) TEV atlas, smoothed in hardware with bilinear filtering (`GX_LINEAR`), and meshed with Surface Nets + a 3-stage specular TEV shader.

There's also a MEM2-backed tiled `.ppm` renderer (`SYS_AllocArena2MemLo`) that splits the camera frustum into `640x480` tiles with a 4px guard-band overlap so you can export seamless screenshots up to **16K (`15360x11520`)** straight to your SD card.

## Wiimote Controls

- **B** — Toggle X-Ray visualizer (1,024 particle velocity streaks + live 48-slice TEV density atlas)
- **1** — Open/close the `.ppm` render menu (pauses physics & audio)
- **2** — Hide/show the HUD for clean screenshots
- **D-Pad** — Orbit & tilt the camera 360° (or change Width/Height in the `.ppm` menu)
- **+ / -** — Zoom in / out
- **A** — Reset simulation & 48 kHz audio (or save `.ppm` to `sd:/` when in the render menu)
- **HOME** — Exit back to the Homebrew Channel

## Building

Requires `devkitPPC`, `libogc`, and `libfat`:

```bash
make clean && make
cp cursed_physx_wii.dol apps/cursed_physx_wii/boot.dol
```

Copy `apps/cursed_physx_wii/` to `sd:/apps/cursed_physx_wii/` on your SD card and launch it from the Homebrew Channel.
