# Ultimate Mortal Kombat 3 (Super NES) — PC native

Ultimate Mortal Kombat 3 (Super NES, 1996, USA version) running as a Windows program.
The game's own 65816 code is translated to C ahead of time by our recompiler (`tools/recomp.py`) and compiled into `umk3.exe`; the console hardware (graphics, sound, DMA, timers) comes from the LakeSnes core.
No game data is included: you supply your own ROM.

| | |
|---|---|
| ![Title screen](docs/title.png) | ![Choose your fighter](docs/select.png) |
| ![The Portal](docs/portal.png) | ![Scorpion's Lair](docs/lair.png) |

Features: the original game, unchanged; two-player fights on one PC or online (LAN and Radmin VPN, games found automatically); any controller SDL2 knows, chosen per player; exact-pitch sound; fullscreen.

## Install

Run `UMK3-PC-Native-Setup.exe`. It asks for your own Ultimate Mortal Kombat 3 (USA) ROM (`.sfc`, or `.smc` with a copier header), checks it and copies it into the game folder. Nothing else is needed.

Without the installer: put the ROM next to `umk3.exe` as `Ultimate Mortal Kombat 3 (USA).sfc` and start it. If the ROM is missing, the game asks you to pick the file.

The installer is built with Inno Setup: `ISCC installer\umk3.iss`.

## Play

| SNES   | Keyboard    | Controller (by position) |
| ------ | ----------- | ------------------------ |
| D-pad  | arrows      | D-pad or left stick      |
| B / A  | Z / X       | bottom / right           |
| Y / X  | A / S       | left / top               |
| L / R  | D / C       | shoulders                |
| Start  | Enter       | Start                    |
| Select | Right Shift | Back                     |

| Key | Does |
|---|---|
| Alt+Enter | Fullscreen |
| F1 | Reset (off while online) |
| F2 | Console DAC filter on / off |
| Esc | Quit |

The cartridge has no save memory; settings go to `settings.ini` next to the exe.
`umk3.log` records the controllers found, the online status and sound statistics.

## Controllers

Each player picks a device in the **Controllers** menu at the top of the game window (Player 1 / Player 2):

- **Automatic** (the default): player 1 uses the keyboard plus the first free controller, player 2 the next free controller. With one controller it is player 1's; with two, each player gets one.
- **Keyboard**, or **Controller N** by name. Two controllers of the same model are listed as Controller 1 and Controller 2, so both players can use the same kind.
- A device belongs to one player: picking it for one player puts the other back on Automatic.
- A controller keeps its number until it is unplugged; controllers can be plugged in or out while playing.
- Online there is one player on each PC, so both choices control your own player.

Any controller SDL2 recognises works: Xbox, PlayStation, Switch Pro and the pads in its mapping list.

For two players on one PC, player 2 presses Start to join, the same as on a Super NES.

## Online play

Online play is the game's own 2-player fight with the second player on another PC. Every PC needs the game with its own ROM.

1. One person opens the **Multiplayer** menu in the game window and picks **Host a game**. The dialog shows this PC's address (the Radmin VPN one when Radmin is running) with a Copy button, the port and the input delay. Windows may ask to allow the game through the firewall: allow it.
2. The other picks **Multiplayer > Join a game**. Games hosted on the same network or the same Radmin VPN network appear in the list by themselves and fill in the address; you can also type any address.
3. The game restarts on both PCs. The host is player 1 and keeps playing until the partner connects; the partner then receives the host's exact game state, so joining in the middle of a game works. Player 2 presses Start to join the fight.

**Multiplayer > Leave and play offline** returns to a normal game. `Host Online.bat` and `Join Online.bat` open the same two dialogs before the game starts.

- Only the controls travel over the network (lockstep): both PCs run the whole game, so it plays at full quality. The input delay (3 frames, about 50 ms, by default) hides the network delay; both sides use the host's value.
- Every 2 seconds both PCs compare a hash of the game's memory; a difference shows as DESYNC in the window title.
- The partner's own save file is never overwritten.
- If the connection drops, both sides keep playing alone and the host waits for a new partner.
- A waiting host announces itself by UDP broadcast (port 7847) on every network adapter. The game connection is TCP port 7845 (changeable in the Host dialog); over the internet without Radmin VPN the host must forward it.

Command line: `umk3.exe --host [PORT]`, `umk3.exe --join IP[:PORT]`, `--delay N`, `--mp host|join` (dialog first).

## Build

Needs an MSYS2 MINGW64 shell and your ROM as `..\Ultimate Mortal Kombat 3 (USA).sfc` (the folder above this one).

```
pacman -S --needed make mingw-w64-x86_64-gcc mingw-w64-x86_64-SDL2 python
make gen      # runs the recompiler on your ROM: writes gen/
make -j8
```

The generated C in `gen/` is made from the ROM, so it is not in this repository.
After you play, `coverage/play_*.txt` lists any code the interpreter had to run; `make gen && make -j8` folds it into the next build.

## How it is put together

| Part | What it is |
|---|---|
| `tools/recomp.py` | 65816 machine code to C (`gen/bank_XX.c`): parses the opcode bodies out of LakeSnes `cpu.c` and specialises each one for its address, operand bytes and M/X flag state; reads the ROM through the HiROM memory map |
| `third_party/LakeSnes` | The console: PPU, APU/S-DSP, DMA, timers, cartridge (MIT licence) |
| `src/main.c` | Window, timing, saves, settings, the recompiled-code dispatcher, headless test modes |
| `src/audio.c` | Sound output: Hermite resampler, console DAC filter |
| `src/controls.c` | Keyboard and controllers, per-player choice |
| `src/netplay.c`, `src/lan.c` | Online lockstep, finding games on the network |
| `src/mpmenu.c`, `res/umk3.rc` | The Multiplayer and Controllers menus, Host and Join dialogs |
| `tools/probe.c` | Research tool: scripted runs with RAM dumps, write watches and code traces (not part of the game) |
| `tools/lr_shot.c` | Reference pictures: runs a libretro core (bsnes, Snes9x) with the bot's menu input and saves frames to compare with ours |
| `installer/umk3.iss` | The Windows installer |

- Every memory access of the recompiled code still goes through the SNES bus, so cycle timing is identical to the interpreter.
- Code is found by tracing from the interrupt vectors, from `jmp/jsr (abs,x)` jump tables, and from the runtime coverage files in `coverage/`.
- `gen/bank_XX.c` holds one function per 1 KiB of address space. Each one switches on `(pc, m, x)` and then runs native C with gotos until it hits a call, return, indirect jump, interrupt or frame edge.
- LakeSnes `cpu_runOpcode` has one added hook (`cpu_execHook`). Code that was not recompiled, or code running from RAM, falls back to the interpreter and is logged to `coverage/` so the next build covers it.

## Sound

`src/audio.c` replaces LakeSnes' `dsp_getSamples`: it reads each S-DSP sample exactly once and interpolates with 4-point Hermite. The APU runs on the real NTSC master clock (21,477,272.7 Hz), and with a sound device the audio clock sets the game's speed, so pitch is exact. The console DAC filter (on by default, F2 toggles it, `--no-console-filter` turns it off) reproduces the console's zero-order-hold treble droop.

## Testing

Everything here runs with no window on screen.

```
umk3.exe --verify N        # interpreter and recompiled build in lockstep, full machine state compared every frame
umk3.exe --bench N         # autoplay bot, prints speed and recompiled share
umk3.exe --trace N         # bot on the interpreter, records coverage
umk3.exe --test-controls   # two virtual gamepads of the same model: each reaches the port of the player it is chosen for
umk3.exe --nettest host 17845 1800     # with: --nettest join 127.0.0.1:17845 1800 - two bots in lockstep
umk3.exe --find-hosts 2 --loopback     # lists the announced games
umk3.exe --mp-selftest --loopback      # creates the Host and Join dialogs unseen and reads back what they filled in
umk3.exe --host 17846 --hidden-test 1500   # real play mode with the window hidden (with: --join 127.0.0.1:17846 --hidden-test 900)
umk3.exe --hidden-test 300 --virtual-pads 2   # prints the menu bar and picks a controller through the real menu path
umk3.exe --sprites N       # bot run; every 60 frames saves build/shots_full/ and build/shots_obj/ (MK_SHOT_LAYERS picks the layers)
umk3.exe --import FILE     # checks a ROM and copies it next to the exe
```

The bot presses Start through the intro, then fights with random directions and attack buttons. It presses the same buttons on both controllers, so player 2 joins and both sides fight.
`umk3.exe --bot` and `--interp` open the window with the bot playing, or on the pure interpreter.

The exe icon (`res/umk3.ico`) is the "3" with the dragon medallion from the game's own title logo (frame 1200).

## Credits

The console core is [LakeSnes](https://github.com/angelo-wf/LakeSnes) by angelo_wf and contributors (MIT licence, in `third_party/LakeSnes`, with a recompiled-code hook and the APU clock change described above). Window, sound device and controllers use SDL2.
