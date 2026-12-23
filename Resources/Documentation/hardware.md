# Needed Hardware

- a computer running a recent version of macOS or [select linux](https://github.com/amiaopensource/vrecord/blob/main/Resources/Documentation/linux_installation.md) distributions
- a Blackmagic capture device:

  - [UltraStudio](https://www.blackmagicdesign.com/products/ultrastudiothunderbolt)
  - [DeckLink](https://www.blackmagicdesign.com/products/decklink), except for the DeckLink 4K Extreme card (see https://github.com/amiaopensource/vrecord/issues/209#issuecomment-360862657)
  - [Intensity Pro 4K](https://www.blackmagicdesign.com/products/intensitypro4k)
  - [Teranex](https://www.blackmagicdesign.com/products/teranex)
  
  Please note that Blackmagic Mini Converters are not recommended, as they clip the video signal at broadcast levels.

- or, with the Qt6 version of Vrecord, an AJA capture card (Input Mode **AJA**, the AJA tab): Kona, Io, Corvid, T-TAP Pro and the other cards AJA's NTV2 SDK drives. Vrecord captures SD and HD standards from them (UHD / 4K not yet), from SDI, HDMI or analog inputs, with their embedded, AES or analog audio and the input's timecode. Vrecord brings the capture part with it (`vrecord-aja`, built on AJA's open-source SDK); the card needs AJA's driver, installed once:

  - **Windows** and **macOS**: AJA's software installer for the card, from [aja.com](https://www.aja.com/) (Support, then the card's page). It installs the driver.
  - **Linux**: the `ajantv2` kernel module, built from AJA's open-source [libajantv2](https://github.com/aja-video/libajantv2) with the kernel headers installed (`linux-headers-$(uname -r)` on Debian / Ubuntu / Mint, `kernel-devel` on Fedora / RHEL): `cd libajantv2/driver/linux`, then `make`, then `sudo make dkms-install`. DKMS rebuilds the module after each kernel update. With Secure Boot on, the module must be signed with a key enrolled in the firmware (MOK), or the kernel refuses to load it. `lsmod | grep ajantv2` and `ls /dev/ajantv2*` show that the driver is loaded.

  The AJA tab lists the cards the driver shows. The Config tab's component list says whether `vrecord-aja` is there and which cards it sees.

- the necessary [cables](https://amiaopensource.github.io/cable-bible/) for connecting the video desk to the card and to the computer
