# vgkemu

Vanguard emulator for offline cheat/testing work. A kernel driver reproduces the `vgk.sys` surface — device names, IOCTL ABI, Ob handle stripping, process/image notifications, module + handle scan — plus a user-mode harness.

## Layout

- `vgk_emu.h` — shared user/kernel ABI (IOCTL codes, structs)
- `vgk_emu.c` — WDK kernel driver: `\Device\vgkemu` (control) + `\Device\vgk` (emulated)
- `vgkemu_client.cpp` — console harness: cfg / scan / events / mods / read / write / strip test
- `build.bat` — MSVC x64 + WDK 10 build of both binaries
- `.github/workflows/build.yml` — CI build on `windows-2022` (WDK preinstalled), uploads `vgk_emu.sys` + `vgkemu_client.exe`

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

## Notes

- `\Device\vgk` / `\DosDevices\vgk` collide with real Vanguard. If Vanguard is active, the driver automatically falls back to `\Device\vgk_emu_dev` / `\DosDevices\vgk_emu_dev` and the client probes it after `\\.\vgk` fails the emulator PING. Clean VM still recommended for real testing.
- If the target is already running when the driver loads, run `scan` once to set `TargetPid`.
- `VGK_IOCTL_*` codes `0x900–0x905` are placeholders; swap for traced codes per build.
- Emulated surface only: no minifilter, no manual-map PE walk, module scan is name heuristic.
