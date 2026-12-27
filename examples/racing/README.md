# Fresco Grand Prix — car racing in Finte with Finter + Fresco

A complete 3-lap arcade car racing game that boots directly inside Finte as a
native ring-3 program on x86_64 (UEFI GOP, full-colour framebuffer).

- **Finter** (`race.finter`) implements the game loop, packed-key decoding,
  input hold/edge handling, fixed-point player car physics (throttle, brake,
  reverse, steering, handbrake, off-road drag, AI collisions), three smarter
  AI rivals, sector/lap tracking, lap/best timers, ranking and the
  title/finish state machine.
- **Four selectable circuits** built from closed straight/arc segment lists
  (each half-circuit repeated under a 180° rotation, then sampled into a
  256-point arc-length table):
  - **Sunset Circuit** — flowing 14-corner park circuit with fast sweepers and
    a chicane, green parkland and sunset sky.
  - **Harbor GP** — tight coastal street circuit with 90° corners, a right-left
    chicane and a long start/finish straight.
  - **Alpine Twist** — snow-covered switchback circuit with tight esses and a
    140° hairpin.
  - **Canyon Run** — desert sweepers and a long 125° carousel bend.
  On the title screen use **A/D or Left/Right** to cycle circuits; each track
  has its own road width, palette (ground, road, sky, curbs, foliage, roofs),
  scenery placement, start/finish arch orientation and minimap fit.
- **Smarter AI competitors**: the built-in Finter track runtime precomputes
  per-track racing-line offsets and curvature/braking-limited speed profiles
  from its geometry tables; Finter's AI cars follow that racing line,
  accelerate and brake smoothly for corners, prefer overtaking lanes when
  another car is ahead, hold their line while side-by-side (`side_guard`),
  avoid the player and each other, and run at distinct pace levels. AI lane
  values are true centimetre offsets so rivals race on the asphalt.
- **Pure Finter, no per-game bridge file**: `race.finter` calls the built-in
  Finter runtime (`gfx_*` and `track_*` functions, implemented in
  `src/user/lib/finter_gfx.c` inside `libfinte.a`) directly; the game links
  only `build/libfinte.a`, with no bridge source/object file. The Finter
  compiler also gained arrays, `len`/`array`/`abs`/`min`/`max`/`clamp`
  built-ins and `import` modules (see `docs/finter.md`).
- **Fresco rendering runtime** (built into `libfinte.a`) renders the 3D
  chase-camera scene at full 24-bit colour: the selected track with asphalt,
  kerbs, trees, marshal huts, correctly oriented start/finish arch and
  checkered line, four box-built cars with shadows, layered palette-driven sky
  gradient and sun. The render target adapts at startup to keep the game
  smooth: **256x160** with a detailed HUD on accelerated machines (WHPX/KVM),
  and a compact **160x100** HUD/layout on emulated TCG boots. The target is
  upscaled to the UEFI GOP mode (for example 1280x800) by the kernel
  framebuffer blitter.
- **Finte console extension** (`FCNTL` commands on a console fd, no new
  syscall numbers): `100-103` text cells/poll, `104` release-aware key events
  (press/release/press-only), `110-113` GOP graphics info/begin/blit/end.
  `GFX_BLIT` takes a little-endian `u32 width, u32 height` header followed by
  RGBA8 pixels (max 256x160).

## Run

Windows PowerShell (uses WSL to build and Windows QEMU with UEFI/OVMF for the
window):

```powershell
powershell -ExecutionPolicy Bypass -File examples\racing\run.ps1
```

or from the repo root: `.\examples\racing\run.ps1`

The script builds `build/finte-race.img`, finds OVMF/edk2 firmware next to
QEMU (or via `-OvmfCode`/`-OvmfVars` or `FINTE_OVMF_CODE`/`FINTE_OVMF_VARS`),
auto-detects WHPX hardware acceleration with TCG fallback, and boots UEFI.
**Click inside the QEMU window first** so it grabs keyboard focus.

WSLg/Linux desktop:

```bash
bash examples/racing/run.sh
```

Uses KVM when `/dev/kvm` is available, otherwise TCG; firmware can be
overridden with `FINTE_OVMF_CODE`/`FINTE_OVMF_VARS`.

The game boots straight into the title screen. Use `-NoBuild` to skip the WSL
build, and `-Accel whpx|tcg` to force an accelerator on Windows.

## Controls

| Key | Action |
| --- | --- |
| Enter (or W on title) | Start race / confirm |
| A / D or Left / Right on title | Select circuit |
| W / Up arrow | Throttle |
| S / Down arrow | Brake, then reverse |
| A / D or Left / Right | Steer |
| Space | Handbrake |
| P | Auto-demo on title / toggle autopilot while racing |
| R | Restart race |
| Q | Quit to QEMU (game shuts down cleanly) |

Three laps against three AI cars on the selected circuit; lap times and best
lap are tracked. Stay on the asphalt (off-track ground slows the car) and
avoid contact with rivals — the AI cars now brake for corners, follow a racing
line, defend their lane and overtake slower traffic.

## Manual build / test

```bash
make race-image      # builds build/race.elf, initrd-race.bin, finte-race.img
make kernel          # x86 kernel with console FCNTL commands (included)
```

`build/race.elf` is compiled from the single pure-Finter source
`race.finter` and linked only with `build/libfinte.a` (whose built-in Finter
runtime provides `gfx_*`/`track_*`, Fresco and libc). The kernel checks the
`boot-race` initrd marker and launches `race.elf` with ordinary app
capabilities (console READ/WRITE + FS service), then powers off when the game
exits cleanly. `build/finte-race.img` is a hybrid image with an EFI system
partition for the UEFI loader; BIOS boot no longer provides the full-colour
console path.
