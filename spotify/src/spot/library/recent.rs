//! Spotify's recently played contexts, not the individual play history.
use super::{album_batch, cover_of, extended, picture_id, track_records, valid_id};
use futures_util::future::join_all;
use librespot_core::{Error, Session, SpotifyId, SpotifyUri};
use librespot_protocol::{
    extension_kind::ExtensionKind,
    metadata::{Artist, Track},
    playlist4_external::SelectedListContent,
    recently_played_backend::RecentlyPlayed,
};
use protobuf::Message;
use std::collections::{HashMap, HashSet};

/// A row carries its full LIST key so it opens the same cached list as the library.
fn contexts(mut page: RecentlyPlayed) -> Vec<(String, String)> {
    page.contexts.sort_by_key(|c| std::cmp::Reverse(c.lastPlayedTime()));
    let mut seen = HashSet::new();
    page.contexts
        .iter()
        .filter_map(|c| {
            let key = c.uri().strip_prefix("spotify:")?;
            let (kind, id) = key.split_once(':')?;
            if !matches!(kind, "playlist" | "album" | "artist") || !valid_id(id) || !seen.insert(key) {
                return None;
            }
            Some((key.to_owned(), c.last_track_uri().to_owned()))
        })
        .take(50)
        .collect()
}

pub(super) async fn list(s: &Session) -> Result<Vec<Vec<String>>, Error> {
    let user: String = url::form_urlencoded::byte_serialize(s.username().as_bytes()).collect();
    let path = format!("/recently-played/v3/user/{user}/recently-played?limit=50");
    let bytes = s.spclient().request(&http::Method::GET, &path, None, None).await?;
    let entries = contexts(RecentlyPlayed::parse_from_bytes(&bytes)?);
    let albums: Vec<_> = entries
        .iter()
        .filter_map(|(key, _)| key.strip_prefix("album:").map(str::to_owned))
        .collect();
    let mut metadata = HashMap::new();
    if !albums.is_empty() {
        for (id, row) in album_batch(s, &albums).await.unwrap_or_default() {
            metadata.insert(format!("album:{id}"), (row[1].clone(), row[3].clone()));
        }
    }
    // Bound concurrent lookups on the R1. A deleted playlist should not hide other entries.
    let others: Vec<_> = entries.iter().map(|(key, _)| key).filter(|k| !k.starts_with("album:")).collect();
    for group in others.chunks(3) {
        let results = join_all(group.iter().map(|key| details(s, key))).await;
        for (&key, result) in group.iter().zip(results) {
            if let Ok((name, cover)) = result {
                metadata.insert(key.clone(), (name, cover));
            }
        }
    }
    if metadata.is_empty() && !entries.is_empty() {
        return Err(Error::unavailable("recent metadata"));
    }

    // A playlist can have no library image. Use the last song's artwork in that case.
    let missing: Vec<_> = entries
        .iter()
        .filter(|(key, uri)| {
            metadata.get(key).is_some_and(|(_, cover)| cover.is_empty()) && uri.strip_prefix("spotify:track:").is_some_and(valid_id)
        })
        .map(|(_, uri)| uri.clone())
        .collect();
    let mut art = HashMap::new();
    if !missing.is_empty() {
        let tracks: Vec<Track> = extended(s, ExtensionKind::TRACK_V4, &missing).await.unwrap_or_default();
        for t in tracks {
            if let Ok(id) = SpotifyId::from_raw(t.gid()) {
                art.insert(format!("spotify:track:{}", id.to_base62()), cover_of(&t.album.cover_group.image));
            }
        }
    }
    Ok(entries
        .iter()
        .filter_map(|(key, last)| {
            let (name, mut cover) = metadata.remove(key)?;
            if cover.is_empty() {
                cover = art.get(last).cloned().unwrap_or_default();
            }
            Some(vec![key.clone(), name, String::new(), cover])
        })
        .collect())
}

async fn artist(s: &Session, id: &str) -> Result<Artist, Error> {
    let uri = SpotifyUri::from_uri(&format!("spotify:artist:{id}"))?;
    Ok(Artist::parse_from_bytes(&s.spclient().get_artist_metadata(&uri).await?)?)
}

async fn details(s: &Session, key: &str) -> Result<(String, String), Error> {
    if let Some(id) = key.strip_prefix("artist:") {
        let a = artist(s, id).await?;
        return Ok((a.name().to_owned(), portrait(&a)));
    }
    let path = format!("/playlist/v2/playlist/{}?length=1", &key["playlist:".len()..]);
    let bytes = s.spclient().request(&http::Method::GET, &path, None, None).await?;
    let p = SelectedListContent::parse_from_bytes(&bytes)?;
    Ok((p.attributes.name().to_owned(), picture_id(&p.attributes)))
}

fn portrait(a: &Artist) -> String {
    cover_of(if a.portrait_group.image.is_empty() { &a.portrait } else { &a.portrait_group.image })
}

