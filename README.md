# EOS

**E**chobreak **O**perating **S**ystem — a 64-bit x86_64 kernel with a
two-stage BIOS bootloader that goes real mode → protected mode → long mode,
and a ring-3 multitasking userland on top.

What's inside:

- 4-level paging with NX, on-demand 2 MiB → 4 KiB page splits
- E820-driven bitmap physical memory manager + chunked free-list heap
- `mmap` / `munmap` / `mprotect` with a dedicated virtual arena
- preemptive round-robin multitasking (PIT @ 500 Hz), ring 0 and ring 3 tasks,
  TSS, per-task descriptor tables
- `int 0x80` syscall layer with Linux-style argument registers
- VFS with a **read/write ext2** driver over AHCI SATA, devfs, pipes
- ELF64 loader (`ET_EXEC` and PIE with `R_X86_64_RELATIVE`)
- a shell with pipelines, redirection, built-in commands and `ete`, a small
  text editor
- VGA text console, PS/2 keyboard (Ctrl+C kills the foreground task, Ctrl+D = EOF)

Boots on QEMU and on real hardware, from a floppy or a USB stick.

```
W3lC0M3 T0 EOS
[ / ]> echo hello world > note.txt
[ / ]> cat note.txt
hello world
[ / ]> cat note.txt | cat > copy.txt
[ / ]> calc 7 * 6
42
[ / ]> ./hello.elf
hello from ELF
[ / ]>
```

---

## Contents

- Quick start
- Toolchain
- Building
- Running under QEMU
- Debugging with GDB
- Real hardware
- How it boots
- Memory map
- Multitasking
- Storage stack
- Repository layout
- Shell
- Userspace programs (ELF)
- Syscall ABI
- Troubleshooting
- Contributing

---

## Quick start

```bash
git clone https://github.com/zen4xx/EOS.git
cd EOS
make            # -> eos.img (bootable 1.44 MB floppy image)
make run        # QEMU: floppy + a 32 MiB ext2 disk on AHCI (created on first run)
```

The kernel expects an AHCI disk with a mountable ext2 filesystem — `make run`
attaches one automatically. Without it the kernel prints an error and halts.

---

## Toolchain

You need **nasm**, **make**, **qemu-system-x86_64**, **mkfs.ext2** (e2fsprogs)
and an **x86_64-elf** cross compiler. The cross compiler is mandatory: the
kernel is 64-bit freestanding code, and a host `gcc` targets your Linux ABI,
defaults to PIE, and will happily link things a kernel cannot use. (The old
`-m32` host-gcc trick died with the 32-bit kernel.)

### Arch

```bash
sudo pacman -S nasm make qemu-system-x86_64 e2fsprogs
yay -S x86_64-elf-gcc x86_64-elf-binutils x86_64-elf-gdb   # AUR
```

### macOS

```bash
brew install nasm qemu x86_64-elf-gcc x86_64-elf-binutils x86_64-elf-gdb \
             coreutils e2fsprogs
# GNU stat/truncate and mkfs.ext2 are keg-only; put them on PATH:
export PATH="$(brew --prefix)/opt/coreutils/libexec/gnubin:$(brew --prefix)/opt/e2fsprogs/sbin:$PATH"
```

The Makefile uses GNU `stat -c%s` and `truncate`, hence coreutils.

### Debian / Ubuntu

No packaged cross compiler, so build one. Takes 15–30 minutes, once.

```bash
sudo apt install build-essential bison flex libgmp-dev libmpc-dev libmpfr-dev \
                 texinfo nasm make qemu-system-x86_64 e2fsprogs wget

export PREFIX="$HOME/opt/cross"
export TARGET=x86_64-elf
export PATH="$PREFIX/bin:$PATH"

mkdir -p ~/src && cd ~/src
wget https://ftp.gnu.org/gnu/binutils/binutils-2.43.tar.gz
wget https://ftp.gnu.org/gnu/gcc/gcc-14.2.0/gcc-14.2.0.tar.gz
tar xf binutils-2.43.tar.gz && tar xf gcc-14.2.0.tar.gz

mkdir build-binutils && cd build-binutils
../binutils-2.43/configure --target=$TARGET --prefix="$PREFIX" \
    --with-sysroot --disable-nls --disable-werror
make -j$(nproc) && make install && cd ..

cd gcc-14.2.0 && ./contrib/download_prerequisites && cd ..
mkdir build-gcc && cd build-gcc
../gcc-14.2.0/configure --target=$TARGET --prefix="$PREFIX" \
    --disable-nls --enable-languages=c --without-headers
make -j$(nproc) all-gcc all-target-libgcc
make install-gcc install-target-libgcc
```

