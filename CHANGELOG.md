# Changes

## 0.9.4 (beta, unreleased)

### Menus and messages
- Hold a song, album or playlist and its menu shows the cover and artist at the top. **Play next**,
  **Queue** and **Favourite** (or **Like**) are large buttons side by side, and the rest are in a
  list with icons under them. Spotify and TIDAL songs have the same menu.
- Sort and filter menus stay open while you choose, so you can set several things at once: in
  Albums, Artists, Tracks, Playlists and Audiobooks, and **Show hidden files** in Files. Tap outside
  to close one. **Reset**, beside **Filters**, clears the filters in Albums, Artists and Tracks.
- With **Favourites only** on and nothing to show, the page has a button that shows everything again.
- A question has its two buttons side by side, red for the one that takes something away. Deleting a
  playlist says that its songs stay on the card.
- Playback speeds and sleep timer times are buttons in a row or a grid, not a long list.
- Menus slide away when they close, and one you swipe down too little goes back up from where you
  let go.
- A message that says something failed has a red icon, so it stands out from the others.

### More to choose in Settings
- **Sound > Volume step**: a press of a volume button changes the volume by 1, 2, 3 or 5. Holding
  the button still moves it by 1 at a time, so it does not get loud too fast.
- **Sound > Pause on unplug**: switch it off and the music plays on when you unplug your headphones.
- **Controls > Previous restarts song**: switch it off and Previous always goes to the song before,
  however far into a song you are.
- **Controls > Skip back** and **Skip forward** can also be 5, 10 or 90 seconds.
- **Controls > Rewind after a pause**: how far audiobooks and podcasts go back when you play them
  again: up to 10 seconds, as before, up to 30, or not at all.
- **Display > Now Playing > Show time left**: what is left of the song instead of its length.
- **Display > Status bar**: hide the battery percentage or the volume.
- **Controls > Control Panel** is three short pages instead of a long one: how the panel looks, its
  **Tiles** and its **Widgets**. Tap a tile or widget to add it (+) or take it away (−), and drag to
  reorder. A widget that has no room in the layout you chose now says so.

### Spotify and TIDAL
- Search the whole catalogue: tap the magnifier at the top of the Spotify or TIDAL page, type, and tap
  **Search**. Artists, albums, playlists and songs come up together. A song plays with the others found
  after it, and hold or swipe one as anywhere else. Your last searches are kept for each service.
- An artist's page has no scroll bar, as in the library, so its section names' bands are no longer cut short.

### Search
- Settings has a search: tap the magnifier at the top, type a few letters, and tap a setting to go to it.
  The last ones you opened are listed before you type.
- With three or more artists, albums and playlists above the songs, a **Tracks** button at the top
  goes straight to the songs.
- When a result is there because of its artist or album, that is highlighted under the title.
- A search that starts with "The" or "A" no longer brings up everything with the rest of it
  somewhere in the name.

### Equalizer
- The page for editing a preset is simpler: a larger curve, the bands in one card with only their
  frequencies, and one scale for the value you are changing. Tap **EQ on** at the top to hear the
  music without it.
- A parametric preset shows only the bands it uses. Tap **+** to add one, and hold a frequency to
  remove it. Tap **Frequency**, **Gain** or **Q** to move it with the scale, and tap it again to type
  a value.
- The curves are smooth lines, without steps or bumps.

### Library
- With **Album pages** set to **Poster**, the buttons and songs sit higher, so more of the songs show.
- Switching between the list and the grid keeps your place, in Audiobooks, Finished and on an
  artist's page, instead of going back to the top.
- Raw AAC files (`.aac`) play, with seeking, and are in the library after the next scan. Podcast
  episodes that come as raw AAC play too. The length shown for a long one (over about 4 MB) is a close
  estimate, and it does not crossfade into the next song.
- After playing a song from a History list, tap **PLAYING FROM** on Now Playing to go back to it.

### Power
- **Settings > Power > Charge limit** is a slider: 50 to 95 % in steps of 5, or **Off**.
- The Control Panel's **Charge limit** switches the limit off, and on again at the percentage you had,
  instead of going through 60, 70 and 80 %.

### Fixes
- **Digital filter** is gone from **Settings > Sound**: it never did anything. Nothing sounds different,
  as the R1 always plays with the DAC's standard filter (fast, low latency), whatever was chosen there.
