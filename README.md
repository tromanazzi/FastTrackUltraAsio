# Fast Track Ultra open ASIO driver for Windows 11

Unofficial ASIO driver for the M-Audio Fast Track Ultra (USB 0763:2080) on 64-bit Windows 11.
Not affiliated with or endorsed by M-Audio or Steinberg.

## Why this driver exists
I bought this sound card many years ago, in 2010, and it was a very satisfying piece of gear.
With the latest Windows 10 and Windows 11, however, it was no longer possible to install its driver.
Some daring people tried the Windows 8.1 drivers, but that was neither a stable nor a clean solution,
so I was forced to leave the device in a drawer, gathering dust.

Finally, during my end-of-year holidays, I wrote this ASIO driver to give the interface a new life.
Its specifications are still good today and it has plenty of inputs and outputs. It is also a way to
keep perfectly valid hardware usable, even after the manufacturer has abandoned it.

## Status
Experimental. Tested by the author with Reaper: playback and recording, MIDI in and out.
The Ultra 8R is not supported. MIDI needs Windows 11 with Windows MIDI Services (25H2 or later).

## Install
1. Connect and switch on the card.
2. Run the installer. If the release has no USB driver step, use [Zadig](https://zadig.akeo.ie/):
   *Options > List All Devices*, select Fast Track Ultra (Interface 0), install **libusbK**.
3. In your DAW choose ASIO, then **FTU Open ASIO**.

While libusbK is installed the card is not a normal Windows sound card.
To revert: Device Manager > Uninstall device, delete the driver, reconnect.

## Build
Needs Visual Studio with C++, CMake, the libusbK development kit, the Steinberg ASIO SDK and
C++/WinRT headers generated from the `Windows.Devices.Midi2` NuGet package (copy into `midi_headers/`).

    cmake -B build -DLIBUSBK_DIR=... -DASIOSDK_DIR=...
    cmake --build build --config Release

## Credits and licence
GPL-3.0. Device protocol details were learned from the Linux `snd-usb-audio` driver; no Linux code is included.
MIDI port setup follows Microsoft's Windows MIDI Services samples.
ASIO is a trademark of Steinberg Media Technologies GmbH.
