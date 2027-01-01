# File Manager for the Amiga
Don't shoot me down before I explain :) 

I'm not a hardened Amiga user; I went from shared owning both a Vic-20 and C64 with my brothers, to buying my own Commodore Plus/4, Disk drive, and printer (with the funds from my first Job in '85), to jumping straight into PC's. All I've known since is DOS, then Windows and all its variants since. So - I'm used to being able to explore the drives in a visual form - generally with a Tree view style control depicting drives and folders, with a pane showing contents. Recently, i've been expanding my retro computer collection, and am now the owner of a selection of Amigas - which I wished I had the money and time to spend when they were current machines..

I know what you're thinking; "What about Dopus?" :) Yes - its feature rich and almost certainly does more than this program....... but I cant get on with the UI! To me it seems a little all over the place with its selection of buttons for functions. This is entirely my opinionated bias coming from a sheltered PC background! this program is my take on how I want to traverse the amiga file systems...

An Explorer-style file manager for AmigaOS. A tree of drives and drawers is
on the left, and the contents of the chosen drawer are on the right. It runs
on everything from a stock Amiga 500 (68000, Kickstart 1.3, 512K) up to
68060 systems with AmigaOS 3.2. On faster machines with more memory and a
newer Kickstart it gets extra features, but the same program still runs on
the A500.

It is written in C for the Amiga's own libraries, without a C library, and
draws its own interface so that it looks and works the same on Kickstart
1.3 and 3.x.

![File Manager on Workbench 3.2: the tree with the system volume expanded,
its contents as icons, and the context menu of the Tools drawer](docs/screenshot-wb32.png)

*Workbench 3.2 on an A500 with a 68030 accelerator (emulated): the right
mouse button on a drawer in the tree opens its context menu.*

![File Manager on a stock Amiga 500 with Kickstart 1.3: the Workbench 1.3
disk expanded in the tree and the context menu of its System drawer](docs/screenshot-ks13.png)

*The same program on a stock Amiga 500 (68000, Kickstart 1.3, 512K,
emulated), with the Workbench 1.3 disk in DF1.*

## Download

Each disk below is a bootable floppy image (ADF) that starts File Manager
straight away. Write it to a floppy, put it on a Gotek, or insert it in an
emulator.