- With repeat all on, a song added with **Play next** after you went back past the start of the queue
  could land behind ones added earlier. Turning shuffle on just as a **Play next** song started could
  leave the queue in another order than the one that played.
- Moving to another place in a paused book or podcast is kept, even right after koto starts, and
  Play starts exactly there instead of a little before.
- Skipping quickly through podcast episodes could save the place of one under another.
- A podcast or book that played to its end, or that you marked while it was stopped, starts from the
  beginning again and saves its place as it plays.
- Renaming or moving a podcast episode's file in Files while it is in the queue no longer stops its
  place being saved.
- With the sleep timer set to the end of a chapter or the queue, the volume follows when you move
  about in the last seconds, and comes back up when you go back before the fade.
- MP3s with an APE tag at the end no longer lose their last moment.
- Lyrics files with spaces around their times, or `[OFFSET:]` in capitals, are read properly.
- Playlists with file paths in quotes open. A song whose file or folder name starts with `#` or ends
  in a space no longer goes missing from a playlist koto saves.
- "( Unabridged )" is left off the end of a book's title with spaces inside the brackets too.
- Long details under a title no longer end in a stray dot or half a character.
- LocalSend: declining, or leaving the page just as the last file arrived, could show an error on
  the sending device.

## 0.9.3 (beta)

**Updating from 0.9.1 or 0.9.2?** Join Wi-Fi and open **Settings > System > Updates**. From 0.9.0,
copy `r1.upt` to the top level of the SD card and choose **Settings > System > Update from SD card**.

[See the new screens](docs/screenshots/0.9.3/README.md)

### Button actions
- **Volume up**, **Volume down** and **Power** can have a double press too. A single press of
  Power is still always the screen. With a double press set, the screen turns off a moment
  later, in case a second press comes.
- The buttons drawn on the page are blank now, as what each one does is yours to choose. Press
  a real one and its drawing lights up. Pick an action and the one you are setting stays lit
  beside the choices. The longer lists have a small R1 at the top instead, its button going in
  once, twice or for a while: a press, a double press or a hold.
- The choices for a button show what it does by default, marked **Default**, so one button can
  go back on its own. The arrow at the bottom right restores them all.

### Spotify and TIDAL
- Swipe a song right to play it next, or left to add it to the end of the queue, as in your own
  music. It works in playlists, albums, mixes, song radio, Liked Songs, TIDAL's Tracks and an
  artist's popular songs. **Swipe tracks in lists** turns it off here too.
- After a restart, Now Playing shows the length of the song you left off on, and you can move
  its place before you press Play.
- Spotify's sign-in page is shorter, and shows the devices icon to tap on your phone and the name
  to choose, **HiBy R1**.
- Lists of artists no longer say "Artist" under every name.
- A list that fails to load is tried again by itself before the page says so, and a list opened
  while Wi-Fi is still connecting waits for it. The page says "No connection" or "Wi-Fi is off" when
  that is why, and loads once Wi-Fi is back. A list you are looking at stays when its update fails.

### Audiobooks and podcasts
- Sort and filter the Books tab in Audiobooks: by title, author, recently played or recently added,
  and by unfinished, in progress, not started or finished.
- Books you haven't started no longer have an empty progress bar in the list.
- In the grid of books, a title and author sit by their own cover, with more room before the next.
- Changing the speed no longer makes playback stutter, or repeat itself over Bluetooth: the new
  speed carries on from the old one without a gap. You hear it about half a second after you choose
  it, a little later over Bluetooth.
- Choose how far the back and forward buttons in audiobooks and podcasts skip: 15, 30, 45 or 60
  seconds, under **Settings > Controls > Skip back** and **Skip forward**. Turn on **Next skips
  forward** below them and the Next button on the side, or on headphones, skips that far too,
  instead of to the next chapter or episode. Music still skips tracks.
- Long titles have two lines on the Continue card in Audiobooks and Podcasts, and in a podcast's
  list of episodes. On the card the second line takes the place of the author, chapter or show, so
  the card stays the same size.
- Book titles no longer end in "(Unabridged)", which left less room for the title itself. Hold a
  book to see its full title.

### Library and files
- The heart in Library, now left of History, opens **Favourites** straight away, with **Tracks**
  and **Albums** as its title: tap one to see those. Play and Shuffle follow it, and the page
  opens on the one you used last. A button set to open Favourites goes there too.
