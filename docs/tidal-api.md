# Tidal API

Tidal's OAuth client credentials live in `tidal.key` at the repository root
(gitignored): the client id on line 1, the client secret on line 2.

## Endpoints

- API base: `https://api.tidal.com/v1`
- Device authorization: `https://auth.tidal.com/v1/oauth2/device_authorization`
- Token exchange / refresh: `https://auth.tidal.com/v1/oauth2/token`

## Mixes

- The saved mixes and radios ("Mixes & Radio" in the Android app): `https://api.tidal.com/v2/favorites/mixes?limit=50`,
  paged by `cursor`. `/v1/users/<id>/favorites/mixes` is a 404.
- Those TIDAL makes for the account ("My Mix" on iOS): `/v1/pages/my_collection_my_mixes`, in
  `rows[].modules[].pagedList.items`. Some are of videos (`mixType` contains `VIDEO`).
- Both give a 30-digit hex `id`, `title`, `subTitle` and `images.SMALL.url`, a whole address (often signed), not an image
  UUID. Both were asked with `deviceType=BROWSER&locale=en_US`.
- A mix's songs: `/v1/mixes/<id>/items`, the same entries as a playlist's.

## Device authorization flow

1. Request a device code from `device_authorization` with the client id and
   scope `r_usr w_usr`. The client is allowed `r_usr` and `w_usr`, which error messages call `READ_USR_DATA`
   and `WRITE_USR`; asked for by those names (or any unknown one), the sign-in works but its token
   has no rights, and every API call answers 403 with subStatus 11004. `playback` is refused.
2. Present the returned verification URI and user code.
3. Poll `token` with `grant_type=urn:ietf:params:oauth:grant-type:device_code`
   until `access_token` is returned.
4. Refresh with `grant_type=refresh_token`.

## Tracks and playlist writes

These are v1 requests with bearer authorization and the account's
`countryCode`. POST bodies are form encoded. The request formats follow
[python-tidal's favourites](https://github.com/tamland/python-tidal/blob/master/tidalapi/user.py)
and [playlist client](https://github.com/tamland/python-tidal/blob/master/tidalapi/playlist.py).
They have been tested against a local server only.

- GET `/users/{userId}/favorites/tracks` with `order=DATE&orderDirection=DESC`
  and `limit` / `offset` gives newest first. Both Tracks and the heart cache
  use this list. The IDs are in `items[].item.id`.
- POST to that path with `trackId={id}` to like. DELETE the same path
  with `/{id}` appended to unlike.
- GET `/users/{userId}/favorites/artists` gives followed artists in
  `items[].item`. POST to the same path with `artistId={id}` to follow,
  DELETE with `/{id}` appended to unfollow.
- GET `/artists/{id}` gives the name and picture. Under that path, GET
  `/toptracks` (10 songs), `/similar` and `/albums` (20 each). The default
  album list gives Albums, `filter=EPSANDSINGLES` gives Singles & EPs and
  `filter=COMPILATIONS` gives Appears on.
- GET `/users/{userId}/playlistsAndFavoritePlaylists` includes saved lists
  owned by others. Compare `playlist.creator.id` with the account ID.
  There is no confirmed v1 collaborative flag in the reference client.
  Koto also accepts an explicit `playlist.canEdit: true` if present, but
  whether TIDAL sends it is unverified. Public visibility alone grants no edits.
- GET `/playlists/{uuid}/items` supplies the ETag. Send it unchanged,
  including quotes, as `If-None-Match` on the write. POST to the same
  path with `trackIds={id}&toIndex={totalNumberOfItems}&onDupes=ADD`
  to append (a song already there goes in again, as on Spotify). DELETE `/playlists/{uuid}/items/{positions}` removes
  comma-separated zero-based positions. Count videos when finding positions
  and remove every occurrence of the track. Abort if pages disagree on the ETag.
- A saved read-only grant can still browse. An explicit scope without
  `w_usr` prompts for sign-in before sending a write. A write refused with subStatus
  11004 or `insufficient_scope` prompts the user to sign in again for `w_usr`.
