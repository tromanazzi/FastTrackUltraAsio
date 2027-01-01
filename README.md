# Fast Track Ultra open ASIO driver for Windows 11

Unofficial ASIO driver for the M-Audio Fast Track Ultra (USB 0763:2080) on 64-bit Windows 11.
Not affiliated with or endorsed by M-Audio or Steinberg.

## Why this driver exists
I bought this sound card many years ago, in 2010, and it was a very satisfying piece of gear.
With the latest Windows 10 and Windows 11, however, it was no longer possible to install its driver:
M-Audio (and Avid, which briefly managed the product line) officially discontinued driver development
before Windows 10 was released.
Some daring people tried the Windows 8.1 drivers, but that was neither a stable nor a clean solution,
so I was forced to leave the device in a drawer, gathering dust.

Finally, during my end-of-year holidays, I wrote this ASIO driver to give the interface a new life.
Its specifications are still good today and it has plenty of inputs and outputs. It is also a way to
keep perfectly valid hardware usable, even after the manufacturer has abandoned it.

## Status
Experimental. Tested by the author with Reaper: playback and recording, MIDI in and out.
The Ultra 8R is not supported. MIDI needs Windows 11 with Windows MIDI Services (25H2 or later).

## Why libusbK and Zadig
The driver runs entirely in user mode and relies on libusbK, an existing USB driver. Zadig is only
the tool that installs it. The alternatives were:

- **A custom kernel driver.** Publicly distributing one requires Microsoft's certification and signing
  process, which is impractical for a free hobby project.
- **Microsoft's built-in USB audio driver.** The audio interfaces of this card are vendor-specific,
  so it was not a suitable option.
- **WinUSB.** It does not let the program choose the size of each outgoing isochronous packet.
  The playback endpoint accepts up to 312 bytes per microframe, while 48 kHz needs exactly 144.
- **libusbK.** It allows per-packet sizes, and loaded on the test PC without any kernel code of our own.

The trade-off: while libusbK is installed, only this ASIO driver can use the card for audio.

## Install
1. Install libusbK, download Zadig
2. Connect and switch on the card.
3. Use [Zadig](https://zadig.akeo.ie/): *Options > List All Devices*, select Fast Track Ultra (Interface 0), install **libusbK**.
4. Run the installer
5. In your DAW choose ASIO, then **FTU Open ASIO**.

While libusbK is installed the card is not a normal Windows sound card.
To revert: Device Manager > Uninstall device, delete the driver, reconnect.

## Build
Needs Visual Studio with C++, CMake, the libusbK development kit, the Steinberg ASIO SDK and
C++/WinRT headers generated from the `Windows.Devices.Midi2` NuGet package (copy into `midi_headers/`).

    cmake -B build -DLIBUSBK_DIR=... -DASIOSDK_DIR=...
    cmake --build build --config Release

The Inno Setup configuration file `installer.iss` can use `wdi-simple.exe` to automatically register the driver instead of doing this manually with Zadig, but this means creating an executable for `wdi-simple.exe`, which is not available on site (see more details later).

## Credits and licence
GPL-3.0. Device protocol details were learned from the Linux `snd-usb-audio` driver; no Linux code is included.
MIDI port setup follows Microsoft's Windows MIDI Services samples.
ASIO is a trademark of Steinberg Media Technologies GmbH.

## References
- Check here for [libusbK](https://github.com/mcuee/libusbk) USB driver
- Check here for [Zadig](https://zadig.akeo.ie/) generic USB drivers install
- Check here for [Windows MIDI Services](https://github.com/microsoft/MIDI) code, nuget and releases.
- Check here for [wdi-simple.exe](https://github.com/pbatard/libwdi.git) to install the USB driver from the command line (the libwdi project says the library has to be cloned, configured and recompiled for your needs).
- Check here for [Steinberg ASIO SDK](https://www.steinberg.net/developers/prorietary-sdk/)

### Linux Driver References (ALSA `snd-usb-audio`)
Support for the **M-Audio Fast Track Ultra** (USB VID:PID `0763:2080`) and **Fast Track Ultra 8R** (`0763:2081`) is natively built into the Linux kernel via the `snd-usb-audio` module:

* **[`sound/usb/quirks-table.h` (Linux Kernel on GitHub)](https://github.com/torvalds/linux/blob/master/sound)**: defines the vendor-specific descriptor (`0x0763:0x2080`) specifying supported audio formats (`S24_3LE`), channel count (8 in / 8 out), USB endpoints, and sample rates.
* **[`sound/usb/quirks.c` (Linux Kernel on GitHub)](https://github.com/torvalds/linux/blob/master/sound))**: configures device-specific hardware flags (such as `QUIRK_FLAG_GENERIC_IMPLICIT_FB`) for clock synchronization and USB stream implicit feedback.
* **[`sound/usb/card.c` (Linux Kernel on GitHub)](https://github.com/torvalds/linux/blob/master/sound))**: main entry point of the `snd-usb-audio` driver responsible for device probing, ALSA sound card allocation, and PCM/MIDI substream initialization.
