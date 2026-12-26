# vgkemu

Vanguard emulator for offline cheat/testing work. A kernel driver reproduces the `vgk.sys` surface — device names, IOCTL ABI, Ob handle stripping, process/image notifications, module + handle scan — plus a user-mode harness.

## Layout

- `vgk_emu.h` — shared user/kernel ABI (IOCTL codes, structs)
- `vgk_emu.c` — WDK kernel driver: `\Device\vgkemu` (control) + `\Device\vgk` (emulated)
- `vgkemu_client.cpp` — console harness: cfg / scan / events / mods / read / write / strip test
- `vgkesp.cpp` — external ESP: click-through layered overlay reading entities + view matrix via emulated `\\.\vgk`
- `vgkesp.example.ini` — ESP config template (target, entity list, offsets, view matrix, colors)
- `build.bat` — MSVC x64 + WDK 10 build of all three binaries
- `.github/workflows/build.yml` — CI build on `windows-2022` (WDK preinstalled), uploads `vgk_emu.sys` + `vgkemu_client.exe` + `vgkesp.exe`

## Build

Local: run `build.bat` (needs VS Build Tools 2022 C++ x64 + WDK 10).
CI: push to GitHub, download artifacts from the `build` workflow.

## Load

Test signing:

```
bcdedit /set testsigning on
```

Reboot. Sign `vgk_emu.sys` with a test code-signing cert trusted in `LocalMachine\Root` + `LocalMachine\TrustedPublisher`, then:

```
sc create vgkemu type= kernel binPath= "C:\path\vgkemu\vgk_emu.sys"
sc start vgkemu
vgkemu_client.exe
```

Or map without signing: `kdmapper.exe vgk_emu.sys` (elevated, restart to remove).

## Harness

```
vgkemu_client.exe                        # smoke: ping/version/heartbeat/scan/mods/strip/events
vgkemu_client.exe cfg notepad.exe        # set target, arm strip on process create
vgkemu_client.exe scan                   # resolve target, module + VM_READ handle scan
vgkemu_client.exe events                 # dump event ring
vgkemu_client.exe strip <pid>            # OpenProcess(VM_READ) strip check
vgkemu_client.exe mods <pid> 16          # module list via kernel PEB walk
vgkemu_client.exe read <pid> <hexaddr> <size>
vgkemu_client.exe write <pid> <hexaddr> 90 90
```

## ESP overlay (`vgkesp.exe`)

External ESP that reads the view matrix and entity list through the emulated `\\.\vgk` (or `\\.\vgk_emu_dev` fallback) `READ_MEM` IOCTL and draws boxes + health bars + HP text on a topmost, click-through layered window.

```
vgkesp.exe --demo                    # synthetic orbiting entities, no driver needed, ESC/END quits
vgkesp.exe --probe                   # one-shot: read matrix + entities, print projected boxes
vgkesp.exe                           # target mode using vgkesp.ini
vgkesp.exe --config my.ini --seconds 10
```

Copy `vgkesp.example.ini` to `vgkesp.ini` and fill in: `target` (or `pid`), `entity_list_module` + `entity_list_rva` (or `entity_list_addr`), `entity_ptr`/`entity_stride`/`max_entities`, `pos_offset`, `health_offset`, `world_height`, `view_matrix_module` + `view_matrix_rva` (or `view_matrix_addr`), `matrix_layout` (`row` or `col`).

- `--demo` runs the exact projection + drawing path with a synthetic perspective matrix, so the overlay can be verified without the driver or a game.
- `--probe` checks device, PID, module bases, matrix read, and projected boxes against the live target without showing a window.
- Offsets are build-specific — the template has zeros; fill them from your offline target build. `--probe` prints the first matrix floats and boxes to calibrate `matrix_layout`/offsets.
- Box colors must not be pure black (`0x000000`): the alpha pass treats zero RGB as transparent.
- `health_offset = 0` draws boxes without health bars and skips the dead filter; nonzero values drop entities with `hp <= 0` and clamp to `health_max`.

## Notes

- `\Device\vgk` / `\DosDevices\vgk` collide with real Vanguard. If Vanguard is active, the driver automatically falls back to `\Device\vgk_emu_dev` / `\DosDevices\vgk_emu_dev` and the client probes it after `\\.\vgk` fails the emulator PING. Clean VM still recommended for real testing.
- If the target is already running when the driver loads, run `scan` once to set `TargetPid`.
- `VGK_IOCTL_*` codes `0x900–0x905` are placeholders; swap for traced codes per build.
- Emulated surface only: no minifilter, no manual-map PE walk, module scan is name heuristic.