async fn artist_batch(s: &Session, ids: &[String]) -> Result<HashMap<String, Vec<String>>, Error> {
    let uris: Vec<_> = ids.iter().map(|id| format!("spotify:artist:{id}")).collect();
    let artists: Vec<Artist> = extended(s, ExtensionKind::ARTIST_V4, &uris).await?;
    Ok(artists.iter().filter_map(|a| {
        let id = SpotifyId::from_raw(a.gid()).ok()?.to_base62();
        Some((id.clone(), vec![id, a.name().into(), String::new(), portrait(a)]))
    }).collect())
}

pub(super) async fn artists(s: &Session, ids: &[String]) -> Result<Vec<Vec<String>>, Error> {
    super::in_batches(ids, |chunk| artist_batch(s, chunk)).await
}

/// Fans also like, as Spotify's artist page has it; the metadata's own list (empty for most artists now) when that
/// query fails. Never fails the page: the section is left out.
async fn fans(s: &Session, id: &str, a: &Artist) -> Vec<Vec<String>> {
    let mut ids = match crate::spot::mixes::related(s, id).await {
        Ok(ids) => ids,
        Err(e) => {
            log::warn!("fans also like: {e}");
            Vec::new()
        }
    };
    if ids.is_empty() {
        ids = a.related.iter().filter_map(|a| SpotifyId::from_raw(a.gid()).ok()).map(|id| id.to_base62()).collect();
    }
    ids.truncate(20);
    artists(s, &ids).await.unwrap_or_else(|e| {
        log::warn!("fans also like: {e}");
        Vec::new()
    })
}

fn top_ids(a: &Artist, country: &str) -> Vec<String> {
    a.top_track.iter().find(|t| t.country() == country).or_else(|| a.top_track.first())
        .into_iter().flat_map(|top| &top.track)
        .filter_map(|t| SpotifyId::from_raw(t.gid()).ok().map(|i| i.to_base62())).take(10).collect()
}

pub(super) async fn profile(s: &Session, id: &str) -> Result<Vec<Vec<String>>, Error> {
    use crate::proto::section;
    let a = artist(s, id).await?;
    let mut rows = vec![vec!["@profile".into(), a.name().into(), String::new(), portrait(&a)]];
    let groups = [("@albums", &a.album_group), ("@singles", &a.single_group),
                  ("@compilations", &a.compilation_group), ("@appears", &a.appears_on_group)];
    // One edition per release. Resolve all four sections with one metadata request.
    let releases: Vec<_> = groups.iter().map(|(tag, groups)| {
        let ids: Vec<_> = groups.iter().filter_map(|g| g.album.iter().find_map(|a| SpotifyId::from_raw(a.gid()).ok()))
            .take(20).map(|id| id.to_base62()).collect();
        (*tag, ids)
    }).collect();
    let albums: Vec<_> = releases.iter().flat_map(|(_, ids)| ids.iter().cloned()).collect();
    let tracks = top_ids(&a, &s.country());
    let (popular, records, fans) = futures_util::join!(track_records(s, &tracks), album_batch(s, &albums), fans(s, id, &a));
    let (popular, records) = (popular?, records?);
    section(&mut rows, "@popular", "", popular);
    for (tag, ids) in releases {
        section(&mut rows, tag, "album:", ids.iter().filter_map(|id| records.get(id).cloned()).collect());
    }
    section(&mut rows, "@related", "artist:", fans);
    Ok(rows)
}

#[cfg(test)]
mod tests {
    use super::*;
    use librespot_protocol::recently_played_backend::Context;

    #[test]
    fn popular_by_country_or_first_ten() {
        use librespot_protocol::metadata::{TopTracks, Track};
        let group = |country: &str, byte, n| TopTracks {
            country: Some(country.into()),
            track: vec![Track { gid: Some(vec![byte; 16]), ..Default::default() }; n],
            ..Default::default()
        };
        let a = Artist { top_track: vec![group("GB", 1, 12), group("AU", 2, 1)], ..Default::default() };
        assert_eq!(top_ids(&a, "AU"), [SpotifyId::from_raw(&[2; 16]).unwrap().to_base62()]);
        assert_eq!(top_ids(&a, "US"), vec![SpotifyId::from_raw(&[1; 16]).unwrap().to_base62(); 10]);
        assert!(top_ids(&Artist::default(), "AU").is_empty());
    }

    #[test]
    fn newest_first_with_one_entry_per_supported_context() {
        let entry = |uri: &str, time| Context {
            uri: Some(uri.into()),
            lastPlayedTime: Some(time),
            last_track_uri: Some(format!("track-{time}")),
            ..Default::default()
        };
        let album = "spotify:album:0000000000000000000a01";
        let page = RecentlyPlayed {
            contexts: vec![
                entry(album, 1),
                entry("spotify:artist:0000000000000000000r01", 3),
                entry("spotify:playlist:0000000000000000000p01", 2),
                entry(album, 4),
                entry("spotify:show:0000000000000000000s01", 5),
                entry("spotify:album:short", 6),
            ],
            ..Default::default()
        };
        let rows = contexts(page);
        assert_eq!(rows.len(), 3);
        assert_eq!(rows[0], ("album:0000000000000000000a01".into(), "track-4".into()));
        assert!(rows[1].0.starts_with("artist:"));
        assert!(rows[2].0.starts_with("playlist:"));
        assert!(contexts(RecentlyPlayed::default()).is_empty());
    }
}
