# Known issues in koto 0.9.0 (beta)

These are known problems in this release. Most have a workaround. See the [README](README.md) for
install and recovery.

## Playback

- **Some MP3s show no length.** An MP3 without a length header (a Xing, Info or VBRI header)
  shows no total time on Now Playing, and the length in lists is an estimate that may be off. It
  still plays to the end. Workaround: re-encode the file, or repair its header with an MP3 tool.
- **Only mono and stereo.** Files with more than two channels (for example 5.1) don't play.
- **Digital filter names may not match.** The Digital filter choices (Settings > Sound) may not
  do exactly what their names say: how they map to the DAC's filters hasn't been confirmed.

## Library

- **Files with no extension may be missing.** koto finds music by its file extension (`.flac`,
  `.mp3`, …). It tries to recognise a file without one by its contents, but this doesn't always
  work. Workaround: give the file its proper extension, then Settings > Library > Rescan library.
- **UTF-16 playlists can't be edited.** koto reads `.m3u` playlists saved as UTF-8 or plain
  text. A playlist saved as UTF-16 (some Windows tools do this) isn't changed by Add to playlist,
  Remove or Edit, so it isn't overwritten; save it as UTF-8 to edit it on the R1.
- **Some moved files lose their history.** When you rename or move files on a computer, koto finds
  them at its next scan and keeps their favourites, play counts and book places. It can't when you
  also change their tags or convert them, when a scan ran while they were off the card, or when there
  are several copies it can't tell apart; nor when koto rebuilds its library before it has caught up
  with the move.
- **Renumbered songs keep the wrong history.** When a file takes a name another file had (you renumber
  an album, or swap two songs), favourites, play counts and playlist entries stay with the name, not
  the song. Rename in one step to names that weren't in use and they follow.
- **Some playlists don't follow moved files.** That's when the playlist itself was also moved to
  another folder, is saved as UTF-16, or spells a file's name with other capital letters than the
  file has.

## Updates and the stock player

- **Going back to an older koto isn't supported.** An older build doesn't show the favourites,
  history or book places a newer one saved (it keeps the file rather than setting it aside), and
  may lose the saved queue. Copy `.koto/user.db` off the card first if you must (see the README).

## Privacy and security

- **ADB has no password.** It is off by default. While it is switched on (Settings > System > ADB), anyone
  with a USB cable and a computer can get full access to the R1, including your saved Wi-Fi passwords,
  Spotify and TIDAL logins and Last.fm login key. It stays on across restarts until you switch it off.
- **Passwords and logins are stored in plain text** in `/data/koto` on the R1, and stay there
  after you go back to the stock firmware. The README says how to remove them.
- **The log has personal details:** your music's file names, Wi-Fi network names and Bluetooth
  device addresses. Check it before you share it.

## Spotify

- **Spotify needs a paid Premium account.** A Premium free trial couldn't play songs in testing:
  every song showed as unavailable. koto stops and says so after three songs.
- **Spotify blocks some accounts, mostly newer ones, even with paid Premium.** You can sign in and
  see your music, but no song plays and koto shows "Spotify is blocking koto". koto can't fix this:
  see [librespot issue 1649](https://github.com/librespot-org/librespot/issues/1649).
- **The R1 isn't a Spotify Connect speaker.** Choosing **HiBy R1** on your phone only signs you in.
  Choose the music on the R1.

## TIDAL

- **Songs play up to CD quality (16-bit, 44.1 kHz FLAC).** The Max tier isn't offered.
- **Protected songs don't play.** A song TIDAL only gives as an encrypted file is skipped.

## USB DAC

- **Windows:** on a PC with an Android ADB driver installed, USB DAC mode may not be recognised.
- **Linux:** on desktops with no media-key settings, the R1's play and skip keys do nothing in
  USB DAC mode.
