//! The `--fake` canned data shared by Tasks 2 and 3 (no behaviour): the account, its lists and the tracks.

pub const USER: &str = "tester";

pub struct Track {
    pub id: &'static str,
    /// File in the fake directory; None: unplayable.
    pub file: Option<&'static str>,
    pub title: &'static str,
    pub artist: &'static str,
    pub album: &'static str,
    pub duration_ms: u32,
}

pub struct Playlist {
    pub id: &'static str,
    pub name: &'static str,
    pub owner: &'static str,
    pub tracks: &'static [&'static str],
}

pub struct Album {
    pub id: &'static str,
    pub title: &'static str,
    pub artist: &'static str,
    /// 40-hex image id.
    pub cover: &'static str,
    pub tracks: &'static [&'static str],
}

pub const TRACKS: &[Track] = &[
    Track { id: "0000000000000000000t01", file: Some("vorbis_44k.ogg"), title: "Forty-Four", artist: "Tester", album: "Singles", duration_ms: 3000 },
    Track { id: "0000000000000000000t02", file: Some("album_vorbis_1.ogg"), title: "Album One", artist: "Tester", album: "Album Vorbis", duration_ms: 3000 },
    Track { id: "0000000000000000000t03", file: Some("album_vorbis_2.ogg"), title: "Album Two", artist: "Tester", album: "Album Vorbis", duration_ms: 3000 },
    Track { id: "0000000000000000000t04", file: Some("album_vorbis_3.ogg"), title: "Album Three", artist: "Tester", album: "Album Vorbis", duration_ms: 3000 },
    Track { id: "0000000000000000000t05", file: Some("vorbis_mono.ogg"), title: "Mono Song", artist: "Tester", album: "Mono", duration_ms: 3000 },
    Track { id: "0000000000000000000t06", file: None, title: "Not Available", artist: "Tester", album: "Singles", duration_ms: 3000 },
];

/// `Road` plays on; `DJ` is empty and owned by spotify (left out of the list).
pub const PLAYLISTS: &[Playlist] = &[
    Playlist { id: "0000000000000000000p01", name: "Road", owner: USER, tracks: &["0000000000000000000t01", "0000000000000000000t03", "0000000000000000000t05"] },
    Playlist { id: "0000000000000000000p02", name: "DJ", owner: "spotify", tracks: &[] },
    Playlist { id: "0000000000000000000p03", name: "Shared", owner: "someone", tracks: &["0000000000000000000t02"] },
];

pub const ARTISTS: [(&str, &str); 2] = [("0000000000000000000r01", "Tester"), ("0000000000000000000r02", "The Signals")];

pub const ALBUMS: &[Album] = &[
    Album {
        id: "0000000000000000000a01",
        title: "Album Vorbis",
        artist: "Tester",
        cover: "a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1a1",
        tracks: &["0000000000000000000t02", "0000000000000000000t03", "0000000000000000000t04"],
    },
    Album {
        id: "0000000000000000000a02",
        title: "Mono",
        artist: "Tester",
        cover: "b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2b2",
        tracks: &["0000000000000000000t05"],
    },
];

/// Liked songs, in order: vorbis_44k, album_vorbis_2, vorbis_mono, one unplayable.
pub const LIKED: &[&str] = &["0000000000000000000t01", "0000000000000000000t03", "0000000000000000000t05", "0000000000000000000t06"];

pub fn track(id: &str) -> Option<&'static Track> {
    TRACKS.iter().find(|t| t.id == id)
}

#[cfg(test)]
mod tests {
    use super::*;
    use librespot_core::SpotifyId;

    #[test]
    fn ids_are_22_base62() {
        let mut ids: Vec<&str> = TRACKS.iter().map(|t| t.id).collect();
        ids.extend(PLAYLISTS.iter().map(|p| p.id));
        ids.extend(ALBUMS.iter().map(|a| a.id));
        for id in ids {
            assert_eq!(id.len(), 22, "{id}");
            assert!(SpotifyId::from_base62(id).is_ok(), "{id}");
        }
    }
}
