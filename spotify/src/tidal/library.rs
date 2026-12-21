//! LIST and COVER for TIDAL: the account's collection, as the same records r1spot sends.
use std::{
    collections::{HashMap, HashSet},
    hash::{DefaultHasher, Hash, Hasher},
};

use futures_util::{stream, StreamExt, TryStreamExt};
use hyper::Method;
use serde_json::Value;

use super::{net_code, valid_id, valid_mix, valid_uuid, Tidal};
use crate::{
    net::Error,
    proto::ErrCode,
    spot::{library::Failure, session::Sessions},
};

/// The items of one request (TIDAL refuses more than 50 for the collection), and the requests out at once.
const PAGE: usize = 50;
const AT_ONCE: usize = 4;
/// The most items of a list (the app keeps no more).
const ITEMS_MAX: usize = 5000;

pub async fn list(t: &Tidal, sessions: &Sessions, key: &str) -> Result<Vec<Vec<String>>, Failure> {
    let unknown = || (ErrCode::BadRequest, "unknown list".to_string());
    // The account's id is in the collection's paths, its name is its own playlists' owner.
    let g = t.grant(sessions).await.map_err(|c| (c, String::new()))?;
    let mine = format!("/users/{}", g.user_id);
    match key.split_once(':') {
        None if key == "likes" => Ok(records(&newest(t, sessions, &format!("{mine}/favorites/tracks")).await?, |e| {
            Some(vec![e["item"]["id"].as_u64()?.to_string()])
        })),
        None if key == "liked" => Ok(records(&newest(t, sessions, &format!("{mine}/favorites/tracks")).await?, track)),
        None if key == "artists" => Ok(records(&newest(t, sessions, &format!("{mine}/favorites/artists")).await?, artist_row)),
        Some(("artist", id)) if valid_id(id) => profile(t, sessions, id).await,
        None if key == "albums" => Ok(records(&newest(t, sessions, &format!("{mine}/favorites/albums")).await?, album)),
        None if key == "playlists" => {
            let all = newest(t, sessions, &format!("{mine}/playlistsAndFavoritePlaylists")).await?;
            Ok(records(&all, |p| playlist(p, g.user_id, &g.name)))
        }
        None if key == "mixes" => {
            let (all, covers) = mixes(t, sessions).await?;
            *t.mix_covers.lock().await = covers;
            Ok(all)
        }
        Some(("mix", id)) if valid_mix(id) => Ok(records(&pages(t, sessions, &format!("/mixes/{id}/items"), &[]).await?, track)),
        Some(("playlist", id)) if valid_uuid(id) => Ok(records(&pages(t, sessions, &format!("/playlists/{id}/items"), &[]).await?, track)),
        Some(("album", id)) if valid_id(id) => Ok(records(&pages(t, sessions, &format!("/albums/{id}/items"), &[]).await?, track)),
        _ => Err(unknown()),
    }
}

fn artist_row(entry: &Value) -> Option<Vec<String>> {
    let a = entry.get("item").unwrap_or(entry);
    Some(vec![a["id"].as_u64()?.to_string(), text(&a["name"]), String::new(), text(&a["picture"])])
}

async fn profile(t: &Tidal, sessions: &Sessions, id: &str) -> Result<Vec<Vec<String>>, Failure> {
    use crate::proto::section;
    let base = format!("/artists/{id}");
    let info = t.get(sessions, &base, &[]).await?;
    let mut out = vec![vec!["@profile".into(), text(&info["name"]), String::new(), text(&info["picture"])]];
    let parts = [("toptracks", "", "@popular"), ("albums", "", "@albums"), ("albums", "EPSANDSINGLES", "@singles"),
                 ("albums", "COMPILATIONS", "@appears"), ("similar", "", "@related")];
    let requests: Vec<_> = parts.into_iter().map(|(path, filter, tag)| {
        let url = format!("{base}/{path}");
        async move {
            let limit = if path == "toptracks" { 10 } else { 20 };
            let mut q = vec![("limit", if limit == 10 { "10" } else { "20" }), ("offset", "0")];
            if !filter.is_empty() {
                q.push(("filter", filter));
            }
            // TIDAL has no similar artists for many (404): only that section is left out.
            let mut page = match t.get(sessions, &url, &q).await {
                Err(e) if tag == "@related" => {
                    log::warn!("similar artists: {}", e.1);
                    Value::Null
                }
                r => r?,
            };
            let mut items = take_items(&mut page);
            items.truncate(limit);
            Ok::<_, Failure>((tag, items))
        }
    }).collect();
    for (tag, items) in futures_util::future::try_join_all(requests).await? {
        match tag {
            "@popular" => section(&mut out, tag, "", records(&items, track)),
            "@related" => section(&mut out, tag, "artist:", records(&items, artist_row)),
            _ => section(&mut out, tag, "album:", records(&items, album)),
        }
    }
    Ok(out)
}

