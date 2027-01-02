//! LIST, COVER, LIKE, SAVE_ALBUM, PL_EDIT and PL_CREATE from the app channel: the account's library over Spotify's internal
//! spclient API. `list(ctx, f)` / `cover(ctx, f)` / `like(ctx, f)` / `pl_edit(ctx, f)` / `pl_create(ctx, f)` are
//! called by app.rs on the main thread and answer from a spawned task.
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
    playlist4_external::{
        op::Kind, source_info::Client, Add, ChangeInfo, CreateListReply, Delta, Item, ItemAttributes, ListAttributes,
        ListAttributesPartialState, ListChanges, MetaItem, Op, OpList, Rem, SelectedListContent, SourceInfo, UpdateListAttributes,
    },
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
/// SAVE_ALBUM: the same for an album id and the saved albums.
pub fn like(ctx: &Arc<Ctx>, f: Frame) {
    let c = ctx.clone();
    tokio::spawn(async move {
        let reply = match do_like(&c, &f.payload, f.ty).await {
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

async fn do_like(ctx: &Arc<Ctx>, payload: &[u8], ty: u8) -> Result<(), Failure> {
    let album = ty == proto::Type::SaveAlbum as u8;
    let follow = ty == proto::Type::Follow as u8;
    if let Some(t) = &ctx.tidal {
        if follow {
            return crate::tidal::library::follow(t, &ctx.sessions, payload).await;
        }
        if album {
            return Err((ErrCode::BadRequest, "bad request".into()));
        }
        return crate::tidal::library::like(t, &ctx.sessions, payload).await;
    }
    let Some((id, on)) = like_fields(payload) else {
        return Err((ErrCode::BadRequest, "bad request".into()));
    };
    if ctx.fake.is_some() {
        fake_account::check(ctx).map_err(|c| (c, String::new()))?;
        if follow {
            tokio::time::sleep(std::time::Duration::from_millis(300)).await;
            if ctx.fake_account.failing("follow") {
                return Err((ErrCode::Server, "follow-fail".into()));
            }
            ctx.fake_account.follow(&id, on);
            return Ok(());
        }
        if album {
            tokio::time::sleep(std::time::Duration::from_millis(300)).await;
            if ctx.fake_account.failing("save-album") {
                return Err((ErrCode::Server, "save-album-fail".into()));
            }
            let a = fake::ALBUMS.iter().find(|a| a.id == id).ok_or((ErrCode::BadRequest, "no such album".into()))?;
            ctx.fake_account.save_album(a, on);
            return Ok(());
        }
        if ctx.fake_account.failing("like") {
            return Err((ErrCode::Server, "like-fail".into()));
        }
        fake::track(&id).ok_or((ErrCode::BadRequest, "no such song".into()))?;
        ctx.fake_account.set_liked(&id, on);
        return Ok(());
    }
    ctx.sessions.recheck();
    let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
    write_like(&s, &id, if follow { "artist" } else if album { "album" } else { "track" }, on).await.map_err(|e| map_err(&e))
}

/// PL_EDIT `<playlist id> FS <track id> FS 1|0`: the song is added to the end of the playlist (1) or taken out of it,
/// every place it has (0). OK with no payload.
pub fn pl_edit(ctx: &Arc<Ctx>, f: Frame) {
    let c = ctx.clone();
    tokio::spawn(async move {
        let reply = match do_pl_edit(&c, &f.payload).await {
            Ok(()) => proto::ok(f.id, Vec::new()),
            Err((code, msg)) => proto::err(f.id, code.as_str(), &msg),
        };
        let _ = c.app_out.send(reply);
    });
}

/// The fields of a PL_EDIT: the playlist's id, the song's and whether it is added; None when they are not that.
fn pl_edit_fields(payload: &[u8]) -> Option<(String, String, bool)> {
    match proto::fields(payload).as_slice() {
        [pl, id, add @ ("1" | "0")] if valid_id(pl) && valid_id(id) => Some((pl.to_string(), id.to_string(), *add == "1")),
        _ => None,
    }
}

async fn do_pl_edit(ctx: &Arc<Ctx>, payload: &[u8]) -> Result<(), Failure> {
    if let Some(t) = &ctx.tidal {
        return crate::tidal::library::pl_edit(t, &ctx.sessions, payload).await;
    }
    let Some((pl, id, add)) = pl_edit_fields(payload) else {
        return Err((ErrCode::BadRequest, "bad request".into()));
    };
    if ctx.fake.is_some() {
        fake_account::check(ctx).map_err(|c| (c, String::new()))?;
        // As long as a real write takes, so the app's change before the answer can be seen.
        let ms = if ctx.fake_account.slow("edit") { 4000 } else { 300 };
        tokio::time::sleep(std::time::Duration::from_millis(ms)).await;
        if ctx.fake_account.failing("edit") {
            return Err((ErrCode::Server, "edit-fail".into()));
        }
        fake::track(&id).ok_or((ErrCode::BadRequest, "no such song".into()))?;
        if !ctx.fake_account.owns(&pl) || !ctx.fake_account.edit_playlist(&pl, &id, add) {
            return Err((ErrCode::Server, "not editable".into()));
        }
        return Ok(());
    }
    ctx.sessions.recheck();
    let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
    write_playlist(&s, &pl, &id, add).await.map_err(|e| map_err(&e))
}

/// The longest playlist name PL_CREATE takes, in bytes.
const NAME_MAX: usize = 200;

/// PL_CREATE `<name> FS <track id>`: a new playlist of the account's, first in its list, holding the song. OK
/// `<playlist id> FS <name>`.
pub fn pl_create(ctx: &Arc<Ctx>, f: Frame) {
    let c = ctx.clone();
    tokio::spawn(async move {
        let reply = match do_pl_create(&c, &f.payload).await {
            Ok((id, name)) => proto::ok(f.id, proto::join_fields(&[id.as_str(), name.as_str()])),
            Err((code, msg)) => proto::err(f.id, code.as_str(), &msg),
        };
        let _ = c.app_out.send(reply);
    });
}

/// The fields of a PL_CREATE: the name (trimmed; not empty, at most NAME_MAX bytes) and the song's id (one `valid`
/// takes: the service's).
fn pl_create_fields(payload: &[u8], valid: fn(&str) -> bool) -> Option<(String, String)> {
    match proto::fields(payload).as_slice() {
        [name, id] if valid(id) => {
            let name = name.trim();
            (!name.is_empty() && name.len() <= NAME_MAX && !name.chars().any(char::is_control)).then(|| (name.to_string(), id.to_string()))
        }
        _ => None,
    }
}

async fn do_pl_create(ctx: &Arc<Ctx>, payload: &[u8]) -> Result<(String, String), Failure> {
    let valid = if ctx.tidal.is_some() { crate::tidal::valid_id } else { valid_id };
    let Some((name, id)) = pl_create_fields(payload, valid) else {
        return Err((ErrCode::BadRequest, "bad request".into()));
    };
    if let Some(t) = &ctx.tidal {
        return Ok((crate::tidal::library::pl_create(t, &ctx.sessions, &name, &id).await?, name));
    }
    if ctx.fake.is_some() {
        fake_account::check(ctx).map_err(|c| (c, String::new()))?;
        let ms = if ctx.fake_account.slow("edit") { 4000 } else { 300 };
        tokio::time::sleep(std::time::Duration::from_millis(ms)).await;
        if ctx.fake_account.failing("edit") {
            return Err((ErrCode::Server, "create-fail".into()));
        }
        fake::track(&id).ok_or((ErrCode::BadRequest, "no such song".into()))?;
        return Ok((ctx.fake_account.create_playlist(&name, &id), name));
    }
    ctx.sessions.recheck();
    let s = ctx.sessions.session().await.map_err(|c| (c, String::new()))?;
    let pl = create_playlist(&s, &name, &id).await.map_err(|e| map_err(&e))?;
    Ok((pl, name))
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
/// record, newest first), for the hearts. `search:` has the text to look for.
fn valid_key(key: &str) -> bool {
    match key.split_once(':') {
        Some(("search", text)) => !text.trim().is_empty(),
        None => matches!(key, "playlists" | "artists" | "albums" | "liked" | "likes" | "mixes" | "recent"),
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
        if ctx.fake_account.limited(key) {
            return Err((ErrCode::RateLimited, "3".into()));
        }
        let rows = fake_list(key, &ctx.fake_account);
        if ctx.fake_account.slow(key) {
            tokio::time::sleep(std::time::Duration::from_secs(4)).await;
        }
        return rows.ok_or((ErrCode::BadRequest, "unknown list".into()));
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
        // Host checks count these (koto logs only a COVER that fails).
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

/// The playlists of a decorated rootlist, in account order, folders flattened, empty spotify-owned ones left out:
/// id, name, count, owner, picture id, and "1" when the account (`user`) can add songs to it, else "0".
fn playlist_records(r: &SelectedListContent, user: &str) -> Vec<Vec<String>> {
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
            if editable(&m, user) { "1" } else { "0" }.into(),
        ]);
    }
    out
}

/// Whether the account (`user`) can change a playlist's songs: as its capabilities say; without them, its own and
/// collaborative ones.
fn editable(m: &MetaItem, user: &str) -> bool {
    match m.capabilities.as_ref() {
        Some(c) if c.has_can_edit_items() => c.can_edit_items(),
        _ => m.owner_username() == user || m.attributes.collaborative(),
    }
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
        SpotifyId::from_raw(t.album.gid()).map(|id| id.to_base62()).unwrap_or_default(),
        t.artist.first().and_then(|a| SpotifyId::from_raw(a.gid()).ok()).map(|id| id.to_base62()).unwrap_or_default(),
    ])
}

// ---- real library ----

async fn list_real(s: &Session, key: &str) -> Result<Vec<Vec<String>>, Error> {
    match key {
        "recent" => recent::list(s).await,
        "artists" => {
            let mut items = collection(s, "artist").await?;
            items.sort_by_key(|i| std::cmp::Reverse(i.added_at));
            let ids: Vec<_> = items.iter().filter(|i| !i.is_removed)
                .filter_map(|i| i.uri.strip_prefix("spotify:artist:").map(str::to_owned)).collect();
            recent::artists(s, &ids).await
        }
        "playlists" => {
            let b = s.spclient().get_rootlist(0, Some(ROOTLIST)).await?;
            let r = SelectedListContent::parse_from_bytes(&b)?;
            if r.length() as usize > ROOTLIST {
                log::warn!("the account has {} playlists and folders; the first {ROOTLIST} are listed", r.length());
            }
            let mut records = playlist_records(&r, &s.username());
            first_song_covers(s, &mut records).await;
            Ok(records)
        }
        "liked" => {
            let (liked, _) = split_collection(&collection(s, "collection").await?);
            track_records(s, &liked).await
        }
        "likes" => {
            let (liked, _) = split_collection(&collection(s, "collection").await?);
            Ok(liked.into_iter().map(|id| vec![id]).collect())
        }
        "albums" => {
            let (_, albums) = split_collection(&collection(s, "collection").await?);
            album_records(s, &albums).await
        }
        _ => {
            if let Some(text) = key.strip_prefix("search:") {
                super::search::list(s, text.trim()).await
            } else if let Some(id) = key.strip_prefix("playlist:").or_else(|| key.strip_prefix("mix:")) {
                playlist_tracks(s, id).await
            } else if let Some(id) = key.strip_prefix("radio:") {
                let uri = SpotifyUri::from_uri(&format!("spotify:track:{id}"))?;
                let reply = s.spclient().get_radio_for_track(&uri).await?;
                let radio = radio_playlist(&reply).ok_or_else(|| Error::unavailable("no radio for this song"))?;
                playlist_tracks(s, &radio).await
            } else if let Some(id) = key.strip_prefix("artist:") {
                recent::profile(s, id).await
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
async fn collection(s: &Session, set: &str) -> Result<Vec<CollectionItem>, Error> {
    let mut all = Vec::new();
    let mut token = String::new();
    loop {
        let req = PageRequest { username: s.username(), set: set.into(), pagination_token: token.clone(), limit: PAGE, ..Default::default() };
        let body = s.spclient().request(&http::Method::POST, "/collection/v2/paging", Some(collection_headers()), Some(&req.write_to_bytes()?)).await?;
        let page = PageResponse::parse_from_bytes(&body)?;
        all.extend(page.items);
        if page.next_page_token.is_empty() {
            return Ok(all);
        }
        token = page.next_page_token;
    }
}

/// The write that adds a song or album to the `collection` set or marks it removed, as Spotify's own apps do.
fn like_request(user: String, id: &str, kind: &str, on: bool, now_s: i32, update_id: String) -> WriteRequest {
    let set = if kind == "artist" { "artist" } else { "collection" };
    let item = CollectionItem { uri: format!("spotify:{kind}:{id}"), added_at: if on { now_s } else { 0 }, is_removed: !on, ..Default::default() };
    WriteRequest { username: user, set: set.into(), items: vec![item], client_update_id: update_id, ..Default::default() }
}

async fn write_like(s: &Session, id: &str, kind: &str, on: bool) -> Result<(), Error> {
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
    let mut nonce = [0u8; 8];
    let _ = getrandom::getrandom(&mut nonce);
    let req = like_request(s.username(), id, kind, on, now.as_secs() as i32, hex(&nonce));
    s.spclient().request(&http::Method::POST, "/collection/v2/write", Some(collection_headers()), Some(&req.write_to_bytes()?)).await?;
    Ok(())
}

/// The change that adds a song to the end of a playlist or takes it out (every place, by its URI), on `base` (the
/// playlist's revision), as Spotify's web player sends.
fn playlist_change(base: Vec<u8>, id: &str, add: bool, now_ms: i64) -> ListChanges {
    let mut item = Item { uri: Some(format!("spotify:track:{id}")), ..Default::default() };
    let op = if add {
        item.attributes = Some(ItemAttributes { timestamp: Some(now_ms), ..Default::default() }).into();
        Op { kind: Some(Kind::ADD.into()), add: Some(Add { items: vec![item], add_last: Some(true), ..Default::default() }).into(), ..Default::default() }
    } else {
        Op { kind: Some(Kind::REM.into()), rem: Some(Rem { items: vec![item], items_as_key: Some(true), ..Default::default() }).into(), ..Default::default() }
    };
    changes(base, vec![op])
}

/// The changes made by this app: one delta of `ops` on `base`, from a Spotify client.
fn changes(base: Vec<u8>, ops: Vec<Op>) -> ListChanges {
    let info = ChangeInfo { source: Some(SourceInfo { client: Some(Client::WEBPLAYER.into()), ..Default::default() }).into(), ..Default::default() };
    ListChanges {
        base_revision: Some(base),
        deltas: vec![Delta { ops, info: Some(info).into(), ..Default::default() }],
        want_resulting_revisions: Some(false),
        want_sync_result: Some(false),
        ..Default::default()
    }
}

/// The body that makes a playlist named `name` (POST /playlist/v2/playlist), as Spotify's clients send.
fn create_body(name: &str) -> OpList {
    let attrs = ListAttributes { name: Some(name.to_string()), ..Default::default() };
    let update = UpdateListAttributes { new_attributes: Some(ListAttributesPartialState { values: Some(attrs).into(), ..Default::default() }).into(), ..Default::default() };
    OpList { ops: vec![Op { kind: Some(Kind::UPDATE_LIST_ATTRIBUTES.into()), update_list_attributes: Some(update).into(), ..Default::default() }], ..Default::default() }
}

/// The change that puts a playlist (its id) first in the account's list (the rootlist), on `base`.
fn rootlist_add(base: Vec<u8>, pl: &str, now_ms: i64) -> ListChanges {
    let item = Item {
        uri: Some(format!("spotify:playlist:{pl}")),
        attributes: Some(ItemAttributes { timestamp: Some(now_ms), ..Default::default() }).into(),
        ..Default::default()
    };
    let add = Add { from_index: Some(0), items: vec![item], add_first: Some(true), ..Default::default() };
    changes(base, vec![Op { kind: Some(Kind::ADD.into()), add: Some(add).into(), ..Default::default() }])
}

/// The id of a made playlist, from the reply's `spotify:playlist:<id>`.
fn created_id(r: &CreateListReply) -> Option<String> {
    r.uri().strip_prefix("spotify:playlist:").filter(|id| valid_id(id)).map(str::to_owned)
}

fn now_ms() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_millis() as i64
}

/// Makes the playlist, puts it first in the account's list, then adds the song; its id. A playlist made that could
/// not be put in the list or given the song is not undone (the error says the change failed; the list, read again,
/// shows what there is).
async fn create_playlist(s: &Session, name: &str, track: &str) -> Result<String, Error> {
    let b = s.spclient().request_with_protobuf(&http::Method::POST, "/playlist/v2/playlist", None, &create_body(name)).await?;
    let pl = created_id(&CreateListReply::parse_from_bytes(&b)?).ok_or_else(|| Error::unavailable("no playlist in the reply"))?;
    let root = SelectedListContent::parse_from_bytes(&s.spclient().get_rootlist(0, Some(1)).await?)?.revision().to_vec();
    let path = format!("/playlist/v2/user/{}/rootlist/changes", s.username());
    s.spclient().request_with_protobuf(&http::Method::POST, &path, None, &rootlist_add(root, &pl, now_ms())).await?;
    write_playlist(s, &pl, track, true).await?;
    Ok(pl)
}

/// Adds the song to the playlist or takes it out, on the playlist's revision now.
async fn write_playlist(s: &Session, pl: &str, id: &str, add: bool) -> Result<(), Error> {
    let b = s.spclient().get_playlist(&SpotifyId::from_base62(pl)?).await?;
    let base = SelectedListContent::parse_from_bytes(&b)?.revision().to_vec();
    let req = playlist_change(base, id, add, now_ms());
    s.spclient().request_with_protobuf(&http::Method::POST, &format!("/playlist/v2/playlist/{pl}/changes"), None, &req).await?;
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
pub(super) async fn track_records(s: &Session, ids: &[String]) -> Result<Vec<Vec<String>>, Error> {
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
    let album = fake::ALBUMS.iter().find(|a| a.title == t.album);
    vec![
        t.id.into(),
        t.title.into(),
        t.artist.into(),
        t.album.into(),
        t.duration_ms.to_string(),
        album.map_or(SINGLES_COVER, |a| a.cover).into(),
        if t.file.is_some() { "1" } else { "0" }.into(),
        album.map_or("", |a| a.id).into(),
        fake::ARTISTS[0].0.into(),
    ]
}

fn fake_tracks(ids: &[&str]) -> Vec<Vec<String>> {
    ids.iter().filter_map(|i| fake::track(i)).map(fake_track_record).collect()
}

fn fake_artist(id: &str) -> Option<Vec<String>> {
    let i = fake::ARTISTS.iter().position(|a| a.0 == id)?;
    Some(vec![id.into(), fake::ARTISTS[i].1.into(), String::new(), fake::ALBUMS[i].cover.into()])
}

/// What of the fake's has the text in its name, whatever the case.
fn fake_search(text: &str) -> Vec<Vec<String>> {
    let text = text.trim().to_lowercase();
    let has = |name: &str| name.to_lowercase().contains(&text);
    let mut out = Vec::new();
    proto::section(&mut out, "@artists", "artist:", fake::ARTISTS.iter().filter(|a| has(a.1)).filter_map(|a| fake_artist(a.0)).collect());
    let albums = fake::ALBUMS.iter().filter(|a| has(a.title));
    proto::section(&mut out, "@albums", "album:", albums.map(|a| vec![a.id.into(), a.title.into(), a.artist.into(), a.cover.into()]).collect());
    let lists = fake::PLAYLISTS.iter().filter(|p| has(p.name));
    proto::section(&mut out, "@playlists", "playlist:", lists.map(|p| vec![p.id.into(), p.name.into(), p.owner.into(), String::new()]).collect());
    proto::section(&mut out, "@songs", "", fake::TRACKS.iter().filter(|t| has(t.title)).map(fake_track_record).collect());
    out
}

/// The canned LIST answers, the liked songs and playlists as `st` has them now; None for a key that names nothing.
fn fake_list(key: &str, st: &fake_account::State) -> Option<Vec<Vec<String>>> {
    let liked = st.liked();
    match key {
        "recent" => Some(vec![
            vec![format!("album:{}", fake::ALBUMS[0].id), "Album Vorbis".into(), String::new(), fake::ALBUMS[0].cover.into()],
            vec![format!("playlist:{}", fake::PLAYLISTS[0].id), "Road".into(), String::new(), String::new()],
            vec!["artist:0000000000000000000r01".into(), "Tester".into(), String::new(), String::new()],
        ]),
        "artists" => Some(st.followed().iter().filter_map(|id| fake_artist(id)).collect()),
        _ if key.starts_with("search:") => Some(fake_search(&key[7..])),
        _ if key.starts_with("artist:") => {
            let id = &key[7..];
            let mut info = fake_artist(id)?;
            info[0] = "@profile".into();
            let mut rows = vec![info];
            proto::section(&mut rows, "@popular", "", fake_tracks(fake::PLAYLISTS[0].tracks));
            if id == fake::ARTISTS[0].0 {
                for (tag, a) in ["@albums", "@singles", "@compilations", "@appears"].iter().zip(fake::ALBUMS.iter().cycle()) {
                    proto::section(&mut rows, tag, "album:", vec![vec![a.id.into(), a.title.into(), a.artist.into(), a.cover.into()]]);
                }
                proto::section(&mut rows, "@related", "artist:", vec![fake_artist(fake::ARTISTS[1].0)?]);
            } else {
                // Long enough for the scroll bar.
                for tag in ["@albums", "@singles", "@appears"] {
                    let albums = fake::ALBUMS.iter().cycle().take(10);
                    proto::section(&mut rows, tag, "album:", albums.map(|a| vec![a.id.into(), a.title.into(), a.artist.into(), a.cover.into()]).collect());
                }
            }
            Some(rows)
        }
        "mixes" => Some(vec![vec![fake::PLAYLISTS[0].id.into(), "Daily Mix 1".into(), "Your Daily Mixes".into(), String::new()]]),
        "playlists" => {
            let count = |id: &str| st.playlist(id).map_or(0, |t| t.len()).to_string();
            let made = st.created().into_iter().map(|(id, name)| vec![id.clone(), name, count(&id), fake::USER.into(), String::new(), "1".into()]);
            let canned = fake::PLAYLISTS.iter().filter(|p| !(p.tracks.is_empty() && p.owner == "spotify")).map(|p| {
                let edit = if p.owner == fake::USER { "1" } else { "0" };
                vec![p.id.into(), p.name.into(), count(p.id), p.owner.into(), String::new(), edit.into()]
            });
            Some(made.chain(canned).collect())
        }
        "albums" => Some(st.albums().iter().map(|a| vec![a.id.into(), a.title.into(), a.artist.into(), a.cover.into()]).collect()),
        "liked" => Some(fake_tracks(&liked.iter().map(String::as_str).collect::<Vec<_>>())),
        "likes" => Some(liked.iter().map(|id| vec![id.clone()]).collect()),
        _ => {
            if let Some(id) = key.strip_prefix("playlist:").or_else(|| key.strip_prefix("mix:")) {
                st.playlist(id).map(|t| fake_tracks(&t.iter().map(String::as_str).collect::<Vec<_>>()))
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
        let got = playlist_records(&r, "tester");
        assert_eq!(got.len(), 2);
        assert_eq!(got[0], ["37i9dQZF1DXcBWIGoYBM5M", "Road", "12", "tester", &"ab".repeat(20), "1"]);
        assert_eq!(got[1], ["37i9dQZF1DX0000000000B", "Quiet", "3", "someone", "", "0"]);
    }

    #[test]
    fn playlists_editable() {
        use librespot_protocol::playlist_permission::Capabilities;
        let mut m = meta("Quiet", 3, "someone", &[]);
        assert!(!editable(&m, "tester"));
        assert!(editable(&m, "someone"));
        m.attributes.mut_or_insert_default().collaborative = Some(true);
        assert!(editable(&m, "tester"));
        // The capabilities, when given, decide: a collaborative list the account was not let into, its own made
        // read-only.
        m.capabilities = Some(Capabilities { can_edit_items: Some(false), ..Default::default() }).into();
        assert!(!editable(&m, "tester"));
        let mut own = meta("Road", 1, "tester", &[]);
        own.capabilities = Some(Capabilities { can_edit_items: Some(true), ..Default::default() }).into();
        assert!(editable(&own, "tester"));
        own.capabilities = Some(Capabilities::default()).into();
        assert!(editable(&own, "tester"));
    }

    #[test]
    fn pl_edit_frames() {
        let (pl, id) = ("0000000000000000000p01", "0000000000000000000t01");
        assert_eq!(pl_edit_fields(format!("{pl}\x1f{id}\x1f1").as_bytes()), Some((pl.into(), id.into(), true)));
        assert_eq!(pl_edit_fields(format!("{pl}\x1f{id}\x1f0").as_bytes()), Some((pl.into(), id.into(), false)));
        for bad in [format!("{pl}\x1f{id}"), format!("{pl}\x1f{id}\x1f2"), format!("{id}\x1f1"), format!("short\x1f{id}\x1f1"), String::new()] {
            assert_eq!(pl_edit_fields(bad.as_bytes()), None, "{bad:?}");
        }
    }

    #[test]
    fn playlist_changes() {
        let c = playlist_change(vec![1, 2], "0000000000000000000t01", true, 1700000000123);
        assert_eq!(c.base_revision(), [1, 2]);
        assert_eq!(c.deltas.len(), 1);
        let op = &c.deltas[0].ops[0];
        assert_eq!(op.kind(), Kind::ADD);
        assert!(op.add.add_last() && op.rem.is_none());
        assert_eq!(op.add.items[0].uri(), "spotify:track:0000000000000000000t01");
        assert_eq!(op.add.items[0].attributes.timestamp(), 1700000000123);
        let c = playlist_change(vec![1, 2], "0000000000000000000t01", false, 0);
        let op = &c.deltas[0].ops[0];
        assert_eq!(op.kind(), Kind::REM);
        assert!(op.rem.items_as_key() && op.add.is_none());
        assert_eq!(op.rem.items[0].uri(), "spotify:track:0000000000000000000t01");
        // A whole message the server can read back.
        let b = c.write_to_bytes().unwrap();
        assert_eq!(ListChanges::parse_from_bytes(&b).unwrap(), c);
    }

    #[test]
    fn pl_create_frames() {
        let id = "0000000000000000000t01";
        assert_eq!(pl_create_fields(format!("  Road trip \x1f{id}").as_bytes(), valid_id), Some(("Road trip".into(), id.into())));
        assert_eq!(pl_create_fields(b"Trip\x1f101", crate::tidal::valid_id), Some(("Trip".into(), "101".into())));
        assert_eq!(pl_create_fields(b"Trip\x1f101", valid_id), None);
        let long = "x".repeat(NAME_MAX + 1);
        for bad in [format!("\x1f{id}"), format!("   \x1f{id}"), format!("{long}\x1f{id}"), format!("a\nb\x1f{id}"), "Road\x1fshort".into(), format!("Road\x1f{id}\x1fx")] {
            assert_eq!(pl_create_fields(bad.as_bytes(), valid_id), None, "{bad:?}");
        }
    }

    #[test]
    fn playlist_creates() {
        let b = create_body("Road trip");
        assert_eq!(b.ops.len(), 1);
        assert_eq!(b.ops[0].kind(), Kind::UPDATE_LIST_ATTRIBUTES);
        assert_eq!(b.ops[0].update_list_attributes.new_attributes.values.name(), "Road trip");
        let c = rootlist_add(vec![7], "0000000000000000000p09", 1700000000123);
        assert_eq!(c.base_revision(), [7]);
        let add = &c.deltas[0].ops[0].add;
        assert_eq!(c.deltas[0].ops[0].kind(), Kind::ADD);
        assert!(add.add_first() && !add.add_last() && add.from_index() == 0);
        assert_eq!(add.items[0].uri(), "spotify:playlist:0000000000000000000p09");
        let reply = |uri: &str| CreateListReply { uri: Some(uri.into()), ..Default::default() };
        assert_eq!(created_id(&reply("spotify:playlist:0000000000000000000p09")).as_deref(), Some("0000000000000000000p09"));
        for bad in ["", "spotify:playlist:", "spotify:playlist:short", "spotify:album:0000000000000000000p09"] {
            assert_eq!(created_id(&reply(bad)), None, "{bad}");
        }
    }

    #[test]
    fn fake_creates_follow() {
        let st = crate::spot::fake_account::State::default();
        let id = st.create_playlist("Trip", "0000000000000000000t02");
        assert!(valid_id(&id) && st.owns(&id));
        assert!(!st.owns("0000000000000000000p03"));
        let p = fake_list("playlists", &st).unwrap();
        assert_eq!(p[0], [id.as_str(), "Trip", "1", "tester", "", "1"]);
        assert_eq!(p.len(), 3);
        assert!(st.edit_playlist(&id, "0000000000000000000t03", true));
        assert_eq!(fake_list(&format!("playlist:{id}"), &st).unwrap().len(), 2);
        assert_ne!(st.create_playlist("Trip", "0000000000000000000t02"), id);
    }

    #[test]
    fn fake_playlists_follow() {
        let st = crate::spot::fake_account::State::default();
        let (road, t02, t03) = ("0000000000000000000p01", "0000000000000000000t02", "0000000000000000000t03");
        assert!(st.edit_playlist(road, t02, true));
        assert!(st.edit_playlist(road, t03, false));
        assert_eq!(st.playlist(road).unwrap(), ["0000000000000000000t01", "0000000000000000000t05", t02]);
        assert!(!st.edit_playlist("0000000000000000000p99", t02, true));
        let p = fake_list("playlists", &st).unwrap();
        assert_eq!(&p[0][..3], [road, "Road", "3"]);
        let l = fake_list(&format!("playlist:{road}"), &st).unwrap();
        assert_eq!(l.iter().map(|r| r[0].as_str()).collect::<Vec<_>>(), ["0000000000000000000t01", "0000000000000000000t05", t02]);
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
        a.gid = Some(vec![3; 16]);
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
        assert_eq!(rec[7], SpotifyId::from_raw(&[3; 16]).unwrap().to_base62());
        assert_eq!(rec[1..7], ["Song", "Band", "Disc", "2500", &"cd".repeat(20), "1"]);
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
        for k in ["mixes", "mix:0000000000000000000p01", "playlists", "albums", "liked", "likes", "playlist:0000000000000000000p01", "album:37i9dQZF1DXcBWIGoYBM5M", "radio:0000000000000000000t01", "search:a: b"] {
            assert!(valid_key(k), "{k}");
        }
        for k in ["", "nope", "mix:short", "playlist:", "playlist:short", "album:37i9dQZF1DXcBWIGoYBM5!", "track:37i9dQZF1DXcBWIGoYBM5M", "liked:x", "radio:", "radio:short", "search:", "search: "] {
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
        let st = crate::spot::fake_account::State::default();
        let p = fake_list("playlists", &st).unwrap();
        assert_eq!(p.len(), 2);
        assert_eq!(p[0], [crate::spot::fake::PLAYLISTS[0].id, "Road", "3", "tester", "", "1"]);
        assert_eq!(p[1], [crate::spot::fake::PLAYLISTS[2].id, "Shared", "1", "someone", "", "0"]);
        let a = fake_list(&format!("album:{}", crate::spot::fake::ALBUMS[0].id), &st).unwrap();
        assert_eq!(a.len(), 3);
        assert!(a.iter().all(|r| r[6] == "1"));
        assert_eq!(a[0][1], "Album One");
        let l = fake_list("liked", &st).unwrap();
        assert_eq!(l.iter().map(|r| r[6].as_str()).collect::<Vec<_>>(), ["1", "1", "1", "0"]);
        st.set_liked("0000000000000000000t01", false);
        let ids = fake_list("likes", &st).unwrap();
        assert_eq!(ids, [["0000000000000000000t03"], ["0000000000000000000t05"], ["0000000000000000000t06"]]);
        assert!(fake_list("playlist:nope", &st).is_none());
        let r = fake_list("radio:0000000000000000000t03", &st).unwrap();
        assert_eq!(r.len(), crate::spot::fake::TRACKS.len());
        assert_eq!(r[0][1], "Album Two");
        assert!(fake_list("radio:0000000000000000000t99", &st).is_none());
        let f = fake_list("search:MONO", &st).unwrap();
        assert_eq!(f.iter().map(|r| r[0].as_str()).collect::<Vec<_>>(), ["@albums", "album:0000000000000000000a02", "@songs", "0000000000000000000t05"]);
        assert!(fake_list("search:zzz", &st).unwrap().is_empty());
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
        let w = like_request("ada".into(), "0000000000000000000t01", "track", true, 1700000000, "ab".into());
        assert_eq!((w.username.as_str(), w.set.as_str(), w.client_update_id.as_str()), ("ada", "collection", "ab"));
        assert_eq!(w.items.len(), 1);
        assert_eq!(w.items[0].uri, "spotify:track:0000000000000000000t01");
        assert_eq!((w.items[0].added_at, w.items[0].is_removed), (1700000000, false));
        let w = like_request("ada".into(), "0000000000000000000t01", "track", false, 1700000000, "ab".into());
        assert_eq!((w.items[0].added_at, w.items[0].is_removed), (0, true));
    }

    #[test]
    fn artist_writes() {
        let st = fake_account::State::default();
        let id = fake::ARTISTS[0].0;
        for on in [true, false] {
            let w = like_request("ada".into(), id, "artist", on, 42, "ab".into());
            assert_eq!(w.set, "artist");
            assert_eq!(w.items[0].uri, format!("spotify:artist:{id}"));
            assert_eq!(w.items[0].is_removed, !on);
            st.follow(id, on);
            assert_eq!(fake_list("artists", &st).unwrap().iter().any(|r| r[0] == id), on);
        }
    }

    #[test]
    fn album_writes() {
        let st = fake_account::State::default();
        let a = &fake::ALBUMS[1];
        for on in [false, true] {
            let w = like_request("ada".into(), a.id, "album", on, 42, "ab".into());
            assert_eq!(w.set, "collection");
            assert_eq!(w.items[0].uri, format!("spotify:album:{}", a.id));
            assert_eq!(w.items[0].is_removed, !on);
            assert_eq!(w.items[0].added_at, if on { 42 } else { 0 });
            st.save_album(a, on);
            let saved = fake_list("albums", &st).unwrap();
            assert_eq!(saved.iter().position(|r| r[0] == a.id), on.then_some(0));
            assert!(fake_list(&format!("album:{}", a.id), &st).is_some());
        }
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