Add `export PATH="$HOME/opt/cross/bin:$PATH"` to your shell rc file.

---

## Building

```bash
make            # eos.img — a 1474560-byte floppy image, dd-able as-is
make clean
```

Override the toolchain if yours isn't on `PATH` as `x86_64-elf-*`:

```bash
make CC=x86_64-elf-gcc LD=x86_64-elf-ld OBJCOPY=x86_64-elf-objcopy
```

The build measures `kernel.bin` and passes the real sector count into stage 2,
so the loader never reads fewer sectors than the kernel needs. It also fails
if `kernel.bin` grows past **250 sectors (~125 KiB)** — that's the ceiling for
the real-mode staging phase at `0x20000` (see `KERNEL_TMP_OFF` in
`boot/stage2.asm`).

### The ext2 disk

`make run` / `make debug` depend on `ext2_disk.img` and create it if missing:

```bash
dd if=/dev/zero of=ext2_disk.img bs=1M count=32
mkfs.ext2 -F -b 4096 -O ^64bit,^metadata_csum,^flex_bg ext2_disk.img
```

Those `-O` flags matter: the driver rejects filesystems with `64bit`,
`metadata_csum`, `flex_bg` or a journal. If you recreate the image by hand,
use the same flags.

**`make clean` deletes `ext2_disk.img`** — everything you stored inside EOS
goes with it. Back it up if you care about its contents.

---

## Running under QEMU

```bash
make run
```

boots `eos.img` as a floppy and attaches `ext2_disk.img` through an AHCI
controller — exactly what the kernel needs to mount `/` and start the shell.
The equivalent raw command:

```bash
qemu-system-x86_64 \
    -drive file=eos.img,format=raw,if=floppy \
    -drive file=ext2_disk.img,format=raw,if=none,id=ext2disk \
    -device ahci,id=ahci \
    -device ide-hd,drive=ext2disk,bus=ahci.0 \
    -boot a
```

The bootloader itself doesn't care about the boot medium — each one exercises
a different read path in stage 2:

| Boot medium | QEMU drive | `DL` | Read path |
|---|---|---|---|
| floppy (what a USB floppy adapter looks like) | `if=floppy -boot a` | `0x00` | CHS, 18 spt / 2 heads |
| hard disk (what a USB stick usually looks like) | `if=ide,index=0 -boot c` | `0x80` | LBA via `INT 13h AH=42h` |

Whichever medium you boot from, keep the AHCI + ext2 part of the command —
without it the kernel halts before the shell.

Useful extras:

```bash
-d guest_errors,int   # log interrupts and guest faults
-no-reboot            # halt instead of rebooting on triple fault
-no-shutdown          # keep the window after a shutdown
-display none         # headless; drive it over -monitor stdio
```

Ctrl-Alt-G releases the mouse, Ctrl-Alt-2 gets you the QEMU monitor.

---

## Debugging with GDB

```bash
make debug                    # uses `gdb` by default
make debug GDB=x86_64-elf-gdb # or your cross gdb
```

Starts QEMU stopped at the reset vector with a gdbstub on `:1234` and attaches
GDB with `kernel.elf` loaded, so you get real symbols (the kernel is linked at
`0x100000`).

```gdb
(gdb) b kernel_main
(gdb) c
(gdb) info registers
(gdb) x/16xb 0xb8000
```

To step through the bootloader instead, stay in 16-bit mode:

```gdb
(gdb) set architecture i8086
(gdb) b *0x7c00
(gdb) c
(gdb) x/20i $cs*16+$eip
```

`kernel.elf` is regenerated by every build, so re-run `symbol-file kernel.elf`
if you rebuilt while GDB was attached.

---

## Real hardware

`eos.img` boots as-is from either media type. Stage 1 carries both a BPB (for
USB-FDD emulation) and an MBR partition table (for USB-HDD emulation), and
stage 2 probes the geometry rather than assuming it, so one image covers both.

