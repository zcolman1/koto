//! LIST, COVER and LIKE from the app channel: the account's library over Spotify's internal spclient API.
//! `list(ctx, f)` / `cover(ctx, f)` / `like(ctx, f)` are called by app.rs on the main thread and answer from a spawned
//! task.
//! With `--fake` the canned account of fake.rs answers instead.
mod recent;

use std::{collections::HashMap, sync::Arc};

use bytes::Bytes;
use http::Request;
use http_body_util::{BodyExt, Limited};
use librespot_core::{error::ErrorKind, Error, Session, SpotifyId, SpotifyUri};
use librespot_metadata::{Album, Metadata, Playlist};
use librespot_protocol::{
    collection2v2::{CollectionItem, PageRequest, PageResponse, WriteRequest},
    extended_metadata::{BatchedEntityRequest, EntityRequest, ExtensionQuery},
    extension_kind::ExtensionKind,
    metadata::{audio_file::Format, image::Size, AudioFile, Image, Track},
    playlist4_external::{ListAttributes, SelectedListContent},
};
use protobuf::Message;

use crate::spot::{
    fake, fake_account,
    proto::{self, ErrCode, Frame},
    Ctx,
};

/// An ERR reply: the code and its message.
pub type Failure = (ErrCode, String);

/// Pages of the collection, and tracks per extended-metadata request.
const PAGE: i32 = 300;
const BATCH: usize = 200;
/// Playlists asked for in the rootlist.
const ROOTLIST: usize = 500;

pub fn list(ctx: &Arc<Ctx>, f: Frame) {
    let c = ctx.clone();
    tokio::spawn(async move {
        let key = String::from_utf8_lossy(&f.payload).into_owned();
        let reply = match do_list(&c, &key).await {
            Ok(recs) => proto::ok(f.id, fit(&recs)),
            Err((code, msg)) => proto::err(f.id, code.as_str(), &msg),
        };
        let _ = c.app_out.send(reply);
    });
}

pub fn cover(ctx: &Arc<Ctx>, f: Frame) {
    let c = ctx.clone();
    tokio::spawn(async move {
        let id = String::from_utf8_lossy(&f.payload).into_owned();
        let reply = match do_cover(&c, &id).await {
            // An oversized reply would desynchronise the player and stop the whole service.
            Ok(b) if b.len() <= proto::MAX_FRAME => proto::ok(f.id, b),
            Ok(_) => proto::err(f.id, ErrCode::Server.as_str(), "cover too large"),
            Err((code, msg)) => proto::err(f.id, code.as_str(), &msg),
        };
        let _ = c.app_out.send(reply);
    });
}

/// LIKE `<track id> FS 1|0`: the song is added to Liked Songs (1) or taken out (0). OK with no payload.
pub fn like(ctx: &Arc<Ctx>, f: Frame) {
    let c = ctx.clone();
    tokio::spawn(async move {
        let reply = match do_like(&c, &f.payload).await {
            Ok(()) => proto::ok(f.id, Vec::new()),
            Err((code, msg)) => proto::err(f.id, code.as_str(), &msg),
        };
        let _ = c.app_out.send(reply);
    });
}

/// The fields of a LIKE: the song's id and whether it is liked; None when they are not that.
fn like_fields(payload: &[u8]) -> Option<(String, bool)> {
    match proto::fields(payload).as_slice() {
        [id, on @ ("1" | "0")] if valid_id(id) => Some((id.to_string(), *on == "1")),
        _ => None,
    }
}

async fn do_like(ctx: &Arc<Ctx>, payload: &[u8]) -> Result<(), Failure> {
    let Some((id, on)) = like_fields(payload).filter(|_| ctx.tidal.is_none()) else {
        return Err((ErrCode::BadRequest, "bad request".into()));
    };
    if ctx.fake.is_some() {
        fake_account::check(ctx).map_err(|c| (c, String::new()))?;
        if ctx.fake_account.failing("like") {
            return Err((ErrCode::Server, "like-fail".into()));
        }
        fake::track(&id).ok_or((ErrCode::BadRequest, "no such song".into()))?;
        ctx.fake_account.set_liked(&id, on);
        return Ok(());
    }
    ctx.sessions.recheck();
    let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
    write_like(&s, &id, on).await.map_err(|e| map_err(&e))
}

/// The records as a payload; the tail is dropped rather than exceed a frame.
fn fit(recs: &[Vec<String>]) -> Vec<u8> {
    let mut n = recs.len();
    loop {
        let p = proto::join_records(&recs[..n]);
        if p.len() <= proto::MAX_FRAME {
            if n < recs.len() {
                log::warn!("list cut from {} to {} records to fit a frame", recs.len(), n);
            }
            return p;
        }
        n = n * 9 / 10;
    }
}

/// Whether `key` is a LIST key of the protocol: a fixed name, or `playlist:` / `album:` / `mix:` / `artist:` / `radio:`
/// (a song's radio, by the song's id) with a 22-char base62 id. `likes` is the liked songs' ids alone (one field a
/// record, newest first), for the hearts.
fn valid_key(key: &str) -> bool {
    match key.split_once(':') {
        None => matches!(key, "playlists" | "albums" | "liked" | "likes" | "mixes" | "recent"),
        Some((kind, id)) => matches!(kind, "playlist" | "album" | "mix" | "artist" | "radio") && valid_id(id),
    }
}

