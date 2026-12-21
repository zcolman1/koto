//! Spotify's Made For You shelves and an artist's Fans also like, from the web player's
//! Pathfinder queries. A query identifier can change independently of the playlist API:
//! a missing page should offer a retry, missing related artists only hide their section.
use bytes::Bytes;
use http::Request;
use librespot_core::{Error, Session};
use serde_json::{json, Value};
use std::collections::{hash_map::DefaultHasher, HashMap, HashSet};
use std::hash::{Hash, Hasher};

const BROWSE_PAGE: &str = "f5c4e6d668f5716464a231c1cc8b22c1cbf6ad68b09929fd7de813a30581298b";
const ARTIST_RELATED: &str = "3d031d6cb22a2aa7c8d203d49b49df731f58b1e2799cc38d9876d58771aa66f3";
const DJ: &str = "37i9dQZF1EYkqdzj48dyYq";

#[derive(Default)]
pub struct Mixes {
    // URLs are longer than the cover field. The helper can restart while
    // the player still has a list, so resolve a missing address again.
    covers: tokio::sync::Mutex<HashMap<String, String>>,
}

impl Mixes {
    pub async fn list(&self, s: &Session) -> Result<Vec<Vec<String>>, Error> {
        let mut covers = self.covers.lock().await;
        let page = browse(s).await?;
        let (rows, urls) = records(&page)?;
        *covers = urls;
        Ok(rows)
    }

    pub async fn cover(&self, s: &Session, id: &str) -> Result<Vec<u8>, Error> {
        let url = {
            let mut covers = self.covers.lock().await;
            if !covers.contains_key(id) {
                *covers = records(&browse(s).await?)?.1;
            }
            covers.get(id).cloned().ok_or_else(|| Error::invalid_argument("unknown mix cover"))?
        };
        let req = Request::get(url).body(Bytes::new())?;
        super::library::fetch_cover(s, req).await
    }
}

async fn browse(s: &Session) -> Result<Value, Error> {
    query(s, json!({
        "operationName": "browsePage",
        "extensions": {"persistedQuery": {"version": 1, "sha256Hash": BROWSE_PAGE}},
        "variables": {
            "uri": "spotify:page:0JQ5DAt0tbjZptfcdMSKl3",
            "pagePagination": {"offset": 0, "limit": 20},
            "sectionPagination": {"offset": 0, "limit": 20},
            "browseEndUserIntegration": "INTEGRATION_WEB_PLAYER",
            "includeEpisodeContentRatingsV2": false
        }
    })).await
}

/// The artists Spotify's own artist page shows under Fans also like, in its order.
pub async fn related(s: &Session, id: &str) -> Result<Vec<String>, Error> {
    let page = query(s, json!({
        "operationName": "queryArtistRelated",
        "extensions": {"persistedQuery": {"version": 1, "sha256Hash": ARTIST_RELATED}},
        "variables": {"uri": format!("spotify:artist:{id}")}
    })).await?;
    related_ids(&page)
}

fn related_ids(page: &Value) -> Result<Vec<String>, Error> {
    let items = page.pointer("/data/artistUnion/relatedContent/relatedArtists/items").and_then(Value::as_array)
        .ok_or_else(|| Error::unavailable("missing related artists"))?;
    let mut seen = HashSet::new();
    Ok(items.iter()
        .filter_map(|a| a["uri"].as_str()?.strip_prefix("spotify:artist:"))
        .filter(|id| super::library::valid_id(id) && seen.insert(*id))
        .map(str::to_owned).collect())
}

async fn query(s: &Session, body: Value) -> Result<Value, Error> {
    let token = s.login5().auth_token().await?;
    let mut req = Request::post("https://api-partner.spotify.com/pathfinder/v2/query")
        .header("authorization", format!("{} {}", token.token_type, token.access_token))
        .header("content-type", "application/json")
        .header("accept", "application/json")
        .header("spotify-app-version", librespot_core::version::spotify_semantic_version());
    if let Ok(t) = s.spclient().client_token().await {
        req = req.header("client-token", t);
    }
    let bytes = s.http_client().request_body(req.body(Bytes::from(body.to_string()))?).await?;
    Ok(serde_json::from_slice(&bytes)?)
}