**The kernel now needs storage.** After the loader hands over, the kernel
initialises AHCI and mounts ext2 from the first SATA disk it finds. On a
machine without an AHCI controller (or without a disk formatted the way the
driver expects), you'll get `failed to init ahci…` or `failed to mount ext2…`
and a halt. The boot path itself still works from floppy/USB; prepare a SATA
disk with a compatible ext2 (see the mkfs flags above) to reach the shell.

### Writing it

**Floppy, or a real floppy in a USB adapter:**

```bash
lsblk                                  # find the device
sudo dd if=eos.img of=/dev/sdX bs=512 conv=fsync status=progress
sudo eject /dev/sdX
```

**USB flash drive:**

```bash
lsblk
sudo dd if=eos.img of=/dev/sdX bs=1M conv=fsync status=progress
sudo sync
```

Write to the **device** (`/dev/sdX`), never a partition (`/dev/sdX1`). Run
`lsblk` and read it before you press enter — `dd` onto the wrong device takes
your system disk with it. On Windows, use Rufus in DD-image mode.

Only the first 1.44 MB is written. Whatever else was on the stick stays there
and is ignored.

### BIOS settings

Legacy boot has to be alive, which on a modern board means:

- **Secure Boot: Disabled** — CSM won't enable otherwise
- **Fast Boot: Disabled**
- **CSM / Launch CSM: Enabled**
- **Boot Device Control: Legacy only** (or UEFI *and* Legacy)
- **Storage OpROM policy: Legacy only**
- **Legacy USB Support / XHCI Hand-off: Enabled** — this is what provides
  `INT 13h` for USB media and 8042 emulation for a USB keyboard
- **SATA mode: AHCI** — the disk driver speaks AHCI, not legacy IDE

In the boot menu, prefer a `USB-FDD` or plain-device entry over `USB-ZIP`. ZIP
emulation expects the boot code in partition 4 at a fixed offset and won't work
here. Some firmware also only lists USB devices plugged in at power-on, not
ones added during a warm reboot.

Two hardware caveats worth knowing:

- **A GPU with no legacy VBIOS gives a black screen under CSM.** NVIDIA has
  shipped UEFI-only VBIOSes for several generations. If your CPU has no
  integrated graphics there's no fallback, and an older PCIe card with a legacy
  VBIOS is the fix.
- **Some 600-series and newer boards ship with CSM removed entirely.** If
  there's no CSM option in your firmware, legacy boot is impossible and the
  only route is a UEFI stub loader instead of a boot sector.

### What you should see

The loader is deliberately chatty, so a failure tells you where it stopped:

```
EOS s1                          <- stage 1 ran, segments are sane
EOS s2: loading kernel ....     <- one dot per successful read
e820: 06                        <- E820 entries found (hex)
entering long mode
W3lC0M3 T0 EOS                  <- kernel is alive, ext2 mounted
[ / ]>
```

---

## How it boots

```
BIOS ──► stage 1  (LBA 0, 512 B, loaded to 0x7C00)
         · zero DS/ES/SS, set SP, far jump to normalise CS:IP
         · sanity check the BIOS drive number in DL
         · load stage 2 from C0/H0/S2..5, with retries
              │
              ▼
         stage 2  (LBA 1..4, 2 KiB, at 0x7E00)
         · INT 10h AX=0003h — force 80x25 text, known console state
         · INT 13h AH=41h  — are LBA reads available?
         · INT 13h AH=08h  — real drive geometry (floppy/HDD fallbacks)
         · load kernel.bin from LBA 5 to 0x20000: LBA or track-by-track
           CHS, 5 retries with a controller reset, never crossing a track
           or a 64K DMA boundary, advancing ES between chunks
         · E820 memory map → 0x8800 (E801 / INT 15h AH=88h fallbacks)
         · enable A20 (BIOS 15h/2401 → port 0x92 → 8042, all with timeouts)
         · load GDT, set CR0.PE, far jump to 32-bit protected mode
              │
              ▼
         pm32_entry
         · copy kernel 0x20000 → 0x100000 (its link address)
         · build PML4/PDPT/PD0..3 at 0x80000:
           identity-map the first 4 GiB with 2 MiB pages
         · CR4.PAE → CR3 → EFER.LME → CR0.PG
         · far jump to the 64-bit code segment
              │
              ▼
         long_entry → kernel_entry  (0x100000)
         · set up the stack at 0x90000
         · zero .bss — real firmware does not hand you zeroed RAM
         · call kernel_main()
              │
              ▼
         kernel_main
         · gdt_init() + tss_init() — kernel GDT with ring-3 descriptors, TSS
         · isr_install() / irq_install() — PIC remap, PIT @ 500 Hz, keyboard
         · E820 → pmm_init() + usable regions + reservations
         · paging_init() (adopts the boot PML4, enables NX)
           + paging_identity_extend() past 4 GiB if RAM is bigger
         · init_allocator() — heap comes up on demand
         · ahci_init() → vfs_init() → mount ext2 at / → devfs at /dev
         · spawn the idle task and the shell, start_first_task()
```

