# Changes

## 0.9.0 (beta)

Release date: 2026-12-20.

The first public beta release of koto, a replacement player for the HiBy R1. It was called r1player during
development.

### Music library
- Albums, artists, tracks, genres and folders, with search, favourites, sorts and filters, an A–Z
  strip and a fast-scroll bar for long lists.
- In Albums, scroll vertically through Cover Flow and tap the centre cover to open an album.
- Album and artist pages with Play and Shuffle, over a backdrop made from the cover. A
  multi-disc album heads each disc.
- Hold a track for Go to album and Go to artist; hold an album for Go to artist.
- Playlists you can make and edit on the R1 (`.m3u8` files in the card's `Playlists` folder),
  with cover mosaics.
- Play history, Listening stats by day, week, month and year, and a monthly and yearly Recap, with a
  Top 100 playlist.
- Lyrics from `.lrc` files and from tags, plain or synced.
- Large libraries stay quick, and the scan only looks for changes after the first one.

### Playback
- FLAC, MP3, AAC, ALAC, Ogg Vorbis, Opus, WAV, AIFF and DSD (as DoP or PCM).
- Gapless playback, crossfade of 1–12 s, ReplayGain by track or album.
- Equalizer: graphic or parametric, your own presets, and AutoEQ/Squiglink files imported from
  the card.
- Preamp, balance, digital filter, high gain, maximum volume, sleep timer. A preamp cut works
  without ReplayGain and is the only cut the equalizer gets: it never adds headroom of its own, so
  switching equalizers keeps the volume. While an equalizer is on, Auto preamp (Equalizer page, on
  by default) lowers the preamp to the cut that equalizer needs, leaving the Preamp setting as you
  set it, so turning the equalizer off goes back to it; the preamp's sheet says when the cut is in
  use, as "−3.1 dB in use from Rock". The preamp steps in 0.1 dB.
- Ambient sounds (white, pink or brown noise, or your own loops) alone or under the music.
- No pop when the DAC stops.

### Audiobooks and podcasts
- An Audiobooks section: Continue, Books, Authors, Series and a Finished shelf.
- Chapters, skip 15/30 s, playback speed, bookmarks, a sleep timer that can stop at the end of a
  chapter, and a saved place for every book.
- Podcasts: search or import OPML, subscribe, download episodes; episodes play in a queue of
  their show, like books.

### Online and connections
- Wi-Fi, with a keyboard for passwords. Wi-Fi rests when the screen has been off for a while and
  nothing needs it.
- Spotify Connect (Premium): play Liked Songs, playlists and albums on the R1.
  A refresh button on the Spotify pages shows songs you added or removed on another device.
- TIDAL: sign in with a code on your phone, then play your mixes, playlists, albums and saved tracks,
  in lossless FLAC or AAC.
- A Spotify or TIDAL song that is slow to start shows a loading ring in place of the play button. If Wi-Fi drops for
  up to a minute, the song plays on from what is already loaded, or waits and carries on by itself.
- Internet radio: search stations and save them.
- Last.fm scrobbling.
- LocalSend: receive files from phones and computers.
- Bluetooth headphones (SBC, AAC), with headphone battery levels; the Control Panel shows the
  connected headphones' battery as a ring (tap it for Bluetooth).
- A page for each Bluetooth device (the ⓘ on its row): the battery of each earbud and the case,
  Connect or Disconnect, the codec (kept for that device), its address, Rename, and Forget This
  Device. Phones and computers you use the R1 as a DAC for are listed under Bluetooth DAC →
  Paired devices instead of with your headphones.
- USB DAC and Bluetooth DAC modes, with the equalizer and balance.
- USB mass storage, charge only, or ask, when a cable is connected.

### Look and feel
- A touch-first interface: smooth scrolling and flicks, swipe back, quick wake.
- Now Playing opens from the mini player, or a swipe left on any page away with no mini player (Settings > Display >
  Open Now Playing). A swipe right goes back, from its Queue and Chapters too, except from the cover or beside it, where
  a swipe changes the track; a swipe left then returns to the Queue. Open on play opens it whenever you play something.
- Without the mini player, Library shows the 20 albums added last.
- With track swipe animation on, the Now Playing cover follows your finger and the next or previous cover slides in.
- Light and dark appearance (light in warm greys tuned on the R1, whose screen shows plain greys cyan), any accent colour, several Now Playing backgrounds and reflections.
- Lock screen, Control Panel with widgets, night mode (a warm tint, can be scheduled).
- Charge limit (60, 70 or 80 %), indicator lights, sleep when idle.

### System
- Installs as a firmware update from the SD card; later updates from Settings > System > Update
  from SD card.
- Restart into the stock player for one start, from Settings.
- Falls back to the stock player by itself when koto can't start.

### Since the release review

A review before the release led to these fixes:

- **Bad files can't crash or freeze the player.** Damaged FLAC, MP4, Ogg and WAV files, oversized
  covers and huge playlists are refused or read in part, instead of crashing the player at
  every start or freezing it. Memory use per file is capped to what the R1 can spare while
  playing.
- **Safer volume.** ReplayGain tags outside a sane range are ignored, and a gain with no peak
  value (as in Opus files) is capped at +6 dB.
- **A reliable way back to stock.** The start script now counts failed starts, notices a frozen
  player, and starts the stock player after three failed starts or three crashes within 10
  minutes. A full or read-only internal storage starts stock at once. Charging is switched back
  on before stock starts.
- **The log can't fill the R1.** It is kept under 512 KiB, and noisy radio and LocalSend messages
  are limited.
- **Network limits.** Downloads of covers, logos and episodes have size limits and deadlines,
  and the LocalSend and Spotify helpers limit what the network can send them.
- **ADB is off by default.** Switch it on in Settings > System > ADB when you need it, for example to
  pull the log. Switching it on asks first.
- **Long audiobooks:** MP4 books of 100 hours and more open without running out of memory.
- **Playlists over 10,000 tracks** say so, and can't be edited on the R1.
- Fixes: a crash when holding a synced lyric line; podcast listening time credited to the wrong
  episode; Now Playing showing 0:00 for a restored paused track; the title scrolling while paused.
- **The player is now called koto.** Its folders move from `/data/r1player` and `.r1player` to
  `/data/koto` and `.koto` on the first start, once.
- **Update from SD card checks the file first.** A damaged or incomplete `r1.upt`, or one for
  another player, is refused with a message, and nothing is installed.
- **Covers of any size.** PNG covers are now decoded a row at a time, so large ones (podcast art
  up to 3000 px and more) show up without using more memory.
- **A first start that explains itself.** While the first scan runs, the library says it's
  looking for music; with no music on the card, it says where to put it. Shuffle rows with
  nothing to shuffle are dimmed.
- **Safer saved data.** A power cut during a playlist save no longer loses the playlist. A
  playlist koto can't read fully isn't overwritten. Rebuilding the library keeps "Recently
  added". An older koto no longer sets aside the favourites and book places a newer one saved.
- **Playback.** 32-bit and 24-bit sources are dithered when the output has fewer bits, and the
  Signal row says so. The sleep timer on Bluetooth no longer brings the volume back before the
  last audio has played. USB DAC mode is steadier at 384 kHz with EQ on, and doesn't play before
  its volume is set.
- **Battery.** The R1 also powers off cleanly when the battery voltage stays very low, whatever
  the level reads. On the cable, a battery down to 10 % charges even in USB DAC mode or under
  the charge limit (until 30 %), so a weak USB port can't run it flat. If the battery still
  falls to 2 % while it charges on the cable (the cable can't carry the load), the R1 powers off
  cleanly, as it does on battery.
- **Sleep with Bluetooth on.** With Bluetooth on and nothing playing, the R1 now goes to sleep
  like it does without Bluetooth, instead of staying awake (and draining the battery) until you
  turn Bluetooth off. When it wakes, Bluetooth comes back and reconnects your headphones.
- **Bluetooth in the stock player.** When koto starts the stock player (Restart into stock
  player, or the automatic fallback), the stock player's Bluetooth works again.
- **The fallback after crashes restarts the R1.** When koto has already run since the R1 was
  switched on (three crashes, say), the R1 restarts into the stock player instead of starting it
  over koto's last screen, where it couldn't draw.
- **The end of the queue goes back to its first track.** When a queue plays out, the mini
  player and Now Playing show its first track, paused at the start; Play plays the queue again in
  the same order (a shuffled queue keeps its shuffle), and Next goes on to the second track.
- **Network after a restart.** Podcasts, covers, Last.fm, radio and Spotify no longer fail while
  the R1's clock is still being set after Wi-Fi connects: what was refused for the clock waits
  for it and runs once more.
- **Bluetooth and Wi-Fi start when memory is short.** Bluetooth, Wi-Fi, streaming, radio, podcasts and LocalSend
  could fail to start ("Bluetooth didn't start") after long use.
- **Headphones that change their codecs.** Headphones whose app switches a codec on or off (an
  LDAC switch, say) connect and play again, instead of connecting with no sound.
- **Disconnect means disconnect.** Headphones you disconnect yourself are no longer reconnected
  when you turn Bluetooth off and on, or when the R1 wakes or restarts. Connecting them from the
  Bluetooth page, or headphones that connect by themselves (taken out of the case, say), ends
  that. Headphones that leave on their own (switched off, out of range) still reconnect as before.
- **About shows the release version,** and the log is quieter.