- The covers at the top of Favourites are of both, the newest first and none twice. Albums, like
  tracks, have your newest favourite first, whatever the sort on the Albums page.
- Favourites, Spotify's Liked Songs and TIDAL's Tracks have a shorter top, so more of the list shows.
- Removing a favourite from a long-press menu can be undone: tap **Undo** in the message, and it goes
  back to its old place in the list.
- **Listening stats** is no longer in Library's History menu. It is under **Settings > Library**, and
  the listening widget in the Control Panel still opens it.
- The scroll bar in Favourites, Spotify's Liked Songs and TIDAL's Tracks no longer lies over the covers
  at the top: it appears once Play reaches the title bar.
- Pages with nothing in them yet say how to fill them, with a button that does it: scan the card again or
  choose another folder, find a podcast or a station, make a playlist. Home says "No music yet", not "0 albums".
- A `cover`, `folder` or `front` image (JPG or PNG) in an album's folder is the cover of the album and of all its
  songs, ahead of the ones embedded in them. The first scan makes such covers again. An image of another name is
  used only when nothing is embedded. Books, and folders with songs of several albums, keep the embedded ones first.
- In an album without such an image, a song with a cover of its own shows it, on Now Playing, in lists, the
  queue and the lock screen. An album of loose tracks no longer gives them all the first one's.
  The next scan makes the covers, each about 125 KB on the card.
- Rename or move music on a computer and it keeps its favourites, play counts, book places and
  bookmarks. koto recognises the files at its next scan and updates your playlists to match,
  changing only the lines of the files that moved. Files without a title tag still follow when
  moved to another folder with the same file name.
- Playlists saved as UTF-16 (some Windows tools do this) open and can be edited. The first edit
  saves them as UTF-8.
- MP3s with a constant bitrate and no length header show their total time, and the length in
  lists is closer for those with a variable one.
- Files with no extension are recognised much more reliably, and FLAC files with an ID3 tag in
  front now play.
- Playlists with accents in their file name get their covers, and series and author pages with
  very long names are no longer empty.

### Updates
- When an automatic check finds a new version of koto, a brief message shows its version number once.

### Lock screen
- **Full cover** and **Big clock** are centred, as **Cover** is. In Big clock the small cover and the
  song sit together in the middle, and a song without a cover no longer leaves a gap beside its title.
- Big clock always shows two digits for the hour, and no AM or PM.
- Big clock's digits stand in two even columns. With a single clock colour, its minutes are white
  under hours in that colour (or a soft grey where the hours are white).
- The **Bold**, **Rounded** and **Tall** clock faces have new digits, with a wider 1 that no longer
  leaves a gap in the time.
- The time now fades between two colours of the cover, so it changes with every album. This is
  **Cover gradient**, the new default. For one colour as before, choose **Cover tint** under
  **Customise > Colour**. A colour you chose yourself stays.
- Give the clock any colour: pick **Custom** under **Customise > Colour** and turn the wheel. The
  clock follows your finger, and every hue is kept bright enough to read over the cover.

### Fixes
- Sliding the Night mode warmth no longer crashes koto.
- A song you just liked on your phone or computer shows its heart, and can be unliked, as soon as it
  appears in Spotify's Liked Songs or TIDAL's Tracks.
- Changes you make on another device to your playlists, liked songs, albums and artists show up the next
  time you open them, once koto's copy is 2 minutes old, not 10. The number of Liked Songs on the Spotify page keeps up too.
- A song you like, unlike or take out of a playlist while koto is updating that list stays the way you left it.
- Refresh on the Spotify and TIDAL pages tries again by itself before it says "Couldn't refresh".
- Back, the time and the volume stay easy to read as the covers at the top of Favourites, Liked Songs and
  TIDAL's Tracks scroll under them.
- The lock screen's **Customise** page keeps up when the song changes while it is open.
- The round pictures under **Fans also like** on an artist's page no longer have a faint box
  around them when the background covers the whole page.
- Playing a track with a very long title over Bluetooth could crash koto.
- A song paused in its first seconds with the screen off or Now Playing closed shows the right place
  when you look again, not 0:00.
- The Equalizer page says **Selected**, not **In use**, for your preset while the equalizer is off.
- Last.fm's **Not accepted** says how many plays it counts, and **Clear not accepted count** starts
  it again from none.
- Playlists in the Playlists folder no longer repeat its name under each one, and paired
  Bluetooth devices that aren't connected leave the room to their names.