Image layout:

```
LBA 0        stage1.bin   512 B    boot sector, BPB + MBR partition table
LBA 1..4     stage2.bin   2 KiB    loader
LBA 5..      kernel.bin            staged at 0x20000, copied to 0x100000
             padding               up to 1474560 bytes
```

---

## Memory map

Physical / low memory (all identity-mapped):

| Range | Contents |
|---|---|
| `0x00000500`–`0x00007C00` | free; real-mode stack grows down from `0x7C00` |
| `0x00007C00`–`0x00007E00` | stage 1 |
| `0x00007E00`–`0x00008600` | stage 2 |
| `0x00008800` | E820 map: `"E820"` sig, count, 24-byte entries (`kernel/e820.h`) |
| `0x00020000` | kernel staging buffer (real-mode load phase only) |
| `0x00080000`–`0x00086000` | boot page tables: PML4, PDPT, PD0..PD3 |
| `0x00090000` | boot stack top (grows down); initial `TSS.rsp0` |
| `0x000B8000` | VGA text framebuffer, 80×25×2 bytes |
| `0x00100000`–`_kernel_end` | kernel `.text` / `.rodata` / `.data` / `.bss` |
| `0x00800000`+ | PMM pool — every usable E820 region, bitmap-managed 4 KiB pages |

Virtual regions on top of the identity map:

| Range | Contents |
|---|---|
| `0x40000000`–`0x80000000` | kernel heap (1–2 GiB VA), grows in 256 KiB chunks, user-accessible |
| `0x200000000000` + 4 GiB | mmap arena (32 TiB base), up to 64 areas |
| program link address (e.g. `0x8000000000`) | `ET_EXEC` images; PIE images land in the mmap arena |

Notes:

- The boot identity map is **supervisor-only**: ring-3 tasks can't touch the
  kernel image, page tables or the PMM pool. User pages (heap, mmap areas,
  program images) carry `PAGE_USER`; anything without `PROT_EXEC` gets NX.
- `paging_map_page()` splits 2 MiB identity pages into 4 KiB on demand, so
  remapping one page never loses the surrounding mapping.
- The heap is a chunked free-list allocator with magic values, double-free
  detection and chunk release when the last block is freed.
- `mmap`: `MAP_PRIVATE`/`MAP_SHARED` + anonymous or file-backed (read-only
  snapshot — shared *writable* mappings are rejected until writeback exists).
  `MAP_FIXED`/hints are honoured but refused over the low 1 MiB, the PMM pool
  and the heap. `PROT_NONE` reserves address space without backing pages.
  `munmap` splits areas, `mprotect` rewrites permissions in place.
- All tasks share **one address space** (a single PML4). Isolation is
  ring 3 + per-page U/S/NX bits, not separate page tables — per-process
  address spaces are future work.

---

## Multitasking

- Up to **16 tasks**, round-robin. The PIT fires at 500 Hz; every tick raises
  `int 0x30`, `schedule_handler()` picks the next ready task and switches
  kernel stacks. `yield()` is the same interrupt, callable from ring 3.
- Tasks start through a synthetic `iretq` frame — ring 0 or ring 3
  (`USER_CS`/`USER_SS`) with a separate user stack. `TSS.rsp0` is retargeted
  to the current task's kernel stack on every switch.
- Each task gets its own descriptor table (16 fds): `0 = /dev/kbd`,
  `1 = 2 = /dev/console`, unless the shell wired pipes or redirected files in.
