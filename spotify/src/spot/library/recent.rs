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
        let images = if a.portrait_group.image.is_empty() {
            &a.portrait
        } else {
            &a.portrait_group.image
        };
        return Ok((a.name().to_owned(), cover_of(images)));
    }
    let path = format!("/playlist/v2/playlist/{}?length=1", &key["playlist:".len()..]);
    let bytes = s.spclient().request(&http::Method::GET, &path, None, None).await?;
    let p = SelectedListContent::parse_from_bytes(&bytes)?;
    Ok((p.attributes.name().to_owned(), picture_id(&p.attributes)))
}

pub(super) async fn top_tracks(s: &Session, id: &str) -> Result<Vec<Vec<String>>, Error> {
    let a = artist(s, id).await?;
    let country = s.country();
    let top = a
        .top_track
        .iter()
        .find(|t| t.country() == country)
        .or_else(|| a.top_track.iter().find(|t| t.country().is_empty()))
        .or_else(|| a.top_track.first())
        .ok_or_else(|| Error::unavailable("no top tracks"))?;
    let ids: Vec<_> = top
        .track
        .iter()
        .filter_map(|t| SpotifyId::from_raw(t.gid()).ok().map(|i| i.to_base62()))
        .collect();
    track_records(s, &ids).await
}

#[cfg(test)]
mod tests {
    use super::*;
    use librespot_protocol::recently_played_backend::Context;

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
