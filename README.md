# koto

koto is a replacement music player for the **HiBy R1** supporting local music, audiobooks, Spotify,
TIDAL, podcasts and internet radio.

It installs as a normal SD card firmware update. HiBy's own player stays on the R1: koto falls back
to it automatically if something goes wrong, and you can switch back to stock firmware at any time.

> **Status:** 0.9.3 public beta.

[Known issues](KNOWN-ISSUES.md) · [Changelog](CHANGELOG.md) · [Building from source](docs/DEVELOPING.md)

<p align="center">
  <img src="docs/screenshots/home.png" alt="koto Home screen" width="250" />
  <img src="docs/screenshots/now-playing.png" alt="koto Now Playing screen" width="250" />
  <img src="docs/screenshots/0.9.3/lock-screen.png" alt="koto lock screen: the clock in two colours of the album cover" width="250" />
</p>
<p align="center">
  <img src="docs/screenshots/library.png" alt="koto Library" width="250" />
  <img src="docs/screenshots/audiobook.png" alt="koto Audiobook player" width="250" />
  <img src="docs/screenshots/spotify.png" alt="koto Spotify page" width="250" />
</p>

## Before you start

> [!WARNING]
> - **R1 hardware:** koto has only been tested on R1s that shipped with HiBy firmware **1.6 or
>   older**. Support for newer units that shipped with **2.0** has not been tested on real hardware
>   yet.
> - **Back up your SD card** and charge the R1 first. Don't remove the card or power off during
>   install.
> - You install koto at your own risk. It is not made or supported by HiBy.

- Installing koto puts HiBy R1 firmware **2.0** plus koto on the player.
- **Supported files:** FLAC, MP3, AAC (`.m4a`/`.m4b`/`.aac`), ALAC (`.m4a`/`.m4b`), Ogg
  Vorbis, Opus, WAV, AIFF and DSD (`.dsf`/`.dff`), mono/stereo, on a FAT32 or exFAT SD card.
- **Language:** The interface is English-only for now (see [lang/README.md](lang/README.md) if
  you'd like to help translate).
- **Download:** Grab `r1.upt` from [GitHub Releases](https://github.com/zcolman1/koto/releases), or
  build your own image from HiBy's stock firmware (see [docs/DEVELOPING.md](docs/DEVELOPING.md)).

## Install

1. Copy `r1.upt` to the **top level** of your SD card (not inside a folder) and insert the card.
2. In HiBy's stock player, open **System settings > Firmware update > Via SD-card** and confirm.
3. The R1 restarts into recovery, installs the update, and reboots into koto.
4. On first boot, tap **Get started** and answer a few questions: appearance, Wi-Fi (optional; it
   sets the clock), date and time, music folders and how Now Playing opens. koto then scans your
   library; subsequent starts only scan for changes.

You can delete `r1.upt` from the card afterwards.

## Update

**Over Wi-Fi:** open **Settings > System > Updates**. If there is a newer koto, tap **Download**, then
**Install**. You can go on listening while it downloads (about 50 MB, kept on the SD card), and a
download that is cut short goes on where it stopped. koto installs only updates signed by this project.
An `r1.upt` of your own on the card is put back afterwards.

koto also looks for an update once a day when Wi-Fi connects, by asking GitHub for the latest release.
A brief message announces each new version once. You can find it again in **Settings > System >
Updates**. Nothing is downloaded until you ask. Turn off automatic checks with **Check automatically**.

**From the SD card** (koto 0.9.0 has only this way):

1. Copy the new `r1.upt` to the top level of the SD card.
2. Open **Settings > System > Update from SD card** and tap **Update**. koto verifies the whole
   file before restarting into recovery.

Your settings, logins, library, favourites and book places are kept. Check your version in
**Settings > System > About**. Going back to an older koto build is not supported.

## Go back to stock

- **Just once:** **Settings > System > Restart into stock player.** Restarting again returns to koto.
- **Uninstall completely:**
  1. Sign out of Spotify, TIDAL and Last.fm, and forget saved Wi-Fi networks in koto first (stock
     firmware does not wipe `/data/koto`).
  2. Download HiBy's [stock R1 firmware (2.0)](https://store.hiby.com/apps/help-center#hc-r1-firmware-v20-update)
     and copy it to the top level of the card as `r1.upt`.
  3. Install it via **Settings > System > Update from SD card** (or via **Restart into stock player**
     and the stock updater).
  4. Optionally delete the hidden `.koto` folder from your SD card on a computer (your music and
     playlists are not inside it).

**Automatic fallback:** If koto crashes or fails to start three times in a row, the R1 automatically
boots into HiBy's stock player for that start so you can still use the device or flash another
firmware. If koto freezes during startup, hold power to force-off and restart three times to trigger
the fallback.

## Where your data lives

- **On the R1 (`/data/koto`):** settings, EQ presets, saved queue, logs (`koto.log`), and **plain-text**
  Wi-Fi passwords and Spotify/TIDAL/Last.fm logins. (To wipe `/data/koto` completely before
  uninstalling, switch on **Settings > System > ADB** and run `adb shell rm -rf /data/koto` while koto
  is still installed.)
- **On the SD card (`.koto/`):** library index (`library.db`), favourites/history/book places
  (`user.db`), and cached covers. Playlists, downloaded podcasts and LocalSend files go in normal
  top-level folders (`Playlists`, `Podcasts`, `LocalSend`).

## Troubleshooting

- **Stock player started instead of koto:** Automatic fallback triggered after repeated startup
  failures. Restart to try koto again, or grab the log below and open an issue.
- **koto froze:** Hold the power key until the R1 turns off, then turn it back on.
- **Card not read / missing tracks:** Make sure the card is FAT32 or exFAT and files have standard
  extensions. Audiobooks appear under **Audiobooks**; `Podcasts` and `Ambient` aren't indexed as
  music. Run **Settings > Library > Rescan library** after adding files.
- **Spotify won't play:** Requires Wi-Fi and a Spotify Premium account.
  Sign in by choosing **HiBy R1** in the Spotify app's Devices menu on your phone.
  That only signs you in: choose the music on the R1, not on the phone. Spotify also blocks some
  accounts, mostly newer ones, even with Premium: see [KNOWN-ISSUES.md](KNOWN-ISSUES.md).
- **ADB & logs:** ADB is off by default. To pull logs, switch on **Settings > System > ADB**, run
  `adb pull /data/koto/koto.log`, then switch it off again: while it's on, anyone with a USB cable has
  full access to the R1, including `/data/koto`.
  Check logs before sharing: they contain file names, Wi-Fi names and Bluetooth addresses.
- **R1 won't start at all:** Hold the **Power** button for 10+ seconds to force a reset. To force a
  firmware flash from recovery, put stock `r1.upt` on the top level of the SD card and hold
  **Volume Up** while powering on.

## Known issues

See [KNOWN-ISSUES.md](KNOWN-ISSUES.md).

## License

koto is released under the [MIT License](LICENSE). Third-party libraries and fonts under
`third_party/` keep their own licenses.

koto is an independent project and is not affiliated with, endorsed or supported by HiBy, Spotify,
TIDAL or Last.fm.