- Returning from the entry point exits cleanly (`task_start` issues
  `SYS_EXIT`). The idle task reaps dead tasks: stacks, fd tables, argv copies
  and the program's ELF mapping are all released.
- A CPU exception in ring 3 prints registers (RIP/CS/RSP/CR2) and **kills only
  that task** — the kernel and the shell survive. Fatal exceptions in ring 0
  halt the machine.
- **Ctrl+C** kills the foreground task, **Ctrl+D** delivers EOF on stdin.

---

## Storage stack

```
PCI scan → AHCI (READ/WRITE DMA EXT, FLUSH CACHE)   drivers/pci.c, ahci.c
   → block cache (bread/brelse/bdirty/bsync)        fs/buf.c
   → ext2 driver                                    fs/ext2.c
   → VFS: mounts, path walking, cwd                 fs/vfs.c
   → per-task fd tables                             fs/fd.c
```

- **ext2**, mounted read/write at `/`: 1/2/4 KiB blocks, single/double/triple
  indirect blocks, block+inode bitmap allocation with group hints, file
  create, mkdir, truncate, readdir, stat. `ext2_sync()` writes back the
  superblock and dirty buffers, then issues ATA FLUSH CACHE.
- The mount refuses feature flags it can't handle: any `incompat` beyond
  `filetype` (so no `64bit`, no `flex_bg`), journals, and most `ro_compat`
  beyond `sparse_super`/`large_file`. The Makefile's mkfs flags match this.
- **devfs** at `/dev`: `null`, `zero`, `console` (VGA output), `kbd`
  (blocking, echoed keyboard input), `sda` (raw sector-level disk access).
- **Pipes** (`fs/pipe.c`): 4 KiB ring buffer, blocking reads/writes via
  `yield()`, EOF when the last writer closes, EPIPE when the last reader does.

---

## Repository layout

```
boot/
  stage1.asm        boot sector: segments, BPB, MBR table, loads stage 2
  stage2.asm        geometry probe, kernel load, E820, A20, PM → long mode
  kernel_entry.asm  64-bit entry: stack, .bss zeroing, calls kernel_main
  link.ld           kernel at 0x100000; __bss_start / __bss_end / _kernel_end
cpu/
  gdt.c gdt_flush.asm  kernel GDT (ring 0 + ring 3) and TSS
  idt.c isr.c       IDT, PIC remap, exception reporting, handler dispatch
  interrupts.asm    ISR/IRQ stubs, int 0x80 and int 0x30 entry
  timer.c           PIT on IRQ0 @ 500 Hz, drives preemption
kernel/
  kernel.c          kernel_main: init order and boot-time wiring
  progs.c           shell: tokenizer, pipelines, builtins, ELF execution
  pmm.c             bitmap physical page allocator (E820-driven)
  paging.c          4-level paging, 2 MiB splits, NX, identity extension
  alloc.c           chunked free-list heap at 0x40000000
  mmap.c            sys_mmap / sys_munmap / sys_mprotect
  e820.h            layout of the map stage 2 leaves at 0x8800
  irqflags.h        irq_save / irq_restore
drivers/
  screen.c          VGA text console, cursor, scrolling
  keyboard.c        PS/2 scancode set 1, shift/ctrl, Ctrl+C / Ctrl+D
  ports.c           in/out wrappers
  pci.c             PCI config-space enumeration
  ahci.c            AHCI SATA: sector read/write, cache flush
fs/
  vfs.c             path resolution, mounts, cwd
  ext2.c            ext2 driver (read/write/create/mkdir/truncate/sync)
  devfs.c           /dev: null zero console kbd sda
  fd.c              per-task file descriptor tables
  pipe.c            pipes behind shell pipelines
  buf.c             block cache
  stat.c            stat/fstat helpers
elf/
  elf.c             ELF64 loader: validation, PT_LOAD mapping, PIE relocs
multitasking/
  mt.c              scheduler, task lifecycle, fd tables, reaping
  mt_asm.asm        context switch, iretq task start, exit trampoline
syscall/
  syscall.c         int 0x80 dispatch
libc/
  string stdlib stdio memory vect error power
  mman.h stat.h     user-side mmap/stat definitions
kernel_progs/
  ete.c             ete — the EOS text editor
user/
  hello.c           example ring-3 ELF program
roadmap             what's next
```

---

## Shell

