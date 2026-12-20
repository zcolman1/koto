//! `search <words>`: shows from Apple's iTunes Search.
use super::{out, Done, Error, Net};
use serde::{Deserialize, Serialize};
use std::io::Write;
use url::Url;

/// Apple's search address; `R1NET_SEARCH_URL` replaces it (tests).
pub const BASE: &str = "https://itunes.apple.com/search";

#[derive(Debug, Serialize)]
pub struct Found {
    pub title: String,
    pub author: String,
    /// 100 px.
    pub artwork: String,
    pub feed: String,
}

#[derive(Deserialize)]
struct Answer {
    results: Vec<Item>,
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct Item {
    #[serde(default)]
    collection_name: String,
    #[serde(default)]
    artist_name: String,
    #[serde(default)]
    artwork_url100: String,
    #[serde(default)]
    feed_url: String,
}

pub async fn run(net: &Net, base: &str, words: &str, w: &mut dyn Write) -> Result<Done, Error> {
    let found = parse(&net.fetch(&address(base, words)?).await?)?;
    for f in &found {
        out::line(w, f)?;
    }
    Ok(Done::Count(found.len()))
}

/// The search's address: 25 podcasts matching `words`.
pub fn address(base: &str, words: &str) -> Result<String, Error> {
    let mut url = Url::parse(base).map_err(|e| Error::Scheme(format!("{base}: {e}")))?;
    url.query_pairs_mut()
        .append_pair("media", "podcast")
        .append_pair("entity", "podcast")
        .append_pair("limit", "25")
        .append_pair("term", words);
    Ok(url.into())
}

/// The shows found, those without a feed address left out.
pub fn parse(json: &[u8]) -> Result<Vec<Found>, Error> {
    let a: Answer = serde_json::from_slice(json).map_err(|e| Error::BadFeed(e.to_string()))?;
    Ok(a.results
        .into_iter()
        .filter(|r| !r.feed_url.is_empty())
        .map(|r| Found { title: r.collection_name, author: r.artist_name, artwork: r.artwork_url100, feed: r.feed_url })
        .collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    const ANSWER: &[u8] = include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/net/search.json"));

    #[test]
    fn search_parses_apple_answer() {
        let found = parse(ANSWER).unwrap();
        // The show without a feed address is left out.
        assert_eq!(found.len(), 2);
        let s = &found[0];
        assert_eq!((s.title.as_str(), s.author.as_str()), ("Example Show", "The Example Network"));
        assert_eq!(s.artwork, "https://is1.example.com/100x100bb.jpg");
        assert_eq!(s.feed, "https://feeds.example.com/show.xml");
        assert_eq!((found[1].title.as_str(), found[1].author.as_str()), ("Caf\u{e9} Talk", "Jane Doe"));
        assert_eq!(
            serde_json::to_string(s).unwrap(),
            r#"{"title":"Example Show","author":"The Example Network","artwork":"https://is1.example.com/100x100bb.jpg","feed":"https://feeds.example.com/show.xml"}"#
        );
        assert!(matches!(parse(b"<html>"), Err(crate::net::Error::BadFeed(_))));

        assert_eq!(
            address(BASE, "the daily & co").unwrap(),
            "https://itunes.apple.com/search?media=podcast&entity=podcast&limit=25&term=the+daily+%26+co"
        );
    }
}