/// The picture of an image id or a mix's cover id, 320 px.
pub async fn cover(t: &Tidal, sessions: &Sessions, id: &str) -> Result<Vec<u8>, Failure> {
    if id.starts_with("mix:") {
        let url = mix_cover(t, sessions, id).await?;
        // (no detail: the address is signed)
        return t.net.fetch(&url).await.map_err(|e| (net_code(&e), String::new()));
    }
    if !valid_uuid(id) {
        return Err((ErrCode::BadRequest, "image id".into()));
    }
    let url = format!("{}/{}/320x320.jpg", t.servers.images, id.replace('-', "/"));
    t.net.fetch(&url).await.map_err(|e| match e {
        Error::Http(s) => (ErrCode::Server, s.to_string()),
        e => (net_code(&e), e.detail()),
    })
}

/// The address of a mix's picture; one not known (the helper started again since the list) comes with the list.
async fn mix_cover(t: &Tidal, sessions: &Sessions, id: &str) -> Result<String, Failure> {
    let mut covers = t.mix_covers.lock().await;
    if !covers.contains_key(id) {
        *covers = mixes(t, sessions).await?.1;
    }
    covers.get(id).cloned().ok_or((ErrCode::BadRequest, "image id".into()))
}

/// The saved mixes and radios, the last added first, then those TIDAL makes for the account; and their pictures'
/// addresses by cover id. Mixes of videos are left out.
async fn mixes(t: &Tidal, sessions: &Sessions) -> Result<(Vec<Vec<String>>, HashMap<String, String>), Failure> {
    let app = [("deviceType", "BROWSER"), ("locale", "en_US")];
    let saved = async {
        let (mut all, mut cursor) = (Vec::new(), None::<String>);
        while all.len() < ITEMS_MAX {
            let limit = PAGE.to_string();
            let mut q = app.to_vec();
            q.push(("limit", &limit));
            q.extend(cursor.as_deref().map(|c| ("cursor", c)));
            let mut page = t.get(sessions, "/v2/favorites/mixes", &q).await?;
            let items = take_items(&mut page);
            let next = page["cursor"].as_str().filter(|c| !c.is_empty() && !items.is_empty()).map(str::to_string);
            all.extend(items);
            cursor = next;
            if cursor.is_none() {
                break;
            }
        }
        Ok(all)
    };
    let made = async {
        match t.get(sessions, "/pages/my_collection_my_mixes", &app).await {
            Err((ErrCode::BadRequest, _)) => Ok(Value::Null), // (404: none made yet)
            r => r,
        }
    };
    let (mut all, made) = futures_util::try_join!(saved, made)?;
    for row in made["rows"].as_array().into_iter().flatten() {
        for module in row["modules"].as_array().into_iter().flatten() {
            all.extend(module["pagedList"]["items"].as_array().into_iter().flatten().cloned());
        }
    }
    let (mut seen, mut covers) = (HashSet::new(), HashMap::new());
    let mut out = records(&all, |m| mix(m, &mut covers));
    out.retain(|r| seen.insert(r[0].clone()));
    Ok((out, covers))
}

/// A collection's items, the last added first.
async fn newest(t: &Tidal, sessions: &Sessions, path: &str) -> Result<Vec<Value>, Failure> {
    pages(t, sessions, path, &[("order", "DATE"), ("orderDirection", "DESC")]).await
}

/// Every item of a paged list: the first page, which has the count, then the others, a few at a time.
async fn pages(t: &Tidal, sessions: &Sessions, path: &str, query: &[(&str, &str)]) -> Result<Vec<Value>, Failure> {
    let page = |offset: usize| async move {
        let (limit, offset) = (PAGE.to_string(), offset.to_string());
        let mut q = query.to_vec();
        q.extend([("limit", limit.as_str()), ("offset", offset.as_str())]);
        t.get(sessions, path, &q).await
    };
    let mut first = page(0).await?;
    let total = first["totalNumberOfItems"].as_u64().unwrap_or(0) as usize;
    let mut all = take_items(&mut first);
    // The server may give fewer than asked: its first page sets the step.
    let step = all.len();
    if step == 0 || step >= total {
        return Ok(all);
    }
    let offsets = (step..total.min(ITEMS_MAX)).step_by(step);
    let rest: Vec<Value> = stream::iter(offsets.map(page)).buffered(AT_ONCE).try_collect().await?;
    for mut p in rest {
        all.extend(take_items(&mut p));
    }
    Ok(all)
}