The prompt shows the current directory: `[ / ]> `. Every pipeline stage runs
as its own ring-3 task; the shell waits for all of them.

| Command | Effect |
|---|---|
| `help` | list commands and operators |
| `clear` | clear the screen |
| `echo <words...>` | print the arguments |
| `calc <a> <op> <b>` | integer `+ - * /` |
| `meminfo` | total allocated heap bytes |
| `ls [path]` | list a directory (dirs get a trailing `/`) |
| `cat [files...]` | print files, or stdin when no args |
| `cd <dir>` | change directory |
| `mkdir <dir>` | create a directory |
| `ete <file>` | edit a file (see below) |
| `test` | ring-3 smoke test: dumps argv, reads a line from stdin |
| `./prog` | load and run an ELF64 program relative to cwd |
| `reboot` | reset via the 8042 |
| `shutdown` | ACPI poweroff, then halt |

Operators: `|` (up to 8 stages), `<` input redirection, `>` output (truncate),
`>>` output (append). Double quotes group arguments with spaces.

```
[ / ]> mkdir docs
[ / ]> echo "hello world" > docs/note.txt
[ / ]> cat < docs/note.txt | cat >> copy.txt
[ / ]> ./hello.elf
```

**ete** is a minimal full-screen editor: it opens (or creates) the file,
echoes what you type at the end, Backspace deletes the last character, and
**Ctrl+D saves and exits**. Ctrl+D without any edits exits without writing.

---

## Userspace programs (ELF)

Programs are freestanding ELF64 binaries — there is no dynamic linker. The
loader accepts `ET_EXEC` and PIE (`ET_DYN`) x86-64 LSB executables, maps
`PT_LOAD` segments with their `PF_R/W/X` permissions (NX otherwise), and for
PIE applies `R_X86_64_RELATIVE` relocations. Anything else fails with a
printed error code and reason.

`user/hello.c` is the canonical example:

```bash
x86_64-elf-gcc -nostdlib -ffreestanding -m64 -fno-stack-protector -mno-red-zone \
    -mcmodel=large -fno-pie -fno-pic -c user/hello.c -o hello.o
x86_64-elf-ld -e main -Ttext-segment=0x8000000000 -z max-page-size=0x1000 \
    -o hello.elf hello.o
```

Put it on the ext2 disk (while QEMU is **not** running) — no root needed:

```bash
debugfs -w -R "write hello.elf hello.elf" ext2_disk.img
```

Then in EOS: `./hello.elf`.

The entry point is `main(int argc, char **argv)`; returning from it exits the
task. Raw syscalls look like this (see `user/hello.c`):

```c
static long sc3(long n, long a, long b, long c) {
    long r;
    __asm__ volatile("int $0x80" : "=a"(r)
        : "a"(n), "D"(a), "S"(b), "d"(c) : "memory");
    return r;
}
```

The kernel's own `libc/` is syscall-backed (`open/read/write/malloc/mmap/...`
all go through `int 0x80`), so you can compile the relevant `libc/*.c` into
your program instead of writing inline asm.

---

## Syscall ABI

`int 0x80` (DPL 3). Number in `RAX`, arguments in `RDI RSI RDX RCX R8 R9`,
return value in `RAX`. Note the **4th argument is RCX**, not R10 as with
Linux's `syscall` instruction. Unhandled numbers return `(u64)-1`.
Numbers are defined in `syscall/syscall.h`.