- The Bluetooth page says **Turning on…** after the R1 wakes from sleep, instead of showing no
  devices until Bluetooth is back.
- A radio station could stay silent after a pause, or stop just after it was started.
- Holding a song and then sliding no longer queues it under its menu.
- Podcast feeds with a bare "&" or older text encodings can be added, and a podcast download that
  resumes no longer joins two different versions of a file.
- A downloaded update is checked again just before it is installed, and a damaged `r1.upt` can no
  longer crash the check.

## 0.9.2 (beta)

**Updating from 0.9.1?** Join Wi-Fi and open **Settings > System > Updates**. From 0.9.0, copy
`r1.upt` to the top level of the SD card and choose **Settings > System > Update from SD card**.

### Button actions
- In **Settings > Controls > Button actions**, choose what a press, a double press or a hold of
  each side button does, and what holding the power button does. The page shows each side
  button's action right beside the button itself. **Headphone remote** does the same for one,
  two and three clicks.
- A button can play, shuffle or open a playlist, album or artist you pick, start a genre or a
  radio station, or add the song playing to a playlist. It can also continue your book or
  podcast, set the sleep timer, change the equalizer preset, or open a page such as Spotify,
  Lyrics or this song's album, even with the screen off.
- Hold Next for the previous track, or to start the song again once it is under way.

### First-time setup
- Setup opens with a welcome over moving light in your accent colour that fills the screen,
  then asks one thing per page: appearance, Wi-Fi, date and time,
  music folders and how Now Playing opens. The pages slide, and you can go back at any point.
- Stay on the loading screen and every album cover is ready when you start. If that takes a
  while, **Continue in background** opens Home early; a message counts the covers still to come.
- Join Wi-Fi during setup and the time sets itself. Date & time shows a large clock with
  just the time zone and 24-hour options. Skip Wi-Fi and you can set the time by hand.
- Changing the time zone after the clock was set over Wi-Fi no longer leaves the time wrong,
  and changing a clock option no longer drops the seconds.

### Library and playback
- Swipe right on a track's title in a list to play it next, or left to add it to
  the end of the queue. Slide back the other way before letting go to switch between
  the two. A swipe that starts on the cover or the track number still goes
  back. Turn it off under **Settings > Controls > Lists and gestures > Swipe tracks in lists**.
- **Play** on an album, artist or playlist becomes **Pause** while it plays and **Resume**
  while it is paused, instead of starting again from the first track. Spotify and TIDAL
  lists do the same.
- Choose **Play next** for several songs and they play in the order you chose them, before the
  rest of the queue. **Add to queue** still puts a song at the end.
- Turning shuffle on or off keeps the songs you chose with **Play next** next, in their order.
- Tapping a song keeps shuffle on if it was on: that song plays first, then the rest of its
  list shuffled. **Play** still plays a list in order.
- Added something to the queue by mistake? Tap **Undo** in the message that follows a swipe,
  **Play next** or **Add to queue**. An album or playlist comes out again in one go.
- Hold the heart to add the song to a playlist and you return to Now Playing afterwards.
- Track titles use the space beside short durations.
- With Now Playing set to **Swipe left**, Online, More, DAC, LocalSend, Set manually and the
  folder picker use the space the mini player would have taken. Home keeps the same
  layout without a card, with the rows that need one dimmed.

### Spotify
- Spotify blocks some accounts, mostly newer ones, from playing in koto, even with paid Premium.
  koto now tells you when that happens, or when Spotify refuses the sign-in, instead of skipping
  every song.
- When Spotify limits how fast songs can load, koto waits and tries again before it skips one.
- Spotify's sign-in page says what you need, and that your phone only signs you in: you choose
  the music on the R1.

### Power page and settings
- The power page has two buttons, **Power off** and **Restart**. Hold one until its ring closes.
  The screen then says "Powering off" or "Restarting" and the ring keeps moving until the R1
  is off, instead of freezing.
- Delete, Clear and other red choices are easier to read in dark mode.
- **Colour** in Display is now **Screen calibration**, so it isn't mistaken for the accent colour.
  Equalizer settings are now called **presets**.

## 0.9.1 (beta)

**Updating from 0.9.0?** Copy `r1.upt` to the top level of the SD card and choose
**Settings > System > Update from SD card**. Once you're on 0.9.1, you can get future
releases over Wi-Fi.

