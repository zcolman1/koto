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
   scope `r_usr`. The client is allowed `r_usr` and `w_usr`, which error messages call `READ_USR_DATA`
   and `WRITE_USR`; asked for by those names (or any unknown one), the sign-in works but its token
   has no rights, and every API call answers 403 with subStatus 11004. `playback` is refused.
2. Present the returned verification URI and user code.
3. Poll `token` with `grant_type=urn:ietf:params:oauth:grant-type:device_code`
   until `access_token` is returned.
4. Refresh with `grant_type=refresh_token`.