pub(super) fn valid_id(id: &str) -> bool {
    id.len() == 22 && SpotifyId::from_base62(id).is_ok()
}

async fn do_list(ctx: &Arc<Ctx>, key: &str) -> Result<Vec<Vec<String>>, Failure> {
    if let Some(t) = &ctx.tidal {
        return crate::tidal::library::list(t, &ctx.sessions, key).await;
    }
    if !valid_key(key) {
        return Err((ErrCode::BadRequest, "unknown list".into()));
    }
    if ctx.fake.is_some() {
        fake_account::check(ctx).map_err(|c| (c, String::new()))?;
        if ctx.fake_account.failing(key) {
            return Err((ErrCode::Server, "list-fail".into()));
        }
        return fake_list(key, &ctx.fake_account.liked()).ok_or((ErrCode::BadRequest, "unknown list".into()));
    }
    ctx.sessions.recheck();
    let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
    if key == "mixes" {
        return ctx.mixes.list(&s).await.map_err(|e| map_err(&e));
    }
    list_real(&s, key).await.map_err(|e| map_err(&e))
}

async fn do_cover(ctx: &Arc<Ctx>, id: &str) -> Result<Vec<u8>, Failure> {
    if let Some(t) = &ctx.tidal {
        return crate::tidal::library::cover(t, &ctx.sessions, id).await;
    }
    if id.starts_with("mix:") && id.len() == 20 && id[4..].bytes().all(|b| b.is_ascii_hexdigit()) {
        let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
        return ctx.mixes.cover(&s, id).await.map_err(|e| map_err(&e));
    }
    if id.len() != 40 || !id.bytes().all(|c| c.is_ascii_hexdigit()) {
        return Err((ErrCode::BadRequest, "image id".into()));
    }
    if let Some(dir) = &ctx.fake {
        // Host checks count these (r1player logs only a COVER that fails).
        log::warn!("cover {id}");
        fake_account::check(ctx).map_err(|c| (c, String::new()))?;
        return std::fs::read(dir.join("covers/c600.jpg")).map_err(|e| (ErrCode::Server, e.to_string()));
    }
    let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
    cover_real(&s, &id.to_ascii_lowercase()).await.map_err(|e| map_err(&e))
}

/// An error from librespot as the protocol's ERR: 429 -> rate_limited (message: seconds), HTTP errors -> server, no network -> offline,
/// a certificate refused for its dates -> clock. (librespot's own `source` skips the error it wraps: it is looked into from there.)
fn map_err(e: &Error) -> Failure {
    let msg = e.to_string();
    if crate::spot::tlsdates::cert_dates(&*e.error) {
        return (ErrCode::Clock, msg);
    }
    let code = match e.kind {
        ErrorKind::ResourceExhausted => return (ErrCode::RateLimited, retry_seconds(&msg)),
        ErrorKind::Unauthenticated => ErrCode::SignedOut,
        ErrorKind::InvalidArgument | ErrorKind::NotFound => ErrCode::BadRequest,
        ErrorKind::Unavailable | ErrorKind::DeadlineExceeded if !msg.contains("status code") => ErrCode::Offline,
        _ => ErrCode::Server,
    };
    (code, msg)
}

/// Seconds to wait from a rate-limit error. librespot retries a 429 itself when Retry-After is 10 s or less; when it is
/// longer, librespot's error text says "... another N seconds" (built from Retry-After), and that N is parsed here.
/// A text without a number falls back to 30 s (librespot's own rate-limit interval).
fn retry_seconds(msg: &str) -> String {
    let words: Vec<&str> = msg.split_whitespace().collect();
    for w in words.windows(2) {
        if w[1].starts_with("second") {
            if let Ok(n) = w[0].parse::<u32>() {
                return n.to_string();
            }
        }
    }
    "30".into()
}

// ---- pure parts ----

fn hex(b: &[u8]) -> String {
    b.iter().map(|x| format!("{x:02x}")).collect()
}

/// The playlists of a decorated rootlist, in account order, folders flattened, empty spotify-owned ones left out.
fn playlist_records(r: &SelectedListContent) -> Vec<Vec<String>> {
    let items = &r.contents.items;
    let meta = &r.contents.meta_items;
    let mut out = Vec::new();
    for (i, it) in items.iter().enumerate() {
        let Some(id) = it.uri().rsplit_once(":playlist:").map(|x| x.1).or_else(|| it.uri().strip_prefix("spotify:playlist:")) else {
            continue; // folder start / end, anything else
        };
        let m = meta.get(i).cloned().unwrap_or_default();
        if m.length() == 0 && m.owner_username() == "spotify" {
            continue;
        }
        out.push(vec![
            id.to_string(),
            m.attributes.name().to_string(),
            m.length().to_string(),
            m.owner_username().to_string(),
            picture_id(&m.attributes),
        ]);
    }
    out
}

/// A playlist's 40-hex image id: its uploaded picture, else the image Spotify's own playlists name by URL; "" when
/// it has neither (an image on another server, or a playlist whose covers Spotify makes from its songs).
fn picture_id(a: &ListAttributes) -> String {
    if !a.picture().is_empty() {
        return hex(a.picture());
    }
    a.picture_size
        .iter()
        .find(|p| p.target_name() == "default")
        .and_then(|p| p.url().strip_prefix("https://i.scdn.co/image/"))
        .filter(|h| h.len() == 40 && h.bytes().all(|c| c.is_ascii_hexdigit()))
        .map(|h| h.to_ascii_lowercase())
        .unwrap_or_default()
}