| Disk | For | Download |
|---|---|---|
| 68000 | Every Amiga: Kickstart 1.3 or later, 512K or more | [filemanager-uat.adf](https://github.com/feralCheese/amiga-filemanager/releases/download/v1.4.0/filemanager-uat.adf) |
| 68020/030 | A 68020 or 68030 and 1 MB or more | [filemanager-uat-030.adf](https://github.com/feralCheese/amiga-filemanager/releases/download/v1.4.0/filemanager-uat-030.adf) |
| 68040/060 | A 68040 or 68060 and 1 MB or more | [filemanager-uat-060.adf](https://github.com/feralCheese/amiga-filemanager/releases/download/v1.4.0/filemanager-uat-060.adf) |

- All three have the same features. The 68020+ builds are compiled for
  speed.
- After Quit (Right-Amiga+Q) you are at the CLI. Type `FileManager` (on the
  68040/060 disk, `FileManager040`) to start it again.
- To install it, copy the program from the disk to your hard disk.
- Older and newer versions are on the
  [Releases](https://github.com/feralCheese/amiga-filemanager/releases) page.

## Features

- **Tree and pane:** the computer at the root of the tree, with every
  mounted drive under it. Each drive shows an icon for its kind (floppy,
  hard disk, CD, RAM, network/host). The pane fills in as a drawer is read,
  so large drawers and slow floppies never block the window.
- **Views:** Icons, List and Details. Large Icons, which shows the files' own
  Workbench icons, is available on 1 MB+ systems with Kickstart 2.0+. You
  can sort by name, size, date or type, or leave a drawer in disk order.
  Each folder remembers its view and sort.
- **File operations:** Open, Copy, Move, Rename, Delete, New Drawer, Copy To
  and Move To with a drawer picker, and editing of protection bits. Batch
  operations show progress and can be cancelled. Copies keep the original's
  date and comment as well as its protection bits, also into and out of
  archives. (The AmigaDOS `Copy` command gives copies a new date and no
  comment unless you add `CLONE`, or `DATES` and `COM`.)
- **Clipboard and drag and drop:** cut, copy and paste. Drag and drop works
  within a window, between File Manager windows, and with Workbench.
- **Archives as folders:** ZIP and LHA/LZH archives are browsed like
  drawers. Supported methods:
  - ZIP: stored and deflate.
  - LHA: every LHA method (lh0 to lh7 and lhx) and LArc's lzs, lz5 and
    lz4.

  You can extract from archives, create new ones ("Create ZIP...",
  "Create LHA..."), and change existing ones like a drawer: Paste, drag and
  drop, New Drawer, Delete, Rename and Replace.
  - Adding leaves what is in the archive untouched and needs no extra room.
  - Deleting, renaming and replacing write a second archive, which then takes
    the first one's place. The disk needs room for it. If there is none, the
    command is refused and says how much is needed.
  - Dragging into or out of an archive copies. Hold Shift to move.
  - If the Amiga is switched off while something is added to a ZIP, other
    programs may not open it. File Manager does, and the next file you add
    repairs it. If it is switched off while a second archive is written, a
    file `FileManager.tmp0` may be left over: delete it. Only if the archive
    itself is missing, that file is the complete archive: rename it.
  - Comments and protection bits in archives cannot be changed yet, nor can
    encrypted, multi-disk and ZIP64 archives.

  Drawers can be nested up to 32 deep, in archives and on disks. A drawer with
  more is refused before anything of it is copied; deleting it works, and so
  does moving it within a disk.

  Unpacking a ZIP needs 33K of free memory in one piece, and adding to one
  16K. An LHA archive needs up to 42K. All of it only while the command runs.
- **Long names:** names of up to 106 characters work in full, on disks that
  take them (such as `DOS\7`) and in archives, and so do paths of up to 255
  characters. A name that is too long for the destination disk is shortened
  so that it stays unique ("A long na~1.txt"), and the result says how many
  were.
- **Address toolbar:** Back, Forward, Up and Refresh, plus a location field
  that takes typed paths, volume names, drive names and assigns. On
  Kickstart 2.0 and later, clicking into the field selects its text, so
  typing replaces it.
- **Options:** File > Options... sets whether the toolbar is shown and the
  default view for drawers whose view has not been remembered.
- **Keyboard:** F10 opens the menus and Shift+F10 the context menu, so every
  command works without the mouse. Help > Keys lists the keys.
- **Format:** floppies (full or quick, verify, bootable) and other drives
  after typing the volume's name. The disk the system booted from is
  refused.
- **Icons:** programs get their own icon. A name cut short in the pane shows
  in full when the pointer rests on it.
- **Follows the system:** shows disks as they are inserted or removed, and,
  on Kickstart 2.0 and later, refreshes a drawer when another program
  changes it. It never puts up an "insert volume" requester for a disk that
  has gone.
- **Search:** finds files in a drawer and, optionally, its subdrawers, with
  results shown as they are found. If some drawers could not be searched, the
  status bar says so.
- **Properties:** cards for the computer (chipset, Kickstart, CPU, memory),
  drives (capacity, used and free space), drawers and files. The AmigaDOS
  comment of a file or drawer is shown there and can be edited.

## Builds

There are three builds, all with the same features:

| File | CPU | Use on |
|---|---|---|
| `FileManager` (68000 build) | 68000 or better | any Amiga, Kickstart 1.3 or later, 512K |
| `FileManager` (68020/030 build) | 68020 or better | accelerated Amigas |
| `FileManager040` | 68040/68060 | 68040 and 68060 systems |

- The 68000 build is optimised for size, so that it fits a 512K machine. The
  accelerated builds are optimised for speed.
- An accelerated build refuses to start on a plain 68000 and says to use the
  68000 build.
- Earlier versions called the program `filemanager.exe`. If a script or
  menu of yours starts it by that name, change it to `FileManager`.

## Building

You need:

- Windows with PowerShell 5.1.
- Visual Studio Code with the
  [Amiga C/C++ Compile, Debug & Profile](https://marketplace.visualstudio.com/items?itemName=BartmanAbyss.amiga-debug)
  extension. It provides `m68k-amiga-elf-gcc`, GNU make, `elf2hunk` and
  `exe2adf`. Its path is set at the top of `tools/make-adf.ps1`,
  `tools/bootadf.ps1` and `tools/oneplane/build.ps1`.
- Python 3, for the boot floppies.

Then:

```powershell
.\tools\make-adf.ps1             # 68000 build: out\FileManager and two boot floppies
.\tools\make-adf.ps1 -Cpu 68030  # out\030\FileManager
.\tools\make-adf.ps1 -Cpu 68060  # out\060\FileManager040
.\tools\make-adf.ps1 -Cpu all    # all three, plus three floppies for real hardware
```

- The floppies (`filemanager*.adf`) are written to the `winuae` folder
  beside the project. Each one boots straight into File Manager.
- `filemanager-uat.adf` (68000), `filemanager-uat-030.adf` (68020/030) and
  `filemanager-uat-060.adf` (68040/060) are meant for trying it on real
  hardware.
- `-Report` makes a test build that prints memory and volume reports on the
  CLI. Normal builds are silent.
- The Makefile also writes `FileManager.exe` beside each program. This is
  the same file, for the VS Code debugger, which only starts files named
  `.exe`. It never goes on a floppy.

## Testing

`tools/tests` holds scripts that drive WinUAE:

- They boot the floppies, type and click through the program, and take
  screenshots.
- They need WinUAE and Kickstart ROMs (not included).
- They use the configurations in the `winuae` folder beside the project.

The Python checks compare what the Amiga extracted or created with host
tools:

- `check-lha-host.py` tests the LHA code on the PC.
- `check-deep.py` copies, moves and searches deeply nested drawers there.
- `check-lha-adf.py` and `check-extract.py` read the results back out of the
  floppy images.

## Licence

File Manager is free software: you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the Free
Software Foundation, version 3. See [LICENSE](LICENSE).