fn take_items(page: &mut Value) -> Vec<Value> {
    match page["items"].take() {
        Value::Array(a) => a,
        _ => Vec::new(),
    }
}

/// The items as records; one that is not what the list holds (a video) is left out.
fn records(items: &[Value], f: impl FnMut(&Value) -> Option<Vec<String>>) -> Vec<Vec<String>> {
    items.iter().filter_map(f).collect()
}

fn text(v: &Value) -> String {
    v.as_str().unwrap_or("").to_string()
}

/// A title with the version beside it: "Song (Live)".
fn title(v: &Value) -> String {
    let name = text(&v["title"]);
    match v["version"].as_str().map(str::trim) {
        Some(ver) if !ver.is_empty() && !name.contains(ver) => format!("{name} ({ver})"),
        _ => name,
    }
}

fn artist(v: &Value) -> String {
    let one = text(&v["artists"][0]["name"]);
    if one.is_empty() { text(&v["artist"]["name"]) } else { one }
}

/// id, title, artist, album, duration_ms, cover, playable, album id, first artist id.
fn track(entry: &Value) -> Option<Vec<String>> {
    if entry["type"].as_str().is_some_and(|t| t != "track") {
        return None;
    }
    let v = entry.get("item").unwrap_or(entry);
    let playable = v["allowStreaming"].as_bool().unwrap_or(true) && v["streamReady"].as_bool().unwrap_or(true);
    Some(vec![
        v["id"].as_u64()?.to_string(),
        title(v),
        artist(v),
        text(&v["album"]["title"]),
        (v["duration"].as_u64().unwrap_or(0) * 1000).to_string(),
        text(&v["album"]["cover"]),
        if playable { "1" } else { "0" }.to_string(),
        v["album"]["id"].as_u64().map(|id| id.to_string()).unwrap_or_default(),
        v["artists"][0]["id"].as_u64().or_else(|| v["artist"]["id"].as_u64()).map(|id| id.to_string()).unwrap_or_default(),
    ])
}

/// id, title, artist, cover.
fn album(entry: &Value) -> Option<Vec<String>> {
    let v = entry.get("item").unwrap_or(entry);
    Some(vec![v["id"].as_u64()?.to_string(), title(v), artist(v), text(&v["cover"])])
}

/// An album's fields: id, title, line, cover. The cover id is made from the picture's address, which is too long to be
/// one, without its signature: a mix TIDAL has changed gets its new picture.
fn mix(v: &Value, covers: &mut HashMap<String, String>) -> Option<Vec<String>> {
    let id = v["id"].as_str().filter(|id| valid_mix(id))?;
    if v["mixType"].as_str().is_some_and(|t| t.contains("VIDEO")) {
        return None;
    }
    let mut cover = String::new();
    if let Some(url) = v["images"]["SMALL"]["url"].as_str() {
        let mut h = DefaultHasher::new();
        url.split('?').next().hash(&mut h);
        cover = format!("mix:{:016x}", h.finish());
        covers.insert(cover.clone(), url.to_string());
    }
    Some(vec![id.to_string(), text(&v["title"]), text(&v["subTitle"]), cover])
}

/// id, name, count, owner, cover. A creator is named only when it is another person: the account's own lists say
/// `name`, TIDAL's (creator 0, or none) "TIDAL".
fn playlist(entry: &Value, user_id: u64, name: &str) -> Option<Vec<String>> {
    let v = &entry["playlist"];
    let creator = &v["creator"];
    let owner = match (creator["name"].as_str().filter(|n| !n.is_empty()), creator["id"].as_u64()) {
        (Some(n), _) => n.to_string(),
        (None, Some(id)) if id == user_id => name.to_string(),
        (None, Some(0) | None) => "TIDAL".to_string(),
        _ => String::new(),
    };
    Some(vec![
        v["uuid"].as_str()?.to_string(),
        text(&v["title"]),
        v["numberOfTracks"].as_u64().unwrap_or(0).to_string(),
        owner,
        text(&v["squareImage"]),
        if creator["id"].as_u64() == Some(user_id) || v["canEdit"] == true { "1" } else { "0" }.into(),
    ])
}