/// The liked tracks and saved albums (base62 ids) of a collection, removed ones dropped, newest saved first.
fn split_collection(items: &[CollectionItem]) -> (Vec<String>, Vec<String>) {
    let mut kept: Vec<&CollectionItem> = items.iter().filter(|i| !i.is_removed).collect();
    kept.sort_by_key(|i| std::cmp::Reverse(i.added_at)); // stable: ties keep the server's order
    let pick = |kind: &str| -> Vec<String> {
        kept.iter().filter_map(|i| i.uri.strip_prefix(kind)).map(String::from).collect()
    };
    (pick("spotify:track:"), pick("spotify:album:"))
}

fn is_ogg(f: &AudioFile) -> bool {
    matches!(f.format(), Format::OGG_VORBIS_96 | Format::OGG_VORBIS_160 | Format::OGG_VORBIS_320)
}

/// The key `track_record` looks an alternative up by.
fn alt_key(t: &Track) -> String {
    hex(t.gid())
}

/// The album's 300 px image (hex), or the one nearest to it.
fn cover_of(images: &[Image]) -> String {
    let best = images
        .iter()
        .find(|i| i.size() == Size::DEFAULT)
        .or_else(|| images.iter().min_by_key(|i| (i.width() - 300).abs()));
    best.map(|i| hex(i.file_id())).unwrap_or_default()
}

/// A track's LIST record. `alts_playable`: whether each alternative (by `alt_key`) has Ogg files, from the second request.
fn track_record(t: &Track, alts_playable: &HashMap<String, bool>) -> Option<Vec<String>> {
    let id = SpotifyId::from_raw(t.gid()).ok()?.to_base62();
    let playable = t.file.iter().any(is_ogg)
        || t.alternative.iter().any(|a| a.file.iter().any(is_ogg) || alts_playable.get(&alt_key(a)).copied().unwrap_or(false));
    Some(vec![
        id,
        t.name().to_string(),
        t.artist.first().map(|a| a.name().to_string()).unwrap_or_default(),
        t.album.name().to_string(),
        t.duration().to_string(),
        cover_of(&t.album.cover_group.image),
        if playable { "1" } else { "0" }.to_string(),
    ])
}

// ---- real library ----

async fn list_real(s: &Session, key: &str) -> Result<Vec<Vec<String>>, Error> {
    match key {
        "recent" => recent::list(s).await,
        "playlists" => {
            let b = s.spclient().get_rootlist(0, Some(ROOTLIST)).await?;
            let r = SelectedListContent::parse_from_bytes(&b)?;
            if r.length() as usize > ROOTLIST {
                log::warn!("the account has {} playlists and folders; the first {ROOTLIST} are listed", r.length());
            }
            let mut records = playlist_records(&r);
            first_song_covers(s, &mut records).await;
            Ok(records)
        }
        "liked" => {
            let (liked, _) = split_collection(&collection(s).await?);
            track_records(s, &liked).await
        }
        "likes" => {
            let (liked, _) = split_collection(&collection(s).await?);
            Ok(liked.into_iter().map(|id| vec![id]).collect())
        }
        "albums" => {
            let (_, albums) = split_collection(&collection(s).await?);
            album_records(s, &albums).await
        }
        _ => {
            if let Some(id) = key.strip_prefix("playlist:").or_else(|| key.strip_prefix("mix:")) {
                playlist_tracks(s, id).await
            } else if let Some(id) = key.strip_prefix("radio:") {
                let uri = SpotifyUri::from_uri(&format!("spotify:track:{id}"))?;
                let reply = s.spclient().get_radio_for_track(&uri).await?;
                let radio = radio_playlist(&reply).ok_or_else(|| Error::unavailable("no radio for this song"))?;
                playlist_tracks(s, &radio).await
            } else if let Some(id) = key.strip_prefix("artist:") {
                recent::top_tracks(s, id).await
            } else if let Some(id) = key.strip_prefix("album:") {
                let uri = SpotifyUri::from_uri(&format!("spotify:album:{id}"))?;
                let al = Album::get(s, &uri).await?;
                let ids: Vec<String> = al.tracks().filter(|u| matches!(u, SpotifyUri::Track { .. })).map(|u| u.to_id()).collect();
                track_records(s, &ids).await
            } else {
                Err(Error::invalid_argument("list key"))
            }
        }
    }
}

/// A playlist's songs (`id`: its base62 id), in its order.
async fn playlist_tracks(s: &Session, id: &str) -> Result<Vec<Vec<String>>, Error> {
    let uri = SpotifyUri::from_uri(&format!("spotify:playlist:{id}"))?;
    let pl = Playlist::get(s, &uri).await?;
    let ids: Vec<String> = pl.tracks().filter(|u| matches!(u, SpotifyUri::Track { .. })).map(|u| u.to_id()).collect();
    track_records(s, &ids).await
}