[See the changes side by side](docs/screenshots/0.9.1/README.md)

### Lock screen
- Choose **Cover** for a clock above the artwork, **Full cover** for edge-to-edge artwork
  with a blurred reflection, or **Big clock** for stacked hours and minutes. Tracks without
  artwork use Big clock.
- Open **Settings > Controls > Lock screen** and switch it on. With a track loaded, tap
  **Customise** to preview the layout, clock, colour and date as you change them. Adjust
  the blur on Full cover or choose a background for the other layouts. Tap Done to save
  or Cancel to restore the previous look.
- Choose **Bold**, **Serif**, **Rounded** or **Tall**. Saved Light, Regular and Mono clocks
  switch to Bold. The date can be full, short or hidden. Numeric dates switch to full.
- Tap the screen and the arrow at the bottom bounces to show which way to swipe to unlock.

### Now Playing and the queue
- In **Settings > Display > Now Playing > Customise**, see the background and reflection
  change as you adjust them. Tap Done to keep the changes or Cancel to go back.
- Lyrics fill the space from the header to the seek bar and fade into the background.
  The song and artist move to the top while you read.
- The queue shows covers and opens at the next song. Scroll up for earlier tracks or swipe
  left on a track to remove it. The current song stays in the header.
- Open the queue's **…** menu to save local tracks as a playlist or clear everything
  except the song playing. Saved playlists leave out streamed songs.
- Swiping across the title or artist no longer skips a track.

### Spotify and TIDAL
- Tap the heart in Now Playing to like or unlike a song. Hold it to add the song to a
  playlist or make a new one. Hold a song in a playlist you can edit to remove it.
  If you signed in to TIDAL before this update, you may need to sign in again to make changes.
- Hold the song title in Now Playing to go to its album or artist. Follow artists, find
  them under Artists and browse their popular songs and releases.
- Choose **Play next** or **Add to queue** for a song, album, playlist or mix. Now Playing
  and Up next show which service each song comes from.
- On Spotify, tap **+** on an album to save it. Hold a song in a list or its title in
  Now Playing and choose **Go to song radio** to hear similar tracks.
- Online shows saved account names and waits until you open a service to connect.

### Library and playlists
- Favourites, Spotify's Liked Songs and TIDAL's Tracks show up to nine covers from the
  songs you liked most recently.
- Playlists get a backdrop made from the artwork, a total playing time and a **…** menu.
  Choose their look separately under **Settings > Display > Playlists**. Large playlists
  open faster while koto checks the tracks in the background.
- Spotify and TIDAL albums use your **Album pages** settings. Compilations no longer
  credit the whole album to the first song's artist.
- Search finds playlists by name and remembers recent searches. Tap one to repeat it or
  tap Clear to forget them.
- Missing covers load before the album grid reappears. Empty lists hide the A–Z strip.

### Equalizer
- See the active curve and a preview beside each saved setting. Tap **+** to create or
  import one. Opening a setting to edit it leaves the sound as it was.
- Pick a band, then slide the scale, use **−** and **+**, or tap the value to type it.
  The scale pauses at 0 dB. Switch the EQ off and on in the editor to compare.

### Podcasts and settings
- A show's **Resume** button picks up the last unfinished episode you listened to,
  even when a newer one is out. With none in progress, **Play latest** downloads the newest
  episode if needed and plays it. Episode rows show progress and time left.
- The subscription is now a tick at the top of a show's page; tap it to unsubscribe.
- An episode opened for under 30 seconds no longer takes over Resume or the Continue card.
- Books, podcasts and the sleep timer show time remaining in the same format.
- Search for a city in **Time zone** and see its UTC offset. Settings pages keep your
  scroll position when you return.
- Menus and sheets stand out more clearly, especially in light mode. The controls at the
  top of an album poster adapt to the artwork behind each one.

### Updates over Wi-Fi
- **Settings > System > Updates** downloads signed releases to the SD card. You can keep
  listening during the download and resume it if interrupted. Tap Install when you're ready.
- koto checks for a new release once a day when Wi-Fi connects. It only shows a notice
  in Settings until you choose Download. Turn off **Check automatically** to check by hand.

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
- Spotify (paid Premium): play Liked Songs, playlists and albums on the R1.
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
  that. The same goes for headphones that leave on their own (switched off, out of range, or
  taken by your phone), so koto doesn't take them back from your phone.
- **About shows the release version,** and the log is quieter.