| `RAX` | Name | Arguments | Returns |
|---|---|---|---|
| 3 | `EXIT` | — | does not return |
| 4 | `OPEN` | `RDI` = path, `RSI` = flags | fd, or < 0 |
| 5 | `CLOSE` | `RDI` = fd | 0, or < 0 |
| 6 | `READ` | `RDI` = fd, `RSI` = buf, `RDX` = len | bytes read, or < 0 |
| 7 | `WRITE` | `RDI` = fd, `RSI` = buf, `RDX` = len | bytes written, or < 0 |
| 8 | `MKDIR` | `RDI` = path | 0, or < 0 |
| 9 | `READDIR` | `RDI` = path, `RSI` = index, `RDX` = dirent* | 0, or < 0 |
| 10 | `MALLOC` | `RDI` = size | pointer, or NULL |
| 12 | `FREE` | `RDI` = ptr | 0 |
| 13 | `MALLOC_STATS` | — | bytes allocated |
| 14 | `GET_CWD` | `RDI` = buf, `RSI` = size | 0, or < 0 |
| 15 | `CHANGE_CWD` | `RDI` = path | 0, or < 0 |
| 16 | `MMAP` | `RDI` = addr, `RSI` = len, `RDX` = prot, `RCX` = flags, `R8` = fd, `R9` = off | pointer, or `MAP_FAILED` |
| 17 | `MUNMAP` | `RDI` = addr, `RSI` = len | 0, or -1 |
| 18 | `FSTAT` | `RDI` = fd, `RSI` = struct stat* | 0, or < 0 |
| 19 | `STAT` | `RDI` = path, `RSI` = struct stat* | 0, or < 0 |
| 20 | `MPROTECT` | `RDI` = addr, `RSI` = len, `RDX` = prot | 0, or -1 |
| 31 | `CLEAR` | — | 0 |
| 100 | `POWER_OFF` | — | does not return |
| 101 | `REBOOT` | — | does not return |

`int 0x30` is also DPL 3: a voluntary yield to the scheduler.

Flags (values match Linux):

```
open:      O_RDONLY 0  O_WRONLY 1  O_RDWR 2
           O_CREAT 0x100  O_TRUNC 0x200  O_APPEND 0x400
           O_EXCL 0x800   O_DIRECTORY 0x1000
mmap prot: PROT_NONE 0  PROT_READ 1  PROT_WRITE 2  PROT_EXEC 4
mmap flags: MAP_SHARED 0x01  MAP_PRIVATE 0x02  MAP_FIXED 0x10  MAP_ANONYMOUS 0x20
MAP_FAILED = (void*)-1
```

The old 32-bit ABI (`EAX`/`EBX ECX EDX ESI EDI EBP`, `PRINT_STRING`,
`GETCHAR`, `REALLOC`) is gone — `print()`/`getchar()` are now libc wrappers
over `write(1, …)` / `read(0, …)`.

---

## Troubleshooting

| Symptom | Cause |
|---|---|
| Nothing on screen at all | Firmware never executed the sector. CSM/legacy boot problem, or a GPU with no legacy VBIOS. |
| `EOS s1` then `S1: disk error` | The BIOS can't read LBA 1–4. Wrong emulation type, or bad media. |
| Dots stop, `S2: disk read failed` | Media or geometry. Try another floppy/stick first. |
| `S2: A20 could not be enabled` | Rare. Open an issue with the board model. |
| Reaches `entering long mode`, then nothing | The loader did its job; the bug is in the kernel. |
| `failed to init ahci with err code: N` | No AHCI controller/disk found. In QEMU use `make run`; on hardware check SATA mode is AHCI. |
| `failed to mount ext2 with err code: N` | Missing or incompatible filesystem: -2 = no ext2 magic, -3 = bad block size, -4/-5/-6 = unsupported features (64bit, metadata_csum, flex_bg, journal…). Recreate the image with the Makefile's mkfs flags. Remember `make clean` deletes it. |
| `Exception: Page Fault … Killing the current program with PID: N` | A ring-3 program crashed; the kernel killed it and lives on. RIP/CR2 are printed for debugging. |
| `failed to run "…" with code: -10 (unsupported relocation)` | PIE with relocations other than `R_X86_64_RELATIVE`. Build with the documented flags (static, freestanding). |
| Boots in QEMU, hangs on hardware | Almost always something relying on QEMU's zeroed RAM, a missing retry, or a multi-track `INT 13h` read. |
| Keyboard dead on hardware, fine in QEMU | 8042 output buffer not drained, or Legacy USB Support disabled in the BIOS. |
| `make` fails with `_GLOBAL_OFFSET_TABLE_` undefined | You're building with a host `gcc` that defaults to PIE. Use the cross compiler. |

---

## Contributing

1. Branch off `main`: `git checkout -b fix/thing`
2. If you touched the boot path, test on real hardware too. QEMU will not catch
   geometry, retry or uninitialised-memory bugs
3. Keep commits focused. Bootloader changes and driver changes are easier to
   review and revert separately
4. Build artefacts are gitignored — don't commit `eos.img`, `kernel.elf` or
   `ext2_disk.img`

Roadmap lives in `roadmap` — IPC, a VESA/VBE framebuffer console and USB are
the big open items.