/// The id of the radio playlist in an inspiredby-mix reply (`{"mediaItems": [{"uri": "spotify:playlist:<id>"}]}`):
/// the first playlist it names; None when it names none.
fn radio_playlist(reply: &[u8]) -> Option<String> {
    let v: serde_json::Value = serde_json::from_slice(reply).ok()?;
    v["mediaItems"]
        .as_array()?
        .iter()
        .filter_map(|m| m["uri"].as_str()?.strip_prefix("spotify:playlist:"))
        .find(|id| valid_id(id))
        .map(str::to_owned)
}

/// A playlist without a picture of its own gets its first song's cover, as when it is opened: the playlists are
/// fetched together, then their first songs in one request. One that fails keeps no cover.
async fn first_song_covers(s: &Session, records: &mut [Vec<String>]) {
    let want: Vec<usize> = (0..records.len()).filter(|&i| records[i][4].is_empty() && records[i][2] != "0").collect();
    if want.is_empty() {
        return;
    }
    let ids: Vec<String> = want.iter().map(|&i| records[i][0].clone()).collect();
    let firsts = futures_util::future::join_all(ids.iter().map(|id| async move {
        let uri = SpotifyUri::from_uri(&format!("spotify:playlist:{id}")).ok()?;
        let pl = Playlist::get(s, &uri).await.ok()?;
        let first = pl.tracks().find(|u| matches!(u, SpotifyUri::Track { .. })).map(|u| u.to_id());
        first
    }))
    .await;
    let uris: Vec<String> = firsts.iter().flatten().map(|id| format!("spotify:track:{id}")).collect();
    let tracks: Vec<Track> = match extended(s, ExtensionKind::TRACK_V4, &uris).await {
        Ok(t) => t,
        Err(e) => {
            log::warn!("playlists' first songs: {e}");
            return;
        }
    };
    let covers: HashMap<String, String> = tracks
        .iter()
        .filter_map(|t| Some((SpotifyId::from_raw(t.gid()).ok()?.to_base62(), cover_of(&t.album.cover_group.image))))
        .collect();
    for (&i, first) in want.iter().zip(&firsts) {
        if let Some(c) = first.as_ref().and_then(|id| covers.get(id)) {
            records[i][4] = c.clone();
        }
    }
}

/// The headers of a collection-v2 request: its protobuf both ways.
fn collection_headers() -> http::HeaderMap {
    use http::{header, HeaderMap, HeaderValue};
    const TYPE: &str = "application/vnd.collection-v2.spotify.proto";
    let mut h = HeaderMap::new();
    h.insert(header::CONTENT_TYPE, HeaderValue::from_static(TYPE));
    h.insert(header::ACCEPT, HeaderValue::from_static(TYPE));
    h
}

/// Every item of the user's `collection` set, page by page.
async fn collection(s: &Session) -> Result<Vec<CollectionItem>, Error> {
    let mut all = Vec::new();
    let mut token = String::new();
    loop {
        let req = PageRequest { username: s.username(), set: "collection".into(), pagination_token: token.clone(), limit: PAGE, ..Default::default() };
        let body = s.spclient().request(&http::Method::POST, "/collection/v2/paging", Some(collection_headers()), Some(&req.write_to_bytes()?)).await?;
        let page = PageResponse::parse_from_bytes(&body)?;
        all.extend(page.items);
        if page.next_page_token.is_empty() {
            return Ok(all);
        }
        token = page.next_page_token;
    }
}

/// The write that adds a song to the `collection` set (Liked Songs) or marks it removed, as Spotify's own apps do.
fn like_request(user: String, id: &str, on: bool, now_s: i32, update_id: String) -> WriteRequest {
    let item = CollectionItem { uri: format!("spotify:track:{id}"), added_at: if on { now_s } else { 0 }, is_removed: !on, ..Default::default() };
    WriteRequest { username: user, set: "collection".into(), items: vec![item], client_update_id: update_id, ..Default::default() }
}

async fn write_like(s: &Session, id: &str, on: bool) -> Result<(), Error> {
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    let mut nonce = [0u8; 8];
    let _ = getrandom::getrandom(&mut nonce);
    let req = like_request(s.username(), id, on, now.as_secs() as i32, hex(&nonce));
    s.spclient().request(&http::Method::POST, "/collection/v2/write", Some(collection_headers()), Some(&req.write_to_bytes()?)).await?;
    Ok(())
}

/// Extended metadata of `uris` (`kind`: TRACK_V4 / ALBUM_V4), in requests of BATCH; the messages in no particular
/// order. Callers pass one batch at a time (and drop its messages before the next), so a list of thousands of songs
/// never holds more than a batch's messages.
async fn extended<M: Message>(s: &Session, kind: ExtensionKind, uris: &[String]) -> Result<Vec<M>, Error> {
    let mut out = Vec::new();
    for chunk in uris.chunks(BATCH) {
        let req = BatchedEntityRequest {
            entity_request: chunk
                .iter()
                .map(|u| EntityRequest {
                    entity_uri: u.clone(),
                    query: vec![ExtensionQuery { extension_kind: kind.into(), ..Default::default() }],
                    ..Default::default()
                })
                .collect(),
            ..Default::default()
        };
        let res = s.spclient().get_extended_metadata(req).await?;
        for arr in &res.extended_metadata {
            for d in &arr.extension_data {
                if let Some(any) = d.extension_data.as_ref() {
                    if let Ok(m) = M::parse_from_bytes(&any.value) {
                        out.push(m);
                    }
                }
            }
        }
    }
    Ok(out)
}

