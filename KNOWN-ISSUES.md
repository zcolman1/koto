# Known issues in koto 0.9.2 (beta)

These are known problems in this release. Most have a workaround. See the [README](README.md) for
install and recovery.

## Playback

- **Some variable-bitrate MP3s show no length.** A variable-bitrate MP3 without a length header (a
  Xing, Info or VBRI header) shows no total time on Now Playing, and the length in lists is an
  estimate that may be off. The same goes for a constant-bitrate one that is damaged or very short,
  or has other data after the music. It still plays to the end. Workaround: re-encode the file, or repair its header with an MP3 tool.
- **Only mono and stereo.** Files with more than two channels (for example 5.1) don't play.
- **Digital filter names may not match.** The Digital filter choices (Settings > Sound) may not
  do exactly what their names say: how they map to the DAC's filters hasn't been confirmed.

## Library

- **A few files with no extension are still missed.** koto recognises a file without an extension
  by its contents, in every format it plays. It leaves out an MP3 that starts partway through a
  frame (a cut or recorded stream) with no ID3 tag in front, because it can't be told safely from
  other data. Workaround: give the file its proper extension, then Settings > Library > Rescan
  library.
- **Editing a UTF-16 playlist saves it as UTF-8.** koto reads and edits `.m3u` playlists saved as
  UTF-16 (some Windows tools do this), and the first edit turns the file into UTF-8. One that is
  damaged, or has no byte order mark at its start, isn't changed, so nothing in it is lost; save it
  as UTF-8 on a computer to edit it on the R1.
- **Renaming or moving files can lose their history.** Favourites, play counts and book places belong
  to a file's path on the card. After you rename or move files on a computer, the next scan carries
  them over when it can tell which file is which: the same size, length and tags, and no other copy.
  Files that were also edited or retagged, have no artist or album tag, or have a copy on the card
  start again with none. So do they if that scan is stopped or can't read part of the card.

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
