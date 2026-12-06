# MiniOS-S3

**A Linux-style multitasking mini operating system for the ESP32-S3, with a command line, a live desktop dashboard and a built-in set of operating-system experiments.**

| | |
|---|---|
| **Version** | 1.0.0 |
| **Board** | ESP32-S3-WROOM-1-N16R8 (2 × Xtensa LX7 cores, 16 MB flash, 8 MB PSRAM) |
| **Kernel / SDK** | FreeRTOS through ESP-IDF v6.1 |
| **Language / build** | C, CMake, `idf.py` |
| **Interface** | serial console (USB) and a one-file browser dashboard (Chrome or Edge) |

This single file is the complete guide: what the project is, how to set it up, how to use it, what to do and when,
what is inside it, and the operating-system theory it is built on.

---

## Contents

1. [What it is](#1-what-it-is)
2. [Quick tour](#2-quick-tour)
3. [What you need](#3-what-you-need)
4. [Setup, step by step](#4-setup-step-by-step)
5. [Connecting: the command line and the dashboard](#5-connecting-the-command-line-and-the-dashboard)
6. [Using the OS](#6-using-the-os)
7. [Command reference](#7-command-reference)
8. [The built-in experiments](#8-the-built-in-experiments)
9. [The theory behind it](#9-the-theory-behind-it)
10. [How it is built](#10-how-it-is-built)
11. [FreeRTOS and ESP-IDF versus what this project implements](#11-freertos-and-esp-idf-versus-what-this-project-implements)
12. [Design decisions and limitations](#12-design-decisions-and-limitations)
13. [Project layout](#13-project-layout)
14. [Configuration and customising](#14-configuration-and-customising)
15. [Troubleshooting](#15-troubleshooting)
16. [Glossary](#16-glossary)

---

## 1. What it is

MiniOS-S3 is a small operating system that runs on an ESP32-S3 board. It looks and feels like a tiny Linux: you get a
shell prompt, processes with PIDs and signals, a file system with `/proc`, `/bin` and a persistent `/home`, text editor,
live monitor, and manual pages. Underneath, the **kernel is FreeRTOS** (shipped inside ESP-IDF). MiniOS-S3 is the
operating-system layer built **on top of** that kernel.

**What it focuses on**

> Process management, preemptive priority scheduling, inter-task communication, synchronization, event-driven design,
> memory and stack monitoring, software-watchdog supervision and a virtual file system, all of it visible through a
> Linux-style command line and a live desktop dashboard.

**What it holds**

| Area | What you get |
|---|---|
| Processes | a process table (PID, name, state, priority, CPU %, progress counter), signals (`TERM`, `KILL`, `STOP`, `CONT`), `run`, `kill`, `renice`, `ps`, `top`, `htop` |
| Scheduling | FreeRTOS preemptive priority scheduler with time slicing, observed and measured; a priority-under-overload experiment with a timeline chart |
| Communication | a bounded job queue (shell → worker daemon), an event bus, an event group, task notifications, and a registry that lists every queue, mutex and semaphore (`ipcs`) |
| Synchronization | race-condition, mutex, semaphore, bounded-buffer, priority-inversion and deadlock experiments |
| Memory | heap and PSRAM statistics, per-task stack high-water marks, configurable warning limits, a memory test |
| Supervision | a software watchdog (heartbeats, stall detection, recovery) on top of the hardware task watchdog, a health supervisor, crash-loop protection (safe mode), crash dumps |
| Files | a virtual file system with four back-ends: RAM (`/`, `/tmp`, `/etc`), generated (`/proc`), program table (`/bin`) and flash FAT (`/flash` and `/home`, both persistent) |
| Tools | a shell with 55 commands and manual pages, a full-screen text editor (`nano`), a live system monitor (`htop`), a `cat` that can also write files |
| Dashboard | one HTML file that draws the live state of the board: CPU, memory, processes, queues and mutexes, watchdog, events, scheduler timelines |

**Is it a "real" OS like Linux?** It is *Linux-style*, not Linux. It has a shell, processes with PIDs and signals, a virtual
file system with `/proc`, `ipcs`, `dmesg`, and priority control. The ESP32-S3 has no MMU (memory-management unit), so
there is no virtual memory and no protection between processes, and programs are compiled in (there is no executable
loader). Section 12 lists these limits honestly.

**Tested on** a physical ESP32-S3-WROOM-1-N16R8 board and in Espressif's QEMU emulator, built with ESP-IDF v6.1. The
project is compiled with warnings treated as errors, so a clean build means a warning-free build.

---

## 2. Quick tour

```
minios> status                 one-screen summary of the whole OS
minios> ps                     process table: PID, state, priority, CPU %, progress counter
minios> run counter            start a program as a new process       (kill <pid> stops it)
minios> htop                   live full-screen monitor: CPU per core, memory, processes, IPC, watchdog
minios> ls /proc               virtual files that show the live system   (cat /proc/meminfo)
minios> nano notes.txt         edit a file (Ctrl+O saves, Ctrl+X exits); files in /home survive a reboot
minios> cat > a.txt            type text, finish with Ctrl+D     (cat a.txt b.txt > both.txt joins files)
minios> lab race               a data race happening, and the mutex that fixes it
minios> lab sched              priority scheduling versus equal priority, with a timeline chart
minios> lab all                run all 8 experiments, PASS/FAIL summary, saved report
```

Open `tools/minios-desktop.html` in Chrome or Edge, press **Connect board**, and the same board is drawn as live charts.

---

## 3. What you need

**Hardware**

* An **ESP32-S3-WROOM-1-N16R8** development board (16 MB flash, 8 MB PSRAM). "N16R8" is printed on the module's metal
  shield or on the seller's label. If your board says **WROOM-2** or **N16R8V**, stop: it has a different flash type and
  this project's settings would make it boot-loop (see [Troubleshooting](#15-troubleshooting)).
* A **USB cable that carries data**. Charge-only cables are the number-one cause of "nothing happens".
* A PC with Windows 10/11, Linux or macOS. **Chrome or Edge** is needed for the dashboard (Firefox and Safari do not
  support the Web Serial feature it uses).

Most N16R8 boards have **two USB-C sockets**:

| Socket label | What it is | Use it for |
|---|---|---|
| **UART** / **COM** | goes through a USB-to-serial chip (CP2102 or CH340) | **the default: flashing, shell, dashboard** |
| **USB** | the ESP32-S3's own USB peripheral | only if you build with `sdkconfig.usbconsole` |

Plug the cable into the **UART/COM** socket. On the *USB* socket you can read everything the board prints but cannot type.
No wiring is needed: no LED, no button, no sensor. (The ESP32-S3 pins are 3.3 V only; the `pins` command shows which are reserved.)

**Software**: ESP-IDF v6.1 (the toolchain), Python 3.10+, Git, and a serial terminal (the one built into `idf.py monitor`
is enough).

---

## 4. Setup, step by step

Each step ends with a **check** so you know it worked before you continue.

### Step 1: find the serial port

The computer talks to the board through a *serial port*. Find its name.

**Windows.** Open **Device Manager → Ports (COM & LPT)**. A new entry such as `Silicon Labs CP210x ... (COM5)` or
`USB-SERIAL CH340 (COM5)` should appear when you plug the board in. If there is none, or it has a yellow warning icon,
install the driver for your chip (**CP210x** from Silicon Labs, or **CH340/CH343** from WCH) and replug the board.

**Linux.** Run `ls /dev/ttyUSB* /dev/ttyACM*`; the new device (usually `/dev/ttyUSB0`) is your port. Give your user
permission, then log out and in again: `sudo usermod -aG dialout $USER` (on Arch/Fedora the group may be `uucp`).

**macOS.** Run `ls /dev/cu.*` and look for `/dev/cu.usbserial-XXXX`, `/dev/cu.wchusbserial-XXXX` or
`/dev/cu.usbmodemXXXX`. A CP210x may need Silicon Labs' driver; approve it in *System Settings → Privacy & Security*.

**Check:** you know your port name (`COM5`, `/dev/ttyUSB0`, ...). If the port appears and disappears, try another cable first.

### Step 2: install ESP-IDF v6.1

ESP-IDF is Espressif's official software kit: compiler, build system, FreeRTOS and drivers. Use **v6.1** (or a later 6.x;
re-check that it still builds).

The easiest way is the **Espressif Installation Manager (EIM)**; install Python 3.10+ and Git first.

```bash
# Windows (PowerShell)
winget install Espressif.EIM
# macOS
brew tap espressif/eim && brew install eim
# Linux: download the eim program for your system from the "ESP-IDF Installation Manager" page on docs.espressif.com

eim install            # latest stable, no questions asked
# or: eim wizard       # interactive; choose version v6.1
```

EIM tells you how to open an **ESP-IDF terminal**: on Windows use the "ESP-IDF PowerShell" shortcut; on Linux/macOS run
`source <path printed by EIM>/export.sh` in every new terminal. (The VS Code *ESP-IDF* extension works too: it gives you
Build / Flash / Monitor buttons that run the same commands.)

Manual alternative (always works, slower):

```bash
git clone -b v6.1 --recursive --depth 1 https://github.com/espressif/esp-idf.git
cd esp-idf
./install.sh esp32s3            # Windows: install.ps1 esp32s3
source ./export.sh              # Windows: .\export.ps1   (do this in EVERY new terminal)
```

**Check:** in the ESP-IDF terminal, `idf.py --version` prints `ESP-IDF v6.1`. "Command not found" means you are not in an
ESP-IDF terminal.

### Step 3: build and flash

```bash
cd MiniOS-S3                      # the folder that contains CMakeLists.txt
idf.py set-target esp32s3         # once; creates your configuration from sdkconfig.defaults
idf.py build                      # first build: a few minutes (it compiles ESP-IDF too); later ones: seconds
idf.py -p COM5 flash monitor      # replace COM5 with your port (Linux: /dev/ttyUSB0, macOS: /dev/cu.usbserial-XXXX)
```

* You want `Project build complete.` and **no warnings**. In ESP-IDF 6 a warning stops the build, which forces clean code.
* `flash` writes the bootloader, partition table and OS into the board; `monitor` shows what the board prints.
  Leave the monitor with **Ctrl+]**.
* If flashing hangs at "Connecting...": hold the **BOOT** button, tap **RESET**, release **BOOT**, and run it again.

**Check: what a correct first boot looks like**

1. ROM boot text, then a framed **boot report**: `MiniOS-S3 v1.0.0`, `flash : 16 MB detected`, `PSRAM : 8 MB detected`,
   `board check : OK`.
2. Service lines `kernel`, `events`, `settings`, `fs`, `supervisor`, `liveness`, `labs`, `apps`, `shell`, all `running`.
   On the very first boot the `fs` line takes a few seconds: the flash disk is being formatted.
3. The prompt **`minios> `**. Type `status` and press Enter.

If `board check` says **MISMATCH**, stop and read the [troubleshooting](#15-troubleshooting) table: your module is not what
the settings assume.

---

## 5. Connecting: the command line and the dashboard

### 5.1 The command line

The command line is the **serial console**: text typed on your PC travels over USB to the board and the OS answers.
`idf.py monitor` is already one. You can use any serial terminal (always **115200 baud, 8 data bits, no parity, 1 stop
bit, no flow control**):

| Program | How to connect |
|---|---|
| `idf.py monitor` | `idf.py -p PORT monitor` (Ctrl+] to leave); nothing else to configure |
| **PuTTY** (Windows) | Connection type *Serial*, Serial line `COM5`, Speed `115200` → Open |
| **Tera Term** (Windows) | *File → New connection → Serial → COM5*; *Setup → Serial port → 115200* |
| **screen** (Linux/macOS) | `screen /dev/ttyUSB0 115200` (leave: Ctrl+A, then K, then Y) |
| **minicom** (Linux) | `minicom -D /dev/ttyUSB0 -b 115200` |
| **The dashboard** | has a terminal built in (section 5.2) |

Only **one** program can use the port at a time: close `idf.py monitor`/PuTTY before opening the dashboard.

For full-screen programs (`nano`, `htop`) use a real terminal (PuTTY, minicom, `idf.py monitor`, the dashboard terminal),
not a simple serial monitor, because they draw with cursor positioning. The terminal must send **Enter as CR** (the
default for all of those). If the Enter key produces empty extra lines, switch the terminal's line ending to *CR*.

**Line editing at the prompt.** The shell has its own line editor, so it works in every terminal and never depends on
the terminal answering any question:

| Keys | Action |
|---|---|
| Left / Right, Home / End, Ctrl+B / Ctrl+F, Ctrl+A / Ctrl+E | move the cursor |
| Up / Down (or Ctrl+P / Ctrl+N) | command history (last 20 commands, kept in RAM) |
| Backspace, Del (or Ctrl+D) | delete a character |
| Ctrl+K / Ctrl+U / Ctrl+W | cut to end of line / to start of line / the previous word |
| Tab | complete a command name (lists the options if several match) |
| Ctrl+L / Ctrl+C | clear the screen / cancel the current line |

The prompt `minios> ` is always the **last** line on screen: a log message that arrives while you sit at the prompt is
printed above it, and the prompt (with what you had typed so far) is drawn again.

**Check:** type `help` (list of commands), then `man ls` (a manual page). Press the board's **RESET** button if you see
nothing; the prompt appears after about 3 seconds.

### 5.2 The dashboard (live desktop window)

The dashboard is one file, `tools/minios-desktop.html`. It needs no installation and no internet. It reads the data the
OS prints over the same USB cable and draws charts and tables.

1. Close any other program that uses the serial port.
2. Open `tools/minios-desktop.html` in **Chrome or Edge** (double-click it, or drag it into the browser).
3. Click **Connect board**, choose your **UART/COM** port in the browser's pop-up, and press **Connect**.
4. The status pill walks through `connected · waiting for the board…` → `connected · starting live data…` →
   **`connected · live`**. The dashboard waits for the shell prompt, switches live data on by itself, and keeps retrying
   until the first sample arrives.
5. The cards start to move: CPU, RAM, PSRAM and file-system bars with history, process table, kernel tasks, IPC objects
   (queues, mutexes, semaphores with contention counters), job queue, event daemon, software watchdog, event feed.
6. Click quick buttons such as **status**, **ps**, **lab sched**, **lab race**, or type commands in the box. After
   `lab sched` two **timeline charts** appear (priority mode and equal-priority mode).
7. **Disconnect** switches live data off again.

What the dashboard does for you:

* **Starts reliably.** Opening a serial port usually resets the board; the dashboard waits for the boot to finish
  instead of typing into a board that is still starting.
* **Heals itself.** If the board reboots (crash, watchdog, RESET button) or goes silent for about 5 seconds, it switches
  live data on again. If the USB device disappears and returns, it **reconnects automatically**. The pill shows the real
  state: `NO DATA 12s` is shown in red when nothing arrives.
* **Explains problems.** A yellow message tells you if the board prints text but ignores typing (you are on the wrong
  USB socket) or if nothing arrives at all (cable, port, baud rate, another program holding the port).
* **Reset board** button: pulses the board's reset line (RTS only, never the boot pin, so it cannot drop the board into
  download mode).
* **Typing `telemetry off` yourself** pauses live data on purpose; `telemetry on` resumes it.
* **Full-screen programs work inside it.** When `nano` or `htop` starts, the terminal switches to a fixed-size screen,
  your keyboard is forwarded to the board, and the **key bar** under the terminal offers `^C ^D ^X ^O ^W ^K ^U ^G`, Esc,
  Tab, arrows, PgUp/PgDn and F1–F10 as buttons (browsers reserve a few shortcuts such as Ctrl+W, so the buttons help).
* **Demo (no board)** shows the window with simulated data.

If the page does not work from a double-click (some browsers restrict `file://` pages), serve it locally:
`cd MiniOS-S3`, then `python3 -m http.server 8000`, then open `http://localhost:8000/tools/minios-desktop.html`.

**How it works.** `telemetry on` starts a small process on the board that prints lines such as `@T{"t":42,"busy":12,...}`
every 1.5 seconds (plus `@E` events, `@R` experiment results and `@G` timelines). The dashboard hides those lines from
the terminal and draws them. Plain `idf.py monitor` never sees them unless you type `telemetry on` yourself.

**Check:** the pill shows `connected · live`, the CPU bar moves, and `lab sched` draws two timeline charts.

### 5.3 No board? Emulator and demo mode

* **Demo mode** of the dashboard needs nothing.
* **Emulator.** Espressif's QEMU can run the OS on a PC. The emulator does not provide the board's PSRAM the way the real
  module does, so it uses a variant of the configuration:

```bash
idf.py -B build-qemu -D SDKCONFIG=sdkconfig.qemu_gen -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.qemu" set-target esp32s3
idf.py -B build-qemu -D SDKCONFIG=sdkconfig.qemu_gen build
idf.py -B build-qemu -D SDKCONFIG=sdkconfig.qemu_gen qemu monitor
```

(The `qemu` tool is installed by EIM / `install.sh`; on Linux it also needs `libslirp0`, `libpixman-1-0`, `libgcrypt20`,
`libsdl2-2.0-0`.) In the emulator `/flash` and persistent settings cannot be tested, and timing numbers are meaningless.

---

## 6. Using the OS

### 6.1 Your first ten minutes

Type these one after another and read the output. `man <command>` explains any of them.

```
status                   the whole OS in one screen
uname -a                 which OS and kernel
ps                       processes (PID, state, priority, CPU %, PROGRESS counter that keeps growing)
ls /                     the directory tree: bin  etc  home  proc  tmp  (flash if mounted)
ls /proc                 virtual files
cat /proc/meminfo        live memory numbers (read it twice: the numbers change)
run counter              start a process
ps                       find it, watch PROGRESS grow; then:  kill <pid>
nano hello.txt           write a few lines, Ctrl+O then Enter to save, Ctrl+X to leave
cat hello.txt            read it back;  reboot  and  cat hello.txt  again: it is still there
free                     heap memory
htop                     live monitor (press 2 3 4 5 to change screens, q to quit)
lab race                 your first experiment
```

### 6.2 What to do, and when

| I want to... | Do this |
|---|---|
| see everything at a glance | `status`, or the dashboard |
| see what is running | `ps` (the table), `top` (CPU %, quick), `htop` (full-screen, sortable, can kill) |
| find what is using the CPU | `htop` (sorted by CPU %), or `top` |
| check memory | `free`, `heap`, `stacks`, `memwatch`, or the Memory screen of `htop` |
| start / stop a background program | `run <program>`, then `kill <pid>`; `run` alone lists the programs |
| pause / resume a process | `kill -STOP <pid>` / `kill -CONT <pid>` |
| change a process's importance | `renice <1-4> <pid>` (higher = more important) |
| write or edit a file | `nano <file>`; for a quick note `echo text > file` or `cat > file` |
| keep a file after reboot | save it under `/home` or `/flash` (everything else is RAM) |
| join or number files | `cat a b > both`, `cat -n file` |
| see what happened earlier | `dmesg 30` or `logs 30` (log lines are kept in a RAM ring) |
| understand a command | `man <command>` |
| watch for trouble | `liveness`, `memwatch`, `safemode status`, `events` |
| investigate a crash or reboot loop | `info`, `crash info`, `safemode status`, `dmesg` |
| see scheduling, locking, events, memory at work | the experiments: `lab list` |
| change a setting that persists | `settings` (`set`, `get`, `reset`) |
| start from a clean state | `settings factory-reset`, or `idf.py -p PORT erase-flash` then flash again |

### 6.3 Files, storage and what survives a reboot

All storage looks like one tree of paths; the **virtual file system (VFS)** sends each path to the right back-end:

| Path | Back-end | Data lives in | Survives reboot? |
|---|---|---|---|
| `/`, `/tmp`, `/etc` | ramfs (ours) | PSRAM | **no** (by design, like `/tmp` on Linux) |
| `/home` | the flash disk, as `/flash/home` | flash chip | **yes** |
| `/flash/...` | FAT on a wear-levelled flash partition (ESP-IDF) | flash chip | **yes** |
| `/proc/...` | procfs (ours) | nowhere: generated when you read it | n/a |
| `/bin` | binfs (ours) | the program table in the firmware | n/a |

Every session starts in `/home`, so a plain `nano notes.txt` or `echo hi > a.txt` is saved to flash. No SD card is needed:
the 16 MB flash chip has an 8.125 MB FAT partition (`storage`) for exactly this. Practical notes:

* Flash wears with writes (roughly 100,000 erase cycles per sector, spread by wear levelling): fine for notes and
  reports, not for writing in a tight loop.
* FAT has no journal: if power is cut *during* a write the file being written can be lost. `cat` and `nano` write and
  close the file immediately, which keeps that window tiny.
* A normal `idf.py flash` keeps your files. `idf.py erase-flash`, or changing the partition table, wipes them.
* A RAM file is limited to 64 KB; `/flash` has about 7.9 MB usable.
* RAM itself cannot be made permanent: DRAM and PSRAM lose their contents when power goes. Persistence always means
  *copying to flash*, which `/home` does for you.

`cat /proc/meminfo` runs a function that prints *current* numbers; that is how Linux's `/proc` works too. The ramfs tree
is shared by many tasks, so it is guarded by a mutex (`ramfs_lock`, visible in `ipcs`).

### 6.4 `cat`: show, join and write files

```
cat file...                   show files               cat -n f    number lines          cat -b f   number non-empty lines
cat a.txt b.txt > both.txt    join into a new file     cat -s f    squeeze blank lines
cat extra.txt >> both.txt     append                   cat -E f    show $ at line ends   cat -T f   show tabs as ^I
cat > notes.txt               type text, Ctrl+D saves  cat -v f    show control chars    cat -A f   = -vET
cat >> notes.txt              type text, add to file   cat --help
```

While typing: Enter = new line, Backspace erases, Ctrl+U erases the line, **Ctrl+D** (or a line holding only a dot) saves,
**Ctrl+C** cancels and leaves the file untouched. Safety: if an input file is missing, or the same file is both input and
output, `cat` refuses and does not touch the output. Redirection (`>`, `>>`) is done inside `cat` itself because the shell
has no pipes.

### 6.5 `nano`: edit a file

```
nano /home/notes.txt          edit or create          nano -l f   with line numbers          nano +20 f   start at line 20
```

| Key | Action | Key | Action |
|---|---|---|---|
| Ctrl+O | save ("Write Out") | Ctrl+X | exit (asks if unsaved) |
| Ctrl+W | search (Alt+W = next, case-insensitive) | Ctrl+K / Ctrl+U | cut line / paste |
| Ctrl+R | insert a file at the cursor | Ctrl+G | help |
| Ctrl+_ or Alt+G | go to line[,column] | Ctrl+C | show cursor position |
| arrows, Home, End, PgUp, PgDn | move | Ctrl+B/F/P/N, Ctrl+A/E, Ctrl+Y/V | the same without arrow keys |
| Backspace, Del, Ctrl+D | delete | Alt+N | line numbers on/off |

Limits: 60 KB and 3000 lines per file; UTF-8 text is kept intact. The editor keeps the file in RAM (an array of lines)
and touches the file system only when you save. There is no undo and no syntax highlighting.

### 6.6 `htop`: the live monitor

```
htop            refresh every second        htop -d 5   every 0.5 s        htop -n 3   three refreshes, then exit
```

**Header.** One bar per CPU core; an **Avg** bar split *red* = kernel processes, *green* = user processes, *cyan* = system
tasks (console, timers, ...); internal RAM, PSRAM, the RAM file system and the flash file system; task and process
counts, uptime, mode (normal/safe) and boot state, event-bus, job-queue and watchdog numbers; a 60-second CPU graph.

**Screens** (keys `1`–`5` or Tab): **1 Main** (OS processes) · **2 Tasks** (every FreeRTOS task) · **3 IPC** (queues,
mutexes, semaphores) · **4 Memory** (heap and file systems) · **5 Watchdog** (liveness table, job queue, event daemon,
event bus).

| Key | Action |
|---|---|
| arrows, PgUp/PgDn, Home/End | select / scroll |
| F9 or `k` | send TERM / KILL / STOP / CONT to the selected process (kernel processes refuse) |
| F7 or `]` / F8 or `[` | raise / lower priority (user processes, range 1–4) |
| F3 or `/`, F4 or `\` | search / filter by name |
| F6 or `>` `<`, `P` `M` `N` `T`, `I` | change sort column; sort by CPU / stack use / name / age; invert |
| `K`, `d`, F5 or `Z` | hide kernel processes, change refresh delay, pause |
| F1 or `h`, F10 or `q` | help, quit |

Column notes: `STK%` is how much of the process's stack has been used at most (red above 85 %: risk of overflow);
`PROGRESS` is the counter every process increments; `AGE` is time since it started. CPU percentages come from the same
one-second sampler `top` uses, so refreshing faster than 1 s updates counters and memory, not CPU percentages.

### 6.7 Programs you can `run`

| Program | What it does | Example |
|---|---|---|
| `heartbeat` | logs "I am alive" every N seconds | `run heartbeat 2` |
| `counter` | counts 10 times a second; watch PROGRESS | `run counter` |
| `spinner` | uses CPU for *duty* % of each 100 ms (1–80) | `run spinner 60` |
| `memhog` | allocates and holds N KB (add `psram`) until killed | `run memhog 64` |
| `beater` | a worker watched by the software watchdog | `run beater w1` |
| `stackuse` | uses a controlled number of stack bytes | `run stackuse 1000` |

Process states in `ps`: `R` running/ready · `S` sleeping (blocked) · `T` stopped · `Z` finished. `ls /bin` lists the programs.

---

## 7. Command reference

Inside the shell `help` lists the commands and `man <command>` shows a manual page with usage, the concept behind it and
an example. Paths work like Linux (`/` root, `.` here, `..` parent; relative paths start at `pwd`). A Linux equivalent of
"-" means the command is specific to this OS. There are **55 commands**.

### Files and directories

| Command | Usage | Linux equivalent | Concept |
|---|---|---|---|
| `pwd` | `pwd` | `pwd` | current working directory |
| `cd` | `cd [dir]` (no argument = `/home`) | `cd` | path resolution |
| `ls` | `ls [-l] [path]` | `ls` | the VFS lists four back-ends as one tree |
| `cat` | `cat [-nbsETvA] [file...] [> out \| >> out]` | `cat` | reading, joining and writing files; `/proc` files are generated live |
| `nano` | `nano [-l] [+line] [file]` | `nano` | an editor keeps the document in memory and writes it back only on save |
| `echo` | `echo text`, `echo text > file`, `echo text >> file` (spaces around `>`) | `echo` | output redirection |
| `touch` | `touch <file>...` | `touch` | creating a file node |
| `mkdir` | `mkdir [-p] <dir>...` | `mkdir` | directory tree |
| `rm` | `rm [-r] <path>...` | `rm` | freeing memory / blocks |
| `cp` | `cp <src> <dst>` (single file; dst may be a directory) | `cp` | copy through the VFS (RAM ↔ flash) |
| `mv` | `mv <src> <dst>` | `mv` | rename = only the directory entry changes |
| `grep` | `grep [-n] <text> <file>...` | `grep` | searching `/proc` |
| `df` | `df` | `df` | per-file-system usage |
| `mount` | `mount` | `mount` | mount points |

`/proc` files: `version uptime meminfo cpuinfo tasks ps ipc liveness partitions events mounts jobs labs`.
Examples: `ls -l /proc` · `cat /proc/meminfo` · `grep Free /proc/meminfo` · `cp /etc/motd /home/motd.txt`.

### Processes, scheduling, IPC

| Command | Usage | Linux equivalent | Concept |
|---|---|---|---|
| `ps` | `ps [-u]` | `ps` | process table (PCB): PID, state, priority, CPU %, PROGRESS |
| `run` | `run [program] [args]` (no program = list) | `fork` + `exec` | process creation |
| `kill` | `kill [-TERM\|-KILL\|-STOP\|-CONT] <pid>` | `kill` | signals |
| `renice` | `renice <1-4> <pid>` | `renice` (higher = more important here) | priority scheduling |
| `top` | `top [seconds]` | `top` | runtime monitoring (CPU % from run-time counters) |
| `htop` | `htop [-d tenths] [-n count]` | `htop` | live multi-screen monitor with sorting, filtering and signals |
| `sched` | `sched` | - | scheduler configuration and run-queue view |
| `ipcs` | `ipcs` | `ipcs` | queues, mutexes, semaphores with contention counters |
| `liveness` | `liveness` | - | software-watchdog table |
| `free` | `free` | `free` | heap: internal RAM and PSRAM, lowest-ever free |

### Queues, events, watchdog, experiments

| Command | Usage | Concept |
|---|---|---|
| `jobq` | `jobq [status]`, `jobq add <compute\|sleep\|echo> [arg]`, `jobq history`, `jobq flood [n]` | producer side of the bounded queue; backpressure |
| `jobd` | `jobd [start\|stop]` | the consumer daemon |
| `event` | `event`, `event fire <A\|B\|C> [n]` | event group, response time, merged events |
| `stall` | `stall <name>` | fault injection for the watchdog |
| `lab` | `lab list`, `lab race\|sched\|inversion\|phil\|prodcons\|events\|watchdog\|mem\|all` | the built-in experiments (section 8) |

### Diagnostics and administration

| Command | Usage | What it shows / does |
|---|---|---|
| `status` | `status` | **one-screen summary** of the whole OS |
| `uname` | `uname [-a]` | OS, version, kernel |
| `hostname` | `hostname [name]` | device name (persistent setting) |
| `whoami` | `whoami` | `root` (single-user OS) |
| `uptime` | `uptime` | time since boot, load, process count |
| `clear` | `clear` | clear the screen |
| `man` | `man [command]` | manual pages |
| `info` | `info` | boot report: chip, flash/PSRAM detected, board check |
| `heap` | `heap` | heap totals per memory region |
| `tasks` | `tasks` | every FreeRTOS task (kernel view) |
| `stacks` | `stacks` | stack high-water mark of every task |
| `memwatch` | `memwatch`, `memwatch heap <KB>`, `memwatch stack <bytes>` | resource limits and the current check |
| `parts` | `parts` | flash partition table |
| `logs`, `dmesg` | `logs [n\|clear]`, `dmesg [n]` | recent log lines (kept in a RAM ring) |
| `events` | `events` | event-bus counters |
| `svc` | `svc` | services, start times, stable boot |
| `app` | `app [list\|start <n>\|stop <n>]` | daemons |
| `settings` | `settings [list]`, `get k`, `set k v`, `reset k`, `factory-reset` | persistent, validated settings |
| `ota` | `ota [status\|confirm\|rollback]` | OTA slot state and rollback policy |
| `safemode` | `safemode [status\|enter\|clear]` | crash-loop protection |
| `pins` | `pins [gpio]` | which GPIO pins are safe on this module |
| `memtest` | `memtest [psram\|internal] [kb]` | pattern memory test |
| `crash` | `crash [info\|erase]` | the stored crash dump |
| `telemetry` | `telemetry on [ms]`, `telemetry off` | the data feed for the dashboard |
| `reboot` | `reboot` | planned restart (not counted as a crash) |

Settings keys: `mon_period_s` (sysmon period), `lowmem_kb` (heap warning), `stack_warn_b` (stack warning), `tick_ms`
(ticker period), `hostname`.

**What does not exist, and why:** no pipes (`|`), no scripting, no `sudo` or users, no network commands, no `vi`. The shell
is intentionally small enough to be understood completely.

---

## 8. The built-in experiments

Every experiment is **safe by construction**: bounded in time, uses timeouts, never overflows a stack on purpose, never
writes outside memory it owns, and never crashes the chip. They are started with the `lab` command; with the dashboard
open you also see charts.

| Command | What it demonstrates | What to look for |
|---|---|---|
| `lab race` | a **race condition** and a **mutex**: four runs (one core / two cores, each without and with a mutex) | lost updates without the mutex (always on one core); exactly 2 × N with it; the *contended* counter shows how often the mutex made a task wait. `lab race 200000 unsafe` forces more overlap |
| `lab sched` | **priority scheduling under overload**: three periodic tasks H, M, L needing 110 % of one CPU, with priorities versus equal priority | with priorities H and M meet every deadline and L absorbs the overload; with equal priority everyone suffers, including H. Two timeline (Gantt) charts are drawn |
| `lab inversion` | **priority inversion** and **priority inheritance** | how long the high-priority task waited with a binary semaphore versus a mutex, and the low-priority task's priority over time (6 → 10 → 6) |
| `lab phil` | **deadlock**: five dining philosophers | deadlock detected and recovered (timeout on the second fork) versus prevented (fixed fork order) |
| `lab prodcons` | the **bounded buffer** with counting semaphores | produced sum equals consumed sum |
| `lab events` | **event-driven versus polling** | average response time and number of CPU wake-ups for both styles |
| `lab watchdog` | **software watchdog**: stall detection and recovery | the stalled task detected after about a second, logged, and restarted under a new PID |
| `lab mem` | **memory and stack monitoring** with limits | a limit crossing produces a warning event; PASS/FAIL |
| `lab all` | everything above (about 40 s) | a PASS/FAIL table, saved to `/flash/lab_report.txt` (or `/tmp/...` without flash); `cat /proc/labs` shows the last results at any time |

Hands-on sequences that show each idea without the `lab` command:

```
Processes     run heartbeat 2 ; run counter ; ps ; kill -STOP <pid> ; ps ; kill -CONT <pid> ; kill <pid>
Queue         jobq add compute 20000 ; jobq history ; jobd stop ; jobq flood 20 ; jobq status ; jobd start ; jobq history
Events        event fire A ; event fire B 5 ; event ; ipcs
Priorities    run spinner 60 ; run spinner 60 ; top ; renice 4 <pid-of-first-spinner> ; top
Memory        free ; run stackuse 800 ; run stackuse 2000 ; stacks ; run memhog 100 ; memwatch heap 300 ; memwatch ; dmesg 10
Watchdog      run beater w1 ; run beater w2 ; liveness ; stall w1 ; liveness      (after ~1 s: STALLED, restarted)
```

---

## 9. The theory behind it

Each part gives **the idea** in plain words, **where it lives** in the code, and **a command to try**.

### 9.1 What is an operating system?

A computer has hardware (CPU, memory, storage, keyboard, screen). Programs should not each have to know how to drive that
hardware, and several programs must share it without destroying each other. The **operating system (OS)** sits between
hardware and programs and gives them simple services:

| The OS gives programs... | Example on a PC | Example in MiniOS-S3 |
|---|---|---|
| a way to **run several things at once** | many open windows | processes and the scheduler |
| a way to **talk to each other safely** | copy/paste, pipes | queues, events, mutexes |
| **memory** | `malloc` | heap, stacks, PSRAM |
| **files** | folders and documents | `ls`, `cat`, `/proc`, `/home`, `/flash` |
| a **user interface** | desktop, terminal | the shell and the dashboard |
| **protection and recovery** | "program not responding" | watchdogs, safe mode |

The **kernel** is the core part that schedules tasks and manages resources. Here it is **FreeRTOS**, a real-time kernel.
A **real-time** OS is one where *when* something finishes matters as much as *whether* it finishes: a brake controller
that answers in two seconds is wrong. That is why this project measures latency and deadlines.

### 9.2 Task, thread, process, PID

* A **task** (FreeRTOS's word) is a function that runs as if it had the CPU to itself, with its own **stack** (a private
  notepad for local variables and function calls) and a **priority**. It is like a *thread*.
* A **process** (Linux's word) is a running program plus its bookkeeping: an ID (**PID**), a name, a state, an exit code,
  signals. FreeRTOS has no such thing. **This project built it**: a table where every row is a *process control block*
  (PCB) wrapping one FreeRTOS task.
* On Linux a process also has its own protected memory. The ESP32-S3 has no MMU, so all processes share one memory space:
  they are "process-like threads". A buggy one can still damage the others, which is why the watchdogs and safe mode exist.

*Where:* `components/os_core/os_proc.c`. *Try:* `ps`, `run counter`, `ps` (PROGRESS grew), `kill <pid>`.

### 9.3 The scheduler: who gets the CPU?

There are more tasks than CPU cores (the S3 has 2). The **scheduler** decides which task runs now. FreeRTOS uses these rules:

1. Every task is in one **state**: **Running** (on a core), **Ready** (could run, waiting for a core), **Blocked** (waiting
   for time, a message or a lock; it costs no CPU) or **Suspended** (stopped by `kill -STOP`).
2. The scheduler always runs the **highest-priority Ready task**. Here **a higher number means more important** (the
   opposite of Linux `nice`). Idle = 0; kernel daemons 4–6; user processes 1–4; experiments up to 12.
3. **Preemption:** if a higher-priority task becomes Ready, it takes the CPU *immediately*, even if a lower one was in the
   middle of its work.
4. **Time slicing:** tasks of the *same* priority share the CPU in turns. A turn is one **tick**; the tick here is
   **10 ms** (100 Hz).
5. When nothing is Ready, the **idle task** runs (it can put the CPU to sleep).

The two cores share one list of Ready tasks (SMP). A task can be **pinned** to one core; some experiments pin tasks to
core 1 on purpose so that they compete for a single CPU and priorities become visible.

*Where:* the scheduler is FreeRTOS; this project *sets* priorities (`os_proc_spawn`, `os_proc_renice`) and *measures* the
result (`os_labs/labs_sched.c`, the CPU sampler in `os_core/os_diag.c`). *Try:* `sched`; `run spinner 60 ; run spinner 60 ; top`
(each about 30 % of the chip); `renice 4 <pid> ; top`; `lab sched`.

### 9.4 Blocking instead of busy-waiting

A **busy-wait** is `while (!ready) {}`: the task burns CPU just to look at a flag. **Blocking** means the task tells the
scheduler "wake me when X happens" (a time, a message, a lock) and leaves the Ready list; the CPU can run other tasks or
sleep. Every wait in MiniOS-S3 is a blocking wait (`os_proc_sleep`, queue receive, event-group wait, mutex take). The
only busy loops are *workloads simulated on purpose* (the experiment CPU-burners, `spinner`, `memtest`).

*Try:* `run counter`, then `top`: `counter` shows about 0 % CPU although it counts ten times a second.

### 9.5 Talking between tasks (IPC)

Tasks must not scribble in each other's variables; they send **messages**.

* **Queue and the producer/consumer pattern.** A **queue** is a waiting line of messages with a fixed length. The
  **producer** puts messages in, the **consumer** takes them out. If the queue is empty the consumer **blocks**; if it is
  full the producer is told "full" (**backpressure**, otherwise memory would grow without limit). In MiniOS-S3 the
  **shell is the producer** and the **`jobd` daemon the consumer**; the queue holds 8 jobs. *Try:* `jobq add compute 20000 ;
  jobq history`; `jobd stop ; jobq flood 20 ; jobq status` (8 accepted, 12 rejected).
* **Task notification.** The lightest signal: "wake task X". Used by `kill` to wake a sleeping process.
* **Event group (flags).** A set of bits. `evtd` sleeps until any of the bits A/B/C is set. Bits are *flags, not
  counters*: firing A twice before `evtd` runs makes **one** event ("merged"). If every event must be handled, use a queue
  or a counting semaphore. *Try:* `event fire A`, `event fire B 5`, `event`.
* **The event bus.** Modules publish small events ("process started", "task stalled", "stack low"); one dispatcher task
  delivers them to subscribers. Publishers never call subscribers directly, so modules stay independent. *Try:* `events`.
* **Seeing all IPC objects.** FreeRTOS creates queues and mutexes but keeps no list. This project added a registry with
  names and counters. *Try:* `ipcs` (mutex columns: A = takes, B = contended; queue columns: A = sent, B = received, C =
  failed because full).

### 9.6 Sharing data safely: synchronization

* **Race condition.** `counter = counter + 1` looks like one step but is three: **read, add, write**. If two tasks
  interleave, both may read the same old value and both write old+1: **one increment is lost**. A **critical section** is a
  stretch of code that must run without interleaving.
* **Mutex.** A mutual-exclusion lock lets one task at a time into a critical section; the others block until it is released.
  The task that takes it must release it; keep the section short. *Try:* `lab race`.
* **Semaphores.** A **counting semaphore** counts available resources or events (take = use one, blocks at zero; give = add
  one). A **binary semaphore** is a counter limited to 0/1 used as a signal. A semaphore has no owner. In the **bounded
  buffer**, `empty` counts free slots, `full` counts filled slots and a mutex protects the indexes. *Try:* `lab prodcons`.
* **Priority inversion and inheritance.** Low-priority L holds a lock, high-priority H waits for it, and medium M (which
  does not need the lock) keeps preempting L. H, the most important task, waits behind M, a less important one. This nearly
  lost the Mars Pathfinder mission in 1997. A FreeRTOS **mutex** fixes it by **priority inheritance**: while H waits, L
  runs at H's priority, finishes, and releases. A binary semaphore does not do this. *Try:* `lab inversion`.
* **Deadlock.** Tasks wait for each other forever. It needs four things at once: **mutual exclusion**, **hold and wait**,
  **no preemption** of locks, **circular wait**. Five dining philosophers (each needs two forks) show it. *Detection and
  recovery:* time out on the second fork, put the first back, retry. *Prevention:* remove the circular wait by always
  taking the lower-numbered fork first. *Try:* `lab phil`.

### 9.7 Event-driven design versus polling

*Polling* wakes every tick to look whether something happened. *Event-driven* sleeps until the event itself wakes you. The
event-driven style uses no CPU while idle and reacts faster. *Try:* `lab events`; `event fire A` shows the daemon's
response time in microseconds.

### 9.8 Memory: stack, heap, PSRAM

* **Stack**: per task, fixed size chosen at creation; holds local variables and call frames. Too small → **stack overflow**
  → crash. Too big → wasted RAM. FreeRTOS records the **high-water mark** (the *least* free stack ever seen), which tells
  you how close a task came to overflowing (`stacks`, `STACK-FREE` in `ps`).
* **Heap**: the shared pool for `malloc`. This board has two kinds of RAM: **internal RAM** (fast, about 370 KB free) and
  **PSRAM** (8 MB, bigger, slower). The RAM file system keeps its data in PSRAM.
* **Limits**: the supervisor warns (log line plus event) when free internal heap or any task's free stack falls below a
  limit (`memwatch`). *Try:* `free`, `run memhog 100`, `free`, `memwatch heap 300`, `lab mem`.

### 9.9 Watchdogs and recovery

* **Hardware watchdog (task watchdog, TWDT)**: an ESP32 timer. The three kernel daemons must "feed" it every loop; if one
  hangs, the chip resets itself. This is the last-resort safety net (provided by ESP-IDF, configured here).
* **Software watchdog (liveness monitor)**: this project's own code. Each watched process calls `live_beat()` ("I am
  alive"). A monitor checks the age of the last heartbeat; older than the limit → **STALLED** → log warning, event, and a
  recovery action (kill and restart the process). It recovers *one* task without resetting the whole system.
* **Crash-loop protection (safe mode)**: if the system reboots badly three times in a row, the next boot starts only the
  core services and the shell, so you can investigate. A boot counts as "good" after 30 s of health.
* **Core dump**: if the chip ever panics, a snapshot is stored in flash for later analysis (`crash info`). The project
  never crashes on purpose.

*Try:* `lab watchdog`, or by hand `run beater w1`, `stall w1`, `liveness` (twice, 2 s apart).

### 9.10 Files and the virtual file system

Different storage (RAM, flash, "nothing at all" like `/proc`) looks the same to the user: one tree of paths. The **VFS** is
the layer that sends each path to the right **back-end** (the table in section 6.3). *Where:* `components/os_fs/os_fs.c`,
`components/os_core/os_procfs.c`. *Try:* `ls /proc`, `df`, `mount`, `echo hi > /tmp/a ; cat /tmp/a`, `echo hi > /home/a ;
reboot ; cat /home/a`.

### 9.11 Shell, commands and signals

The **shell** reads a line, splits it into words, finds the command and runs it (read–eval–print loop). The line editor
(`sh_line.c`) is this project's; the **commands are all this project's** and are registered with a manual page (`man`). A
**signal** is a message to a process:

| Signal | Meaning | Implementation |
|---|---|---|
| TERM (15) | "please exit" | sets a flag and wakes the process; it cleans up and leaves |
| KILL (9) | "exit now" | TERM first, then after 300 ms the task is deleted by force (risky: it cannot release locks) |
| STOP (19) / CONT (18) | pause / resume | suspend / resume the task |

Kernel processes (`os_evt`, `os_super`, `os_live`) cannot be signalled ("Operation not permitted"), like PID 1 on Linux.
*Try:* `run counter ; kill -STOP <pid> ; ps ; kill -CONT <pid> ; kill <pid>`.

### 9.12 Priority scheduling under overload

Three periodic tasks need 110 % of one CPU: H (important, 15 ms every 50 ms), M (30 ms every 100 ms), L (unimportant, 50 ms
every 100 ms). Somebody must fall behind. A **deadline miss** is a job finishing after the next one was due.

* **With priorities** H and M meet their deadlines and **L absorbs the whole overload**. That is *graceful degradation*,
  the reason real-time systems use priorities.
* **With equal priorities** the CPU is shared in time slices; every task is slowed, **including H**.

The dashboard draws a **timeline (Gantt) chart** of the first 1.5 s of each run: each bar is a job; a long bar stretching
over other lanes means the task was preempted.

### 9.13 Monitoring (observability)

You cannot manage what you cannot see. MiniOS-S3 exposes its state three ways: commands (`status`, `top`, `htop`, `ps`,
`free`, `stacks`, `ipcs`, `liveness`), virtual files (`/proc/...`) and a machine-readable feed (`telemetry`) that the
dashboard draws. All three read the same internal tables.

### 9.14 Terminal handling

A serial terminal only receives bytes. Arrow keys arrive as escape sequences (for example Esc `[` `A`), colours and cursor
movement are escape sequences the board sends back. `nano` and `htop` use the terminal's *alternate screen* (a separate
screen that is restored when the program exits), redraw only the rows that changed to save serial bandwidth, and silence
log output while they run (log lines are still stored for `dmesg`).

---

## 10. How it is built

### 10.1 Design goals

1. **Look and feel like a small Linux**, because that makes the OS ideas tangible: commands, PIDs, signals, `/proc`.
2. **Make the invisible visible.** Scheduling, locking and memory are invisible by nature, so everything is countable
   (`PROGRESS`, `contended`, `lowest-free`) and drawable (dashboard, timelines).
3. **Safe by construction.** Every experiment is bounded, uses timeouts, never overflows a stack on purpose and never
   writes outside memory it owns.
4. **Small, layered, explainable.** Each component has one job and depends only on layers below it.

### 10.2 Layers

```
 +--------------------------------------------------------------------------------+
 |  Dashboard (tools/minios-desktop.html)       serial console (idf.py monitor ...) |   user interface
 +--------------------------------------------------------------------------------+
 |  os_shell    55 commands, line editor, nano, htop, cat, telemetry feed          |
 +--------------------------------------------------------------------------------+
 |  os_labs     the 8 experiments                                                  |
 |  os_apps     daemons (sysmon, jobd, evtd, ticker) and runnable programs (/bin)  |
 +--------------------------------------------------------------------------------+
 |  os_fs       virtual file system: ramfs, procfs, binfs, FAT (/flash, /home)     |
 +--------------------------------------------------------------------------------+
 |  os_core     process table, IPC registry, event bus, software watchdog,         |
 |              supervisor, settings, safe mode, OTA policy, /proc registry, logs  |
 +--------------------------------------------------------------------------------+
 |  board_hal   hardware facts: flash/PSRAM check, GPIO safety map                  |
 +--------------------------------------------------------------------------------+
 |  FreeRTOS kernel + ESP-IDF (drivers, FAT, NVS, console, bootloader)             |   not ours
 +--------------------------------------------------------------------------------+
 |  ESP32-S3: 2 x Xtensa LX7, 16 MB flash, 8 MB PSRAM                              |
 +--------------------------------------------------------------------------------+
```

Rule: **a layer may call down, never up.** For example `os_core` knows nothing about the shell; `/proc` entries of higher
layers register themselves *into* a registry that lives in `os_core` (a technique called *dependency inversion*). The
shell and `main` depend on everything below.

### 10.3 Boot sequence

```
power on / reset
 └ ROM bootloader (inside the chip)          loads the second-stage bootloader from flash 0x0
   └ ESP-IDF bootloader                      reads the partition table (0x8000), picks factory/ota_x, handles OTA rollback
     └ ESP-IDF startup                       clocks, heap, PSRAM, FreeRTOS scheduler starts
       └ app_main()   (main/main.c)
           1 os_log_init()        start capturing log lines into a RAM ring (before anything can fail)
           2 os_safemode_init()   read the crash-loop counter from RTC RAM: normal boot or SAFE MODE?
           3 os_ota_boot_check()  are we running an unconfirmed OTA image?
           4 boot report          chip, flash/PSRAM detected, board check, reset reason
           5 system_init()        start services IN ORDER (each declares its dependencies):
               kernel      process table, IPC registry, /proc entries exist before any task is created
               events      event queue + dispatcher task (os_evt)
               settings    NVS flash settings (validated keys)
               fs          ramfs, /etc /tmp, mount /flash (FAT), create /flash/home
               supervisor  1 s tick task (os_super)
               liveness    software-watchdog monitor task (os_live)
               labs        registers /proc/labs
               apps        registers daemons/programs; starts them unless SAFE MODE
               shell       the shell task; the prompt appears
```

`svc` prints this table with start times. A service whose dependency failed is refused ("FAILED") instead of starting into
a broken state.

### 10.4 Tasks

| Task | Prio | Core | Stack | Job | Watched by |
|---|---|---|---|---|---|
| `os_evt` | 5 | any | 3072 | dispatch events to subscribers | hardware TWDT |
| `os_super` | 4 | any | 4096 | 1 s tick: CPU sampler, service health, heap/stack limits, "stable boot", OTA confirm | hardware TWDT |
| `os_live` | 6 | any | 3072 | software watchdog: every 100 ms check heartbeats, detect stalls, run recovery | hardware TWDT |
| `sh_line` | 2 | any | 10240 | the shell: line editor, command dispatch | - (blocks on input, which is normal) |
| `sysmon` | 3 | any | 3072 | publishes a health tick | - |
| `jobd` | 5 | any | 3072 | consumer of the job queue | - |
| `evtd` | 5 | any | 3072 | waits on the event group, handles A/B/C | - |
| `ticker` | 2 | any | 2560 | template daemon: publishes a user event | - |
| `telemetryd` | 3 | any | 6144 | only while `telemetry on`: sends data for the dashboard | - |
| programs from `run` | 2-3 | any | 2560-4096 | `heartbeat`, `counter`, `spinner`, `memhog`, `beater`, `stackuse` | `beater`: software watchdog |
| experiment tasks | 5-12 | pinned | 2560-3072 | temporary, created by `lab ...` | - |

FreeRTOS and ESP-IDF also run `IDLE0/1` (prio 0), `ipc0/1` (24), the timer service and the main task. `tasks` shows all of
them; `ps` shows only this OS's process table. (An idle `console_repl` task from ESP-IDF may also appear in `tasks`; it is
created but never started.)

**Priority ladder** (higher = more important): 24 inter-core calls · 12 experiment watcher · 10/8/6 scheduler-experiment
tasks · **6 `os_live`** · 5 `os_evt`, `jobd`, `evtd` · **4 `os_super`** · 3 `sysmon`, `telemetryd` · **2 user programs
and the shell** · 0 idle. `renice` only accepts 1-4 so user processes can never starve the kernel daemons.

### 10.5 Communication and synchronization objects

| Object | Type | Producer → consumer / users | Purpose |
|---|---|---|---|
| `job_queue` | FreeRTOS **queue**, 8 items | shell → `jobd` | producer/consumer, backpressure |
| event queue | FreeRTOS **queue**, 16 items | every module → `os_evt` | decoupled notifications |
| `event_group` | FreeRTOS **event group** | `event fire` → `evtd` | event-driven wake-up with flags |
| task notification | FreeRTOS **notification** | `kill`/TERM → sleeping process | cheapest wake-up |
| `proc_table` | **mutex** | all spawn/kill/ps callers | protect the process table |
| `ramfs_lock` | **mutex** | shell, experiments, `/proc` readers | protect the file tree |
| settings lock | **mutex** | shell + daemons | protect the NVS handle |
| subscriber lock | **mutex** | publishers vs dispatcher | protect the subscriber list |
| console lock | **recursive mutex** | line editor, log output | one writer at a time on the screen |
| log ring, CPU table, event ring, IPC registry, liveness table | **spinlock** | many tasks | very short critical sections |
| `race_mutex`, `inv_*`, `fork0-4`, `pc_*` | mutexes / semaphores | experiments | the experiments themselves |

`ipcs` lists them live with contention counters.

### 10.6 Data flow

* **Command → effect:** you type → the line editor collects the line → the command function runs → reads or changes OS
  tables (always through the lock that guards them) → prints.
* **Producer/consumer:** `jobq add` → `job_queue` → `jobd` runs it → result in a history ring → `jobq history`.
* **Event:** a module calls `os_events_publish()` → event queue → `os_evt` → subscribers (for example the telemetry ring
  → dashboard feed).
* **Liveness:** watched process → `live_beat()` → `os_live` compares age with its limit → stall → event and restart
  through the process table.
* **Monitoring:** `os_super` samples run-time counters once per second → the CPU % shared by `top`, `htop`, `ps`,
  `/proc/tasks` and the dashboard.
* **Dashboard:** `telemetryd` → a data line every 1.5 s (plus events, experiment results and timelines) → the same USB
  cable → the browser.
* **Logs:** `ESP_LOG*` → the log hook stores the line in a RAM ring (`dmesg`) and prints it above the prompt, redrawing
  the prompt; while `nano` or `htop` runs the printing is skipped (the line is still stored).

### 10.7 Memory and flash

Flash layout (16 MB, `partitions.csv`):

| Partition | Offset | Size | Use |
|---|---|---|---|
| bootloader | 0x0 | 32 KB | ESP-IDF second-stage bootloader |
| partition table | 0x8000 | 4 KB | this table |
| `nvs` | 0x9000 | 64 KB | persistent settings |
| `otadata` | 0x19000 | 8 KB | OTA slot choice / rollback state |
| `phy_init` | 0x1B000 | 4 KB | radio calibration (unused) |
| `coredump` | 0x20000 | 256 KB | crash dumps |
| `factory` | 0x60000 | 2.5 MB | the OS (`idf.py flash` writes here) |
| `ota_0`, `ota_1` | 0x2E0000, 0x560000 | 2.5 MB each | update slots (the download path is future work) |
| `storage` | 0x7E0000 | 8.125 MB | FAT disk mounted at `/flash` (`/home` lives in `/flash/home`) |

The firmware image is well under 1 MB, so the 2.5 MB app partition is mostly free (`idf.py size` shows the exact number).
The RAM file system takes up to 1 MB of PSRAM (48 KB if there is no PSRAM).

### 10.8 Events defined (version 1)

`BOOT_COMPLETE, SERVICE_STATE, APP_STATE, SETTINGS_CHANGED, HEALTH_TICK, LOW_MEMORY, SAFE_MODE, SYSTEM_STABLE, TASK_STALL,
TASK_RECOVERED, PROC_STATE, STACK_WARN`; ids from 100 up are free for your own.

---

## 11. FreeRTOS and ESP-IDF versus what this project implements

A quick test: if the thing has an `x...` or `v...` FreeRTOS function name (queue, mutex, event group, task), the
**mechanism** is FreeRTOS. If it has a PID, a name in `ps`, a manual page, a `/proc` file, an experiment, a dashboard card
or a `kill` signal, **this project** built it, on top of those mechanisms.

### Provided by FreeRTOS (the kernel): used, not written here

| Feature | API used | Used for |
|---|---|---|
| tasks, priorities, preemptive scheduler, time slicing, tick | `xTaskCreate`, `xTaskCreatePinnedToCore`, `vTaskDelay`, `vTaskDelayUntil`, `vTaskPrioritySet` | every process and experiment task |
| task states, suspend / resume | `eTaskGetState`, `vTaskSuspend`, `vTaskResume`, `vTaskDelete` | `ps`, `kill -STOP/-CONT/-KILL` |
| queues | `xQueueCreate`, `xQueueSend`, `xQueueReceive` | job queue, event bus |
| mutexes **with priority inheritance** | `xSemaphoreCreateMutex`, `xSemaphoreTake/Give` | all locks, `lab inversion` |
| binary / counting semaphores | `xSemaphoreCreateBinary/Counting` | `lab inversion`, `lab prodcons` |
| event groups | `xEventGroupSetBits`, `xEventGroupWaitBits` | `evtd` |
| task notifications | `xTaskNotifyGive`, `ulTaskNotifyTake` | `os_proc_sleep`, `lab events` |
| run-time statistics, stack high-water mark | `uxTaskGetSystemState`, `uxTaskGetStackHighWaterMark` | CPU %, `stacks` |
| heap | `heap_caps_malloc/free`, `heap_caps_get_*` | memory commands, ramfs |

### Provided by ESP-IDF (the SDK): used as a service

| Feature | Used for |
|---|---|
| bootloader, partition table, OTA slots and **rollback mechanism** | boot chain; `ota` commands |
| **hardware task watchdog (TWDT)** | last-resort watchdog for the 3 kernel daemons |
| NVS (non-volatile key-value storage) | persistent `settings` |
| FATFS + wear levelling + VFS driver | the `/flash` disk |
| console command parser and UART/USB drivers | turning a typed line into a command call |
| core dump to flash | crash analysis (`crash info`) |
| flash / PSRAM / chip information APIs | `info`, `board_hal` |

### Implemented by this project: the OS itself

| Feature | File | Notes |
|---|---|---|
| **process table**: PID, name, state, exit code, progress counter, signals TERM/KILL/STOP/CONT, `renice`, restart, zombie reaping | `os_core/os_proc.c` | FreeRTOS has tasks, not processes |
| interruptible sleep (`os_proc_sleep`) | `os_proc.c` | blocks on a notification so TERM wakes it |
| **IPC registry** with names, contention and queue-full counters (`ipcs`) | `os_core/os_ipc.c` | FreeRTOS keeps no list of its objects |
| **software watchdog** (heartbeats, stall detection, recovery, fault injection) | `os_core/os_liveness.c` | different from the hardware TWDT |
| **supervisor**: health checks, CPU sampler, heap/stack limit warnings, stable-boot logic | `os_core/os_supervisor.c`, `os_diag.c` | |
| **event bus** (versioned event IDs, dispatcher, subscribers) | `os_core/os_events.c` | built on one FreeRTOS queue |
| service manager with dependency order and health | `os_core/os_service.c` | |
| validated settings table (ranges, types, defaults) | `os_core/os_settings.c` | NVS underneath |
| **crash-loop protection / safe mode** (counter in RTC RAM) | `os_core/os_safemode.c` | |
| OTA **policy**: confirm only after a healthy run, else roll back | `os_core/os_ota.c`, supervisor | the mechanism is ESP-IDF's |
| log ring buffer (`dmesg`, `logs`) and the prompt-aware log hook | `os_core/os_log.c` | |
| **virtual file system**: ramfs tree, path routing, `/bin`, mount handling, persistent `/home` | `os_fs/os_fs.c` | |
| **procfs** (`/proc/*` generated on demand) | `os_core/os_procfs.c` | |
| daemon framework; **job queue + `jobd`**; **event daemon `evtd`**; program table | `os_apps/*` | |
| **all eight experiments** | `os_labs/*` | race, sched, inversion, phil, prodcons, events, watchdog, mem |
| **55 shell commands** + `man` pages + `status` | `os_shell/sh_*.c` | |
| **line editor** (history, completion, prompt always last) | `os_shell/sh_line.c` | |
| **terminal toolkit**, `cat`, **`nano`**, **`htop`** | `os_shell/sh_term.c`, `sh_cat.c`, `sh_nano.c`, `sh_htop.c` | |
| telemetry feed and the **dashboard** | `os_shell/os_telemetry.c`, `tools/minios-desktop.html` | |
| board checks and GPIO safety classification | `board_hal/board_hal.c` | |

---

## 12. Design decisions and limitations

| Decision | Reason |
|---|---|
| FreeRTOS as the kernel, an OS layer on top | writing a scheduler from scratch would not teach the *use* of OS services and would be unsafe on hardware |
| a process table on top of tasks | gives PIDs, signals, `ps`/`kill` (the Linux feel) without an MMU |
| bounded queue with a non-blocking send | shows backpressure instead of silent memory growth |
| experiments pin tasks to core 1 | to make tasks compete for ONE CPU; on two cores the scheduler would just run them in parallel |
| two watchdog layers | the software one recovers a single task; the hardware one is the last resort |
| TWDT idle-task check off | the experiments deliberately run CPU-bound work; it must never look like a crash. The 3 kernel daemons are still watched |
| `renice` limited to 1-4 | a user process must not starve the kernel daemons |
| no deliberate crashes | experiments must be repeatable and safe |
| FAT (not LittleFS) for `/flash` | FAT with wear levelling is part of ESP-IDF itself: no external component download needed |
| `/home` on flash, `/tmp` and `/etc` in RAM | like Linux: personal files persist, temporary ones do not |
| own line editor instead of the ESP-IDF one | the ESP-IDF editor switches itself off for good if the terminal answers its start-up question late, and cannot redraw the prompt after log output |
| the dashboard is one HTML file over Web Serial | no install, no Wi-Fi, works offline |

**Limitations**

* No MMU: no virtual memory and no memory protection between processes.
* Programs are compiled in; there is no executable loader.
* Single user (root), no passwords, no network services.
* One shell session; no pipes (`|`) or scripting.
* `nano` has no undo; files are limited to 60 KB. History is kept in RAM only.
* Text printed with plain `printf` by background tasks (for example the result lines of a long experiment) can still
  appear after the prompt; log lines are handled properly.
* Flash storage has no journal: cutting power during a write can lose the file being written.

---

## 13. Project layout

```
CMakeLists.txt          top-level build file
partitions.csv          16 MB flash layout
sdkconfig.defaults      base configuration (sdkconfig.usbconsole / .release / .qemu are optional variants)
main/                   app_main() and system_init(): which services exist and in which order they start
components/
  board_hal/            hardware facts: flash/PSRAM check, GPIO safety map (the only place with pins)
  os_core/              event bus, process table, IPC registry, software watchdog, supervisor, settings,
                        safe mode, OTA policy, /proc registry, diagnostics, log ring
  os_fs/                virtual file system: ramfs, procfs, binfs, FAT (/flash, /home)
  os_apps/              daemons (sysmon, jobd, evtd, ticker) and runnable programs (/bin)
  os_labs/              the eight experiments
  os_shell/             the shell: os_shell.c (start-up), sh_line.c (line editor), sh_core.c / sh_files.c /
                        sh_proc.c / sh_diag.c / sh_labs.c (commands), sh_cat.c, sh_nano.c, sh_htop.c,
                        sh_term.c/.h (terminal toolkit), os_telemetry.c (dashboard data feed)
tools/
  minios-desktop.html   the live dashboard
```

---

## 14. Configuration and customising

| I want to... | Do this |
|---|---|
| change the code | edit the files, then `idf.py build flash monitor` (a rebuild takes seconds) |
| use the **native USB** socket as console | `idf.py -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.usbconsole" set-target esp32s3`, build, flash, and plug into the **USB** socket |
| make a smaller, quieter build | add `sdkconfig.release` to `SDKCONFIG_DEFAULTS` the same way |
| change a setting interactively | `idf.py menuconfig` (arrows, Enter, `/` to search, Q then Y to save) |
| change a runtime setting | `settings set <key> <value>` (`mon_period_s`, `lowmem_kb`, `stack_warn_b`, `tick_ms`, `hostname`) |
| start from scratch after strange build errors | delete the `build` folder and the `sdkconfig` file, then `idf.py set-target esp32s3` again |
| see how big the firmware is | `idf.py size` and `idf.py size-components` |
| go back to ESP-IDF's own line editor | in `os_shell.c` change the `#if 1` before `sh_line_start(...)` to `#if 0` |
| add a command | write `int cmd_x(int argc, char **argv)` and register it with `sh_register(...)` together with a manual page |
| add a runnable program | add it to the program table in `components/os_apps/os_prog.c` |

**Can the Arduino IDE be used instead?** Not for this project. The Arduino IDE compiles one `.ino` sketch; MiniOS-S3 is an
ESP-IDF project made of several components with their own build files and a custom partition table. Use the Arduino IDE
only as a plain serial terminal, or for separate small experiments.

---

## 15. Troubleshooting

### Build and flash

| Symptom | Likely cause | What to do |
|---|---|---|
| `idf.py: command not found` | not in an ESP-IDF terminal | use the ESP-IDF PowerShell shortcut, or run `export.sh` in this terminal |
| build stops with `-Werror=...` | a compiler warning (ESP-IDF 6 treats warnings as errors) | read the message and fix the line; do **not** disable the check. A `format-truncation` error means a text buffer is too small for the number or text printed into it: enlarge the buffer |
| build errors right after changing target or version | stale configuration | delete `build/` and `sdkconfig`, run `idf.py set-target esp32s3` |
| no serial port appears | charge-only cable, or missing driver | different cable, then step 1 of the setup |
| "Failed to connect" while flashing | board not in download mode | hold BOOT, tap RESET, release BOOT, retry |
| `PSRAM ID read error: 0x00ffffff` and endless reboot | wrong flash/PSRAM mode: the module is not a WROOM-1 N16R8 | check the module label; WROOM-2 / N16R8V (octal flash) needs different settings in `sdkconfig.defaults` |
| boot report says `board check : MISMATCH` | flash/PSRAM smaller or missing compared with the settings | the board is not what the label says; run `memtest psram` |
| `E (...) esp_core_dump_flash: ...` at boot | the crash-dump partition is empty/unreadable | harmless if `crash info` says "no core dump stored" |
| `status` says `/flash NOT mounted` | the FAT disk could not be formatted/mounted | `dmesg 60` shows why; `idf.py -p PORT erase-flash` then flash again |

### Command line

| Symptom | Likely cause | What to do |
|---|---|---|
| boot log visible but typing does nothing | you are on the other USB socket, or the terminal sends nothing | use the UART/COM socket, or rebuild with `sdkconfig.usbconsole` for the USB socket |
| garbled characters | wrong baud rate | 115200 |
| arrow keys do nothing in `idf.py monitor` on Windows | that monitor may not forward special keys | use the Ctrl alternatives (Ctrl+B/F/P/N/A/E), or PuTTY / Windows Terminal with `idf.py monitor`, or the dashboard terminal |
| `nano` or `htop` draws garbage | a simple serial monitor, or a terminal without cursor addressing | use PuTTY, minicom, `idf.py monitor` or the dashboard terminal |
| blank lines appear whenever you press Enter | the terminal sends CR+LF | set the terminal's Enter/line-ending to CR |
| the terminal looks odd after a full-screen program was interrupted | it did not get the "leave alternate screen" code | press RESET, or run `reset` in the host terminal |
| files disappear after reboot | they were created in `/tmp` or `/etc` (RAM) | save under `/home` or `/flash` |
| `No such file or directory` | wrong path | `pwd`, `ls`; relative paths start at the current directory |
| `lab race` shows 0 lost updates in the two-core case | the cores did not overlap this time | normal; the one-core case always shows them. Try `lab race 200000 unsafe` |

### Dashboard

| Symptom | Likely cause | What to do |
|---|---|---|
| "no Web Serial API" | wrong browser | Chrome or Edge on a PC |
| pill stays `waiting for the board…` | the board is still starting, or another program holds the port | wait a few seconds; press **Reset board**; close `idf.py monitor`, PuTTY and other serial programs |
| yellow message "the board prints text but ignores what is typed" | you are on the native USB socket | use the UART/COM socket |
| yellow message "no data from the board" | cable, port, baud rate or another program | check the cable, the port, 115200 baud, close other programs |
| pill shows `NO DATA` in red | the board crashed, is rebooting, or is very busy | wait: the dashboard re-enables live data by itself; or press **Reset board** |
| pill shows `device lost` | the USB device vanished (board reset, loose cable) | plug it back in; the dashboard reconnects by itself |
| terminal works but the charts are empty | live data is off (you typed `telemetry off`) | type `telemetry on` |
| random resets, port appears and disappears | weak USB port or hub (an S3 with PSRAM draws a lot of current) | a short cable, a different port, no hub |

---

## 16. Glossary

| Term | Meaning |
|---|---|
| **task** | a FreeRTOS function that runs as if it owned the CPU, with its own stack and priority |
| **process** | a task wrapped with an ID (PID), a name, a state, an exit code and signals (this project's process table) |
| **PID / PCB** | process ID / process control block: the table row that describes one process |
| **scheduler** | the kernel part that decides which ready task runs now |
| **preemption** | a higher-priority task taking the CPU immediately from a lower-priority one |
| **time slice / tick** | the turn each equal-priority task gets (one tick = 10 ms here) |
| **ready / running / blocked / suspended** | the states a task can be in |
| **blocking vs busy-wait** | sleeping until woken (no CPU used) versus looping to look at a flag (CPU wasted) |
| **queue** | a fixed-length waiting line of messages between tasks |
| **producer / consumer** | the task that puts items into a queue / the task that takes them out |
| **backpressure** | telling the producer "full" instead of letting memory grow without limit |
| **task notification** | the lightest signal: wake one task |
| **event group** | a set of flag bits a task can wait on; flags, not counters, so quick repeats can merge |
| **event bus** | modules publish small events; one dispatcher delivers them to subscribers |
| **mutex** | a lock letting one task at a time into a critical section; FreeRTOS mutexes use priority inheritance |
| **semaphore** | a counter of available resources or events; a binary one is a 0/1 signal; it has no owner |
| **critical section** | code that must run without interleaving |
| **race condition** | a wrong result that depends on the timing of tasks (a lost update) |
| **priority inversion / inheritance** | a high-priority task stuck behind a medium one because a low one holds a lock / the fix: the lock holder temporarily runs at the waiter's priority |
| **deadlock** | tasks waiting for each other forever (needs mutual exclusion, hold and wait, no preemption, circular wait) |
| **stack / high-water mark** | a task's private memory for calls and local variables / the least free stack ever seen |
| **heap / PSRAM** | the shared `malloc` pool / the extra 8 MB external RAM (bigger, slower) |
| **watchdog** | a monitor that expects regular "I am alive" signals and acts when they stop |
| **heartbeat / stall** | the "I am alive" call of a watched process / missing it for too long |
| **safe mode** | a minimal boot (core services and shell only) after repeated bad reboots |
| **VFS** | the layer that makes RAM, flash and generated files look like one tree of paths |
| **procfs** | files under `/proc` that are generated from live data when read |
| **signal** | a message to a process (TERM, KILL, STOP, CONT) |
| **telemetry** | the machine-readable data feed the dashboard draws |
| **MMU** | memory-management unit; the ESP32-S3 has none, so no virtual memory or process isolation |
| **alternate screen** | a separate terminal screen used by full-screen programs and restored on exit |