/// The records of `ids` in the order given, built one batch at a time: `batch` turns a batch's ids into its
/// records by id (its metadata dropped when it returns); only the records are kept. An id given twice is listed
/// twice; ids Spotify has no metadata for are left out.
async fn in_batches<'a, F, Fut>(ids: &'a [String], batch: F) -> Result<Vec<Vec<String>>, Error>
where
    F: Fn(&'a [String]) -> Fut,
    Fut: std::future::Future<Output = Result<HashMap<String, Vec<String>>, Error>>,
{
    let mut out = Vec::with_capacity(ids.len());
    for chunk in ids.chunks(BATCH) {
        let by_id = batch(chunk).await?;
        out.extend(chunk.iter().filter_map(|i| by_id.get(i).cloned()));
    }
    Ok(out)
}

/// LIST records for track ids, in the order given; tracks Spotify has no metadata for are left out.
async fn track_records(s: &Session, ids: &[String]) -> Result<Vec<Vec<String>>, Error> {
    in_batches(ids, |chunk| track_batch(s, chunk)).await
}

/// One batch of tracks' records, by id.
async fn track_batch(s: &Session, ids: &[String]) -> Result<HashMap<String, Vec<String>>, Error> {
    let uris: Vec<String> = ids.iter().map(|i| format!("spotify:track:{i}")).collect();
    let tracks: Vec<Track> = extended(s, ExtensionKind::TRACK_V4, &uris).await?;
    // Tracks with no files of their own but alternatives: one more request for the alternatives' files.
    let mut alt_uris = Vec::new();
    for t in tracks.iter().filter(|t| !t.file.iter().any(is_ogg)) {
        for a in t.alternative.iter().filter(|a| !a.file.iter().any(is_ogg)) {
            if let Ok(id) = SpotifyId::from_raw(a.gid()) {
                alt_uris.push(format!("spotify:track:{}", id.to_base62()));
            }
        }
    }
    let mut alts_playable = HashMap::new();
    if !alt_uris.is_empty() {
        for a in extended::<Track>(s, ExtensionKind::TRACK_V4, &alt_uris).await? {
            alts_playable.insert(alt_key(&a), a.file.iter().any(is_ogg));
        }
    }
    let mut by_id = HashMap::with_capacity(tracks.len());
    for t in &tracks {
        if let Some(r) = track_record(t, &alts_playable) {
            by_id.insert(r[0].clone(), r);
        }
    }
    Ok(by_id)
}

/// LIST `albums` records for album ids, in the order given.
async fn album_records(s: &Session, ids: &[String]) -> Result<Vec<Vec<String>>, Error> {
    in_batches(ids, |chunk| album_batch(s, chunk)).await
}

/// One batch of albums' records, by id.
async fn album_batch(s: &Session, ids: &[String]) -> Result<HashMap<String, Vec<String>>, Error> {
    let uris: Vec<String> = ids.iter().map(|i| format!("spotify:album:{i}")).collect();
    let albums: Vec<librespot_protocol::metadata::Album> = extended(s, ExtensionKind::ALBUM_V4, &uris).await?;
    let mut by_id = HashMap::with_capacity(albums.len());
    for a in &albums {
        let Ok(id) = SpotifyId::from_raw(a.gid()) else { continue };
        let id = id.to_base62();
        let cover = if a.cover_group.image.is_empty() { cover_of(&a.cover) } else { cover_of(&a.cover_group.image) };
        let artist = a.artist.first().map(|x| x.name().to_string()).unwrap_or_default();
        by_id.insert(id.clone(), vec![id, a.name().to_string(), artist, cover]);
    }
    Ok(by_id)
}

/// The JPEG for an image id.
async fn cover_real(s: &Session, hex: &str) -> Result<Vec<u8>, Error> {
    let req = Request::builder().uri(format!("https://i.scdn.co/image/{hex}")).body(Bytes::new()).map_err(Error::from)?;
    fetch_cover(s, req).await
}

/// Bound the download too, including when the CDN sends no Content-Length.
pub(super) async fn fetch_cover(s: &Session, req: Request<Bytes>) -> Result<Vec<u8>, Error> {
    let response = s.http_client().request(req).await?;
    let body = Limited::new(response.into_body(), proto::MAX_FRAME);
    let data = body.collect().await.map_err(|e| {
        if e.is::<http_body_util::LengthLimitError>() {
            log::warn!("cover exceeds {} bytes", proto::MAX_FRAME);
            Error::out_of_range("cover too large")
        } else {
            Error::unavailable(e.to_string())
        }
    })?;
    Ok(data.to_bytes().to_vec())
}

// ---- the fake account ----

/// The 40-hex image id of tracks that are on no album of the fake.
const SINGLES_COVER: &str = "c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0c0";

fn fake_track_record(t: &fake::Track) -> Vec<String> {
    let cover = fake::ALBUMS.iter().find(|a| a.title == t.album).map(|a| a.cover).unwrap_or(SINGLES_COVER);
    vec![
        t.id.into(),
        t.title.into(),
        t.artist.into(),
        t.album.into(),
        t.duration_ms.to_string(),
        cover.into(),
        if t.file.is_some() { "1" } else { "0" }.into(),
    ]
}

fn fake_tracks(ids: &[&str]) -> Vec<Vec<String>> {
    ids.iter().filter_map(|i| fake::track(i)).map(fake_track_record).collect()
}

/// The canned LIST answers (`liked`: the liked songs' ids now, newest first); None for a key that names nothing.
fn fake_list(key: &str, liked: &[String]) -> Option<Vec<Vec<String>>> {
    match key {
        "recent" => Some(vec![
            vec![format!("album:{}", fake::ALBUMS[0].id), "Album Vorbis".into(), String::new(), fake::ALBUMS[0].cover.into()],
            vec![format!("playlist:{}", fake::PLAYLISTS[0].id), "Road".into(), String::new(), String::new()],
            vec!["artist:0000000000000000000r01".into(), "Tester".into(), String::new(), String::new()],
        ]),
        "artist:0000000000000000000r01" => Some(fake_tracks(fake::PLAYLISTS[0].tracks)),
        "mixes" => Some(vec![vec![fake::PLAYLISTS[0].id.into(), "Daily Mix 1".into(), "Your Daily Mixes".into(), String::new()]]),
        "playlists" => Some(
            fake::PLAYLISTS
                .iter()
                .filter(|p| !(p.tracks.is_empty() && p.owner == "spotify"))
                .map(|p| vec![p.id.into(), p.name.into(), p.tracks.len().to_string(), p.owner.into(), String::new()])
                .collect(),
        ),
        "albums" => Some(fake::ALBUMS.iter().map(|a| vec![a.id.into(), a.title.into(), a.artist.into(), a.cover.into()]).collect()),
        "liked" => Some(fake_tracks(&liked.iter().map(String::as_str).collect::<Vec<_>>())),
        "likes" => Some(liked.iter().map(|id| vec![id.clone()]).collect()),
        _ => {
            if let Some(id) = key.strip_prefix("playlist:").or_else(|| key.strip_prefix("mix:")) {
                fake::PLAYLISTS.iter().find(|p| p.id == id).map(|p| fake_tracks(p.tracks))
            } else if let Some(id) = key.strip_prefix("album:") {
                fake::ALBUMS.iter().find(|a| a.id == id).map(|a| fake_tracks(a.tracks))
            } else if let Some(id) = key.strip_prefix("radio:") {
                // The song first, as Spotify's radios start, then every other song.
                let seed = fake::track(id)?;
                let others = fake::TRACKS.iter().filter(|t| t.id != seed.id).map(|t| t.id);
                Some(fake_tracks(&std::iter::once(seed.id).chain(others).collect::<Vec<_>>()))
            } else {
                None
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use librespot_protocol::metadata::{audio_file::Format, AudioFile, Track};
    use librespot_protocol::playlist4_external::{Item, ListAttributes, MetaItem, SelectedListContent};
    use librespot_protocol::collection2v2::CollectionItem;

    /// A cover's fetch refused on its certificate's dates (inside librespot's error, as hyper's connector gives it)
    /// is the clock's; any other connect failure stays offline.
    #[test]
    fn map_err_certificate_dates_are_the_clock() {
        use tokio_rustls::rustls;
        let tls = |c| std::io::Error::new(std::io::ErrorKind::InvalidData, rustls::Error::InvalidCertificate(c));
        let e = Error::new(ErrorKind::Unavailable, tls(rustls::CertificateError::NotValidYet));
        assert_eq!(map_err(&e).0, ErrCode::Clock);
        let e = Error::new(ErrorKind::Unavailable, tls(rustls::CertificateError::Expired));
        assert_eq!(map_err(&e).0, ErrCode::Clock);
        let e = Error::new(ErrorKind::Unavailable, tls(rustls::CertificateError::UnknownIssuer));
        assert_eq!(map_err(&e).0, ErrCode::Offline);
        let e = Error::new(ErrorKind::Unavailable, std::io::Error::other("connection refused"));
        assert_eq!(map_err(&e).0, ErrCode::Offline);
    }

    fn item(uri: &str) -> Item {
        Item { uri: Some(uri.to_string()), ..Default::default() }
    }

    fn meta(name: &str, len: i32, owner: &str, picture: &[u8]) -> MetaItem {
        MetaItem {
            length: Some(len),
            owner_username: Some(owner.to_string()),
            attributes: Some(ListAttributes {
                name: Some(name.to_string()),
                picture: if picture.is_empty() { None } else { Some(picture.to_vec()) },
                ..Default::default()
            })
            .into(),
            ..Default::default()
        }
    }

    #[test]
    fn rootlist_records() {
        let mut r = SelectedListContent::default();
        let rows = [
            ("spotify:start-group:abc:Folder", MetaItem::default()),
            ("spotify:playlist:37i9dQZF1DXcBWIGoYBM5M", meta("Road", 12, "tester", &[0xab; 20])),
            ("spotify:playlist:37i9dQZF1DX0000000000A", meta("DJ", 0, "spotify", &[])),
            ("spotify:end-group:abc", MetaItem::default()),
            ("spotify:playlist:37i9dQZF1DX0000000000B", meta("Quiet", 3, "someone", &[])),
        ];
        for (u, m) in rows {
            r.contents.mut_or_insert_default().items.push(item(u));
            r.contents.mut_or_insert_default().meta_items.push(m);
        }
        let got = playlist_records(&r);
        assert_eq!(got.len(), 2);
        assert_eq!(got[0], ["37i9dQZF1DXcBWIGoYBM5M", "Road", "12", "tester", &"ab".repeat(20)]);
        assert_eq!(got[1], ["37i9dQZF1DX0000000000B", "Quiet", "3", "someone", ""]);
    }

    #[test]
    fn picture_ids() {
        use librespot_protocol::playlist4_external::PictureSize;
        let sized = |name: &str, url: &str| PictureSize { target_name: Some(name.into()), url: Some(url.into()), ..Default::default() };
        let mut a = ListAttributes { picture: Some(vec![0xab; 20]), ..Default::default() };
        assert_eq!(picture_id(&a), "ab".repeat(20));
        // Spotify's own playlists: the default size's URL on i.scdn.co.
        a.picture = None;
        a.picture_size = vec![
            sized("small", "https://i.scdn.co/image/ab67706f0000000184a101693402dd11370da5cb"),
            sized("default", "https://i.scdn.co/image/AB67706F0000000284A101693402DD11370DA5CB"),
        ];
        assert_eq!(picture_id(&a), "ab67706f0000000284a101693402dd11370da5cb");
        // Another server, or nothing: no id.
        a.picture_size = vec![sized("default", "https://lexicon-assets.spotifycdn.com/DJ-Beta-CoverArt-300.jpg")];
        assert_eq!(picture_id(&a), "");
        a.picture_size.clear();
        assert_eq!(picture_id(&a), "");
    }

    fn coll(uri: &str, added: i32, removed: bool) -> CollectionItem {
        CollectionItem { uri: uri.to_string(), added_at: added, is_removed: removed, ..Default::default() }
    }

    #[test]
    fn collection_split() {
        let items = vec![
            coll("spotify:track:0000000000000000000t01", 100, false),
            coll("spotify:album:0000000000000000000a01", 300, false),
            coll("spotify:track:0000000000000000000t02", 400, false),
            coll("spotify:track:0000000000000000000t03", 500, true),
            coll("spotify:artist:0000000000000000000r01", 450, false),
            coll("spotify:album:0000000000000000000a02", 200, false),
        ];
        let (liked, albums) = split_collection(&items);
        assert_eq!(liked, ["0000000000000000000t02", "0000000000000000000t01"]);
        assert_eq!(albums, ["0000000000000000000a01", "0000000000000000000a02"]);
    }

    fn file(f: Format) -> AudioFile {
        AudioFile { file_id: Some(vec![1; 20]), format: Some(f.into()), ..Default::default() }
    }

    fn track(gid: u8, files: Vec<AudioFile>, alts: Vec<Track>) -> Track {
        let mut t = Track { gid: Some(vec![gid; 16]), name: Some("Song".into()), duration: Some(2500), file: files, alternative: alts, ..Default::default() };
        t.artist.push(librespot_protocol::metadata::Artist { name: Some("Band".into()), ..Default::default() });
        let a = t.album.mut_or_insert_default();
        a.name = Some("Disc".into());
        let mut img = librespot_protocol::metadata::Image::default();
        img.file_id = Some(vec![0xcd; 20]);
        img.size = Some(librespot_protocol::metadata::image::Size::DEFAULT.into());
        a.cover_group.mut_or_insert_default().image.push(img);
        t
    }

    #[test]
    fn track_record_relinked() {
        let alt = track(2, vec![], vec![]);
        let alt_id = alt_key(&alt);
        // No files of its own, an alternative that has files (known from the second request): playable.
        let t = track(1, vec![], vec![alt.clone()]);
        let mut have = HashMap::new();
        have.insert(alt_id.clone(), true);
        let rec = track_record(&t, &have).unwrap();
        assert_eq!(rec[1..], ["Song", "Band", "Disc", "2500", &"cd".repeat(20), "1"]);
        assert_eq!(rec[0].len(), 22);
        // An alternative that has no files: not playable.
        have.insert(alt_id, false);
        assert_eq!(track_record(&t, &have).unwrap()[6], "0");
        // No alternative at all.
        assert_eq!(track_record(&track(1, vec![], vec![]), &HashMap::new()).unwrap()[6], "0");
        // Its own Ogg file; an AAC-only track is not.
        assert_eq!(track_record(&track(1, vec![file(Format::OGG_VORBIS_160)], vec![]), &HashMap::new()).unwrap()[6], "1");
        assert_eq!(track_record(&track(1, vec![file(Format::AAC_48)], vec![]), &HashMap::new()).unwrap()[6], "0");
    }

    #[tokio::test]
    async fn records_built_a_batch_at_a_time() {
        // 450 ids with a repeat across batches and one Spotify has nothing for: batches of at most 200, the order
        // kept, the repeat listed twice, the unknown one left out.
        let mut ids: Vec<String> = (0..450).map(|i| format!("id{i}")).collect();
        ids[300] = "id5".into();
        ids[449] = "unknown".into();
        let sizes = std::sync::Mutex::new(Vec::new());
        let got = in_batches(&ids, |chunk| {
            sizes.lock().unwrap().push(chunk.len());
            let m: HashMap<String, Vec<String>> =
                chunk.iter().filter(|i| *i != "unknown").map(|i| (i.clone(), vec![i.clone(), "t".into()])).collect();
            async move { Ok(m) }
        })
        .await
        .unwrap();
        assert_eq!(*sizes.lock().unwrap(), [200, 200, 50]);
        let want: Vec<&String> = ids.iter().filter(|i| *i != "unknown").collect();
        assert_eq!(got.iter().map(|r| &r[0]).collect::<Vec<_>>(), want);
        assert_eq!(got.iter().filter(|r| r[0] == "id5").count(), 2);
    }

    #[test]
    fn list_keys_validated() {
        for k in ["mixes", "mix:0000000000000000000p01", "playlists", "albums", "liked", "likes", "playlist:0000000000000000000p01", "album:37i9dQZF1DXcBWIGoYBM5M", "radio:0000000000000000000t01"] {
            assert!(valid_key(k), "{k}");
        }
        for k in ["", "nope", "mix:short", "playlist:", "playlist:short", "album:37i9dQZF1DXcBWIGoYBM5!", "track:37i9dQZF1DXcBWIGoYBM5M", "liked:x", "radio:", "radio:short"] {
            assert!(!valid_key(k), "{k}");
        }
    }

    #[test]
    fn invalid_argument_is_bad_request() {
        assert_eq!(map_err(&Error::invalid_argument("x")).0, ErrCode::BadRequest);
        assert_eq!(map_err(&Error::not_found("x")).0, ErrCode::BadRequest);
        assert_eq!(map_err(&Error::unavailable("Response status code: 503")).0, ErrCode::Server);
    }

    #[test]
    fn rate_limit_seconds() {
        assert_eq!(retry_seconds("rate limited for at least another 7 seconds"), "7");
        assert_eq!(retry_seconds("Response status code: 429 Too Many Requests"), "30");
    }

    #[test]
    fn fake_lists() {
        let p = fake_list("playlists", &[]).unwrap();
        assert_eq!(p.len(), 1);
        assert_eq!(&p[0][..4], [crate::spot::fake::PLAYLISTS[0].id, "Road", "3", "tester"]);
        let a = fake_list(&format!("album:{}", crate::spot::fake::ALBUMS[0].id), &[]).unwrap();
        assert_eq!(a.len(), 3);
        assert!(a.iter().all(|r| r[6] == "1"));
        assert_eq!(a[0][1], "Album One");
        let liked: Vec<String> = crate::spot::fake::LIKED.iter().map(|s| s.to_string()).collect();
        let l = fake_list("liked", &liked).unwrap();
        assert_eq!(l.iter().map(|r| r[6].as_str()).collect::<Vec<_>>(), ["1", "1", "1", "0"]);
        let ids = fake_list("likes", &liked[..2]).unwrap();
        assert_eq!(ids, [vec![liked[0].clone()], vec![liked[1].clone()]]);
        assert!(fake_list("playlist:nope", &[]).is_none());
        let r = fake_list("radio:0000000000000000000t03", &[]).unwrap();
        assert_eq!(r.len(), crate::spot::fake::TRACKS.len());
        assert_eq!(r[0][1], "Album Two");
        assert!(fake_list("radio:0000000000000000000t99", &[]).is_none());
    }

    #[test]
    fn like_frames() {
        let id = "0000000000000000000t01";
        assert_eq!(like_fields(format!("{id}\x1f1").as_bytes()), Some((id.to_string(), true)));
        assert_eq!(like_fields(format!("{id}\x1f0").as_bytes()), Some((id.to_string(), false)));
        for bad in [format!("{id}"), format!("{id}\x1f2"), format!("{id}\x1f1\x1fx"), "short\x1f1".to_string(), String::new()] {
            assert_eq!(like_fields(bad.as_bytes()), None, "{bad:?}");
        }
    }

    #[test]
    fn like_writes() {
        let w = like_request("ada".into(), "0000000000000000000t01", true, 1700000000, "ab".into());
        assert_eq!((w.username.as_str(), w.set.as_str(), w.client_update_id.as_str()), ("ada", "collection", "ab"));
        assert_eq!(w.items.len(), 1);
        assert_eq!(w.items[0].uri, "spotify:track:0000000000000000000t01");
        assert_eq!((w.items[0].added_at, w.items[0].is_removed), (1700000000, false));
        let w = like_request("ada".into(), "0000000000000000000t01", false, 1700000000, "ab".into());
        assert_eq!((w.items[0].added_at, w.items[0].is_removed), (0, true));
    }

    #[test]
    fn fake_likes_follow() {
        let st = crate::spot::fake_account::State::default();
        assert_eq!(st.liked(), crate::spot::fake::LIKED);
        st.set_liked("0000000000000000000t02", true);
        st.set_liked("0000000000000000000t01", false);
        assert_eq!(st.liked(), ["0000000000000000000t02", "0000000000000000000t03", "0000000000000000000t05", "0000000000000000000t06"]);
    }

    #[test]
    fn radio_playlist_ids() {
        let id = "37i9dQZF1E4yrYiQJfy370";
        let reply = format!(r#"{{"total":2,"mediaItems":[{{"uri":"spotify:station:x"}},{{"uri":"spotify:playlist:{id}"}},{{"uri":"spotify:playlist:0000000000000000000p01"}}]}}"#);
        assert_eq!(radio_playlist(reply.as_bytes()).as_deref(), Some(id));
        for bad in [r#"{"mediaItems":[]}"#, r#"{"mediaItems":[{"uri":"spotify:playlist:short"}]}"#, "{}", "", "not json"] {
            assert_eq!(radio_playlist(bad.as_bytes()), None, "{bad}");
        }
    }
}
