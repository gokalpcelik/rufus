# rufus-cli: command-line Linux port of Rufus

Creates bootable USB drives from ISO and disk images. This is a first, partial
port: the code here reuses the boot record, ISO/UDF and syslinux sources from
`../src`, and replaces the Windows-specific parts.

## Build

    make

Needs GCC and glibc headers, plus the GTK 4 development files for the GUI
(`rufus-gui` is skipped without them). At run time it uses `sfdisk`, `mkfs.vfat`,
`mkfs.ntfs`, `mkfs.exfat`, `mke2fs` and `ntfs-3g` (as needed), plus `mtools`
for `--image` and for images that keep their EFI files in a FAT image.
Boot files are read from `../res`; build with `make RESDIR=/path` to change that.

## Use

    ./rufus-cli list
    sudo ./rufus-cli create /dev/sdX some.iso    # extract an ISO to the drive
    sudo ./rufus-cli write  /dev/sdX disk.img    # copy a disk image or isohybrid as is
    sudo ./rufus-cli format /dev/sdX --fs exfat
    sudo ./rufus-cli freedos /dev/sdX            # FreeDOS boot drive

FreeDOS drives are MBR and FAT32, boot with BIOS (or CSM) only, and are set up
for a US keyboard.

**Everything on the target disk is destroyed.** The disk holding the running
system or swap is always refused; non-USB disks need `--force-non-usb`, mounted
partitions need `--unmount`, and you are asked to type the device name.

To try it without a drive, use a file: `truncate -s 8G usb.img`, then
`./rufus-cli create usb.img some.iso --image` (FAT32 only for `create`).

## GUI

    ./rufus-gui

Run it as your normal user. It only lists USB drives, asks before erasing, and
starts the `rufus-cli` that sits next to it through `pkexec`, which asks for an
administrator password. Partitions on the chosen drive are unmounted for you.
Cancelling leaves the drive unusable until it is written again.

## Limitations

- BIOS boot from extracted files works for syslinux and Windows (BOOTMGR)
  images. GRUB-only images boot with UEFI only; use `write` for hybrid ISOs.
- The bundled syslinux is 4.x/6.04. Unlike Rufus, no other version is downloaded.
- NTFS syslinux, 4K sector drives, symbolic links (except `/firmware`),
  persistence, compressed images, bad block checks, downloads, Windows
  customization, Windows To Go and FFU/VHD are not implemented. The GUI is in
  English only.
