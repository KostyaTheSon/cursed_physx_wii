# Cursed Ass PhysX Demo (Wii) — Fluid Physics on TEV 🍑💦

A 100% serious, scientifically rigorous port of the infamous 2014 Nvidia NextGen PhysX demo to a **2006 Nintendo Wii**, featuring... an ass shitting on a basin, and **1,024 fluid particles screaming for mercy inside ATI Hollywood's fixed-function Texture Environment (TEV) unit** at a locked **60 FPS** on real hardware.

Zero programmable shaders. Zero compute units. Just pure, unadulterated TEV abuse.

## How We Gaslit a 2006 Fixed-Function GPU Into Doing Fluid Physics

Instead of letting TEV draw Mario Kart textures like Nintendo intended, we packed **1,024 active particles** into a `64×16` `RGBA8` tile and forced Hollywood through a **5-pass hardware TEV GPGPU torture chamber** every single frame:

1. **Pass 1 — 3D Exponential Drag**: Multiplies quantized `(vx, vy, vz)` channels by drag constants in TEV color stages so droplets don't achieve low-Earth orbit.
2. **Pass 2 — Gravity & Terminal Velocity**: Subtracts downward acceleration and clamps `vy` with `GX_TEV_COMP_R8_GT`.
3. **Pass 3 — 3D Euler Position Integration**: Adds quantized `v * dt` velocity deltas straight into particle positions.
4. **Pass 4 — Basin Wall & Floor Clamping**: Swaps color channels (`GX_TEV_SWAP1` / `GX_TEV_SWAP2`) and runs `R8_GT` bounds checks so the box actually holds liquid, stamping floor-hit flags into alpha.
5. **Pass 5 — 11-Stage Dual-Sphere SDF Collision**: Evaluates `(dx² + dy² + dz²) * 4` across 11 chained TEV stages to detect when droplets smack into the cheeks.

### Other Questionable Engineering Decisions
* **48-Slice TEV Density Atlas (`240×120` `RGBA8`)**: Packs a `24 × 48 × 24` voxel grid into a `10×5` slice atlas and runs a hardware bilinear (`GX_LINEAR`) TEV smoothing pass.
* **Surface Nets & 3-Stage Subsurface Specular Shader**: Extracts an isosurface mesh with aggressive underwater/wall-face culling so physical Wii silicon stays locked at **60 FPS** even when the box is full.
* **State-Isolated `render_system` + 16K Tiled `.ppm` Renderer**: Uses MEM2 (`SYS_AllocArena2MemLo`) strip buffers and 4-pixel EFB guard-band overlap (`guFrustum`) to render completely seamless screenshots up to **16K (`15360×11520`)** straight to your SD card (`sd:/physx_<W>x<H>_<N>.ppm`). Yes, 16K on a 480p console.
* **Synced 48 kHz AESND Audio**: Uncompressed pouring SFX locked 1:1 to `simFrame` (and pauses politely while you render 16K screenshots).

## Wiimote Controls

| Button | What It Does |
| :--- | :--- |
| **B** | Toggle **X-Ray Visualizer** (1,024 glowing velocity streaks + live 48-slice TEV density atlas) |
| **1** | Open/close **16K Tiled `.ppm` Render Menu** (pauses physics & audio) |
| **2** | Toggle **HUD** on/off for clean screenshots |
| **D-Pad** | Orbit & tilt camera 360° (or dial in custom Width/Height in the `.ppm` Render Menu) |
| **+ / -** | Zoom in / out |
| **A** | Reset simulation & audio (or save `.ppm` to SD card when in Render Menu) |
| **HOME** | Escape back to the Homebrew Channel |

## Building (devkitPPC / libogc)

```bash
make clean && make
cp cursed_physx_wii.dol apps/cursed_physx_wii/boot.dol
```

Drop `apps/cursed_physx_wii/` onto `sd:/apps/cursed_physx_wii/` and launch via the **Homebrew Channel**.
