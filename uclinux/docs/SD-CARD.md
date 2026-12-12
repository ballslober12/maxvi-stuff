# SD card status (honest version)

Short version: the phone can probably talk to an SD card electrically, but
nothing in the current system does, and Linux cannot be *booted* from the card
on this phone without writing flash.

## What is known

- The RDA8809 has an SDMMC controller. The vendor SDK exposes its pin mux as
  `pad_SDMMC_CLK`, `pad_SDMMC_CMD`, `pad_SDMMC_DATA_0..3` in
  `include/api_inc/hal_iomux.h`. So the SoC side exists, and a phone with a
  microSD slot has the pads wired.
- The controller's register block is **not** in the SDK or in the recovered
  register map. It has to be located by reading the vendor firmware or by
  probing, the same way the timer and LCD were.
- The boot ROM loads the payload from SPI NOR flash or over USB (`1e04:0900`).
  It does not read an SD card. Booting Linux straight from SD would need a
  bootloader placed in flash, which is a flash write and carries the brick
  risk we have been avoiding.

## Why "more RAM from SD" is not a thing here

This CPU has no MMU. Code executes from physical RAM at a fixed address; the
SD card can only be read and copied into RAM. A larger card gives more **file
storage**, not more executable address space, and it does not change the
8 MiB of PSRAM. Programs still have to fit in the 192 KB userspace window
(84 KB for a `run` overlay).

## What a working SD path would take

1. Find the SDMMC controller base and register layout (reverse engineering).
2. Write a host-controller driver: init, clock, CMD/DATA transfers, block
   reads, timeouts. This is the bulk of the work.
3. Add a block device and partition handling.
4. Mount an ext2 filesystem either as the root (`root=/dev/mmcblk0`) or as
   `/mnt/sd`, keeping the initrd as the fallback root.
5. Keep the PC boot path: the monitor still has to load the kernel over USB
   on every boot, because the ROM will not load it from SD.

Until 1–4 exist, the initrd is the only root filesystem. Preparing a card in
the PC is harmless but does nothing on the phone yet.

## About the card in the PC

A card reader must appear as a block device (`/dev/sdX`, `/dev/mmcblkX`) on the
machine running these tools. At the time of writing no removable block device
was present, so there was nothing to write an image to. Plug the reader in and
check `lsblk` before expecting the card to be touched.