pub async fn like(t: &Tidal, sessions: &Sessions, payload: &[u8]) -> Result<(), Failure> {
    favorite(t, sessions, payload, "tracks", "trackId").await
}

pub async fn follow(t: &Tidal, sessions: &Sessions, payload: &[u8]) -> Result<(), Failure> {
    favorite(t, sessions, payload, "artists", "artistId").await
}

async fn favorite(t: &Tidal, sessions: &Sessions, payload: &[u8], kind: &str, field: &str) -> Result<(), Failure> {
    let (id, add) = match crate::proto::fields(payload).as_slice() {
        [id, on @ ("0" | "1")] if valid_id(id) => (*id, *on == "1"),
        _ => return Err((ErrCode::BadRequest, "bad like".into())),
    };
    let g = t.grant(sessions).await.map_err(|c| (c, String::new()))?;
    let path = format!("/users/{}/favorites/{kind}", g.user_id);
    if add {
        t.api(sessions, &path, &[], Method::POST, &format!("{field}={id}"), None).await?;
    } else {
        t.api(sessions, &format!("{path}/{id}"), &[], Method::DELETE, "", None).await?;
    }
    Ok(())
}

/// PL_CREATE: a new playlist of the account's named `name` (checked by the caller), holding the song (`id`); its uuid.
/// One made that could not be given the song is not undone.
pub async fn pl_create(t: &Tidal, sessions: &Sessions, name: &str, id: &str) -> Result<String, Failure> {
    if !valid_id(id) {
        return Err((ErrCode::BadRequest, "bad track id".into()));
    }
    let g = t.grant(sessions).await.map_err(|c| (c, String::new()))?;
    let body = super::form([("title", name), ("description", "")].iter());
    let (v, _) = t.api(sessions, &format!("/users/{}/playlists", g.user_id), &[], Method::POST, &body, None).await?;
    let pl = v["uuid"].as_str().filter(|u| valid_uuid(u)).ok_or((ErrCode::Server, "no playlist in the reply".to_string()))?.to_string();
    pl_edit(t, sessions, &crate::proto::join_fields(&[pl.as_str(), id, "1"])).await?;
    Ok(pl)
}

pub async fn pl_edit(t: &Tidal, sessions: &Sessions, payload: &[u8]) -> Result<(), Failure> {
    let (pl, id, add) = match crate::proto::fields(payload).as_slice() {
        [pl, id, add @ ("0" | "1")] if valid_uuid(pl) && valid_id(id) => (*pl, *id, *add == "1"),
        _ => return Err((ErrCode::BadRequest, "bad edit".into())),
    };
    let track_id = id.parse::<u64>().map_err(|_| (ErrCode::BadRequest, "bad track id".into()))?;
    let path = format!("/playlists/{pl}/items");
    let mut offset = 0;
    let mut indices = Vec::new();
    let mut revision = None;
    let invalid = || (ErrCode::Server, "incomplete or changed playlist".into());
    // Positions count videos too. Never combine positions from different revisions.
    loop {
        let q = [("limit", if add { "1" } else { "50" }), ("offset", &offset.to_string())];
        let (page, tag) = t.api(sessions, &path, &q, Method::GET, "", None).await?;
        let tag = tag.filter(|v| !v.is_empty()).ok_or_else(invalid)?;
        if revision.get_or_insert(tag.clone()) != &tag {
            return Err(invalid());
        }
        let total = page["totalNumberOfItems"].as_u64().ok_or_else(invalid)? as usize;
        if add {
            let body = format!("trackIds={id}&toIndex={total}&onDupes=ADD"); // a song twice, as on Spotify
            t.api(sessions, &path, &[], Method::POST, &body, Some(&tag)).await?;
            break;
        }
        let items = page["items"].as_array().ok_or_else(invalid)?;
        for (i, entry) in items.iter().enumerate() {
            if entry["type"] == "track" && entry["item"]["id"].as_u64() == Some(track_id) {
                indices.push((offset + i).to_string());
            }
        }
        offset += items.len();
        if offset == total {
            if !indices.is_empty() {
                let path = format!("{path}/{}", indices.join(","));
                t.api(sessions, &path, &[], Method::DELETE, "", Some(&tag)).await?;
            }
            break;
        }
        if items.is_empty() || offset > total {
            return Err(invalid());
        }
    }
    Ok(())
}