fn cover_url(p: &Value) -> Option<&str> {
    let url = p["images"]["items"][0]["sources"][0]["url"].as_str()?;
    let parsed = url::Url::parse(url).ok()?;
    let host = parsed.host_str()?;
    (parsed.scheme() == "https" && (host.ends_with(".spotifycdn.com") || host == "i.scdn.co")).then_some(url)
}

type Rows = (Vec<Vec<String>>, HashMap<String, String>);

fn records(page: &Value) -> Result<Rows, Error> {
    let sections = page["data"]["browse"]["sections"]["items"].as_array().ok_or_else(|| Error::unavailable("missing Made For You page"))?;
    let mut seen = HashSet::new();
    let mut covers = HashMap::new();
    let mut rows = Vec::new();
    for section in sections {
        let title = &section["data"]["title"];
        let line = title["transformedLabel"].as_str().or_else(|| title["text"].as_str()).unwrap_or("");
        for item in section["sectionItems"]["items"].as_array().into_iter().flatten() {
            let p = &item["content"]["data"];
            let Some(id) = p["uri"].as_str().and_then(|u| u.strip_prefix("spotify:playlist:")) else { continue };
            let Some(name) = p["name"].as_str().filter(|n| !n.is_empty()) else { continue };
            if id == DJ || !super::library::valid_id(id) || !seen.insert(id) {
                continue;
            }
            let mut cover = String::new();
            if let Some(url) = cover_url(p) {
                let mut h = DefaultHasher::new();
                url.hash(&mut h);
                cover = format!("mix:{:016x}", h.finish());
                covers.insert(cover.clone(), url.to_owned());
            }
            rows.push(vec![id.to_owned(), name.to_owned(), line.to_owned(), cover]);
        }
    }
    rows.sort_by_key(|r| match r[1].as_str() {
        name if name.starts_with("Daily Mix ") => 0,
        "Discover Weekly" | "Release Radar" => 1,
        _ => 2,
    });
    if rows.is_empty() {
        return Err(Error::unavailable("no Made For You playlists"));
    }
    Ok((rows, covers))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn made_for_you() {
        let item = |id: &str, name: &str, url: &str| json!({"content":{"data":{
            "uri":format!("spotify:playlist:{id}"), "name":name,
            "images":{"items":[{"sources":[{"url":url}]}]}
        }}});
        let mix = item("0000000000000000000p01", "Daily Mix 1", "https://pickasso.spotifycdn.com/a");
        let page = json!({"data":{"browse":{"sections":{"items":[{
            "data":{"title":{"text":"For you"}},
            "sectionItems":{"items":[
                item("0000000000000000000p02", "On Repeat", "https://other.example/a"),
                item(DJ, "DJ", ""), item("bad", "Broken", ""), {}, mix, mix
            ]}
        }]}}}});
        let (rows, urls) = records(&page).unwrap();
        assert_eq!(rows.len(), 2);
        assert_eq!(&rows[0][1..3], ["Daily Mix 1", "For you"]);
        assert_eq!(urls[&rows[0][3]], "https://pickasso.spotifycdn.com/a");
        assert_eq!(rows[1][3], "");
        assert!(records(&json!({"errors": [{}]})).is_err());
    }

    #[test]
    fn fans_also_like() {
        let a = |id: &str| json!({"uri": format!("spotify:artist:{id}"), "profile": {"name": "A"}});
        let page = json!({"data":{"artistUnion":{"relatedContent":{"relatedArtists":{"items":[
            a("0000000000000000000r02"), a("bad"), {}, a("0000000000000000000r01"), a("0000000000000000000r02")
        ]}}}}});
        assert_eq!(related_ids(&page).unwrap(), ["0000000000000000000r02", "0000000000000000000r01"]);
        assert!(related_ids(&json!({"errors": [{}]})).is_err());
    }
}
