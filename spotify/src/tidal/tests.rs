//! The client against a local server: sign-in, tokens, lists and a track's blocks.
use super::*;
use crate::net::testing::{full, serve, Body};
use base64::{engine::general_purpose::STANDARD, Engine};
use http_body_util::BodyExt;
use hyper::{body::Incoming, Request, Response};
use serde_json::json;
use std::{
    os::unix::fs::PermissionsExt,
    sync::{
        atomic::{AtomicUsize, Ordering},
        Arc,
    },
};

const UUID: &str = "0f1e2d3c-4b5a-6978-8796-a5b4c3d2e1f0";

fn tmp(name: &str) -> PathBuf {
    let d = std::env::temp_dir().join(format!("r1tidal-test-{}-{name}", std::process::id()));
    let _ = fs::remove_dir_all(&d);
    fs::create_dir_all(&d).unwrap();
    d
}

fn client(d: &Path, base: &str) -> (Arc<Tidal>, Sessions) {
    let servers = Servers { id: "id".into(), secret: "sec".into(), api: base.into(), auth: base.into(), images: base.into() };
    (Arc::new(Tidal::new(d, servers)), Sessions::new(d))
}

/// A client already signed in as user 7.
fn signed_in(name: &str, base: &str) -> (Arc<Tidal>, Sessions, PathBuf) {
    let d = tmp(name);
    let c = json!({"refresh_token": "r1", "user_id": 7, "country": "AU", "name": "Ada"});
    fs::write(d.join("credentials.json"), c.to_string()).unwrap();
    let (t, s) = client(&d, base);
    (t, s, d)
}

fn answer(status: u16, v: Value) -> Response<Body> {
    Response::builder().status(status).body(full(v.to_string())).unwrap()
}

fn token() -> Response<Body> {
    answer(200, json!({"access_token": "a1", "expires_in": 3600}))
}

async fn form(r: Request<Incoming>) -> Vec<(String, String)> {
    let b = r.into_body().collect().await.unwrap().to_bytes();
    form_urlencoded::parse(&b).into_owned().collect()
}

fn offset(r: &Request<Incoming>) -> usize {
    let q = r.uri().query().unwrap_or("");
    form_urlencoded::parse(q.as_bytes()).find(|(k, _)| k == "offset").and_then(|(_, v)| v.parse().ok()).unwrap_or(0)
}

fn song(id: usize) -> Value {
    json!({"type": "track", "item": {"id": id, "title": "Song", "version": "Live", "duration": 61, "streamReady": true,
        "allowStreaming": id != 3, "artist": {"id": 8, "name": "Ann"}, "album": {"id": 9, "title": "Al", "cover": UUID}}})
}

#[tokio::test]
async fn saved_account_starts_and_a_refused_one_goes() {
    let base = serve(|_| async { token() }).await;
    let (t, s, _) = signed_in("start", &base);
    t.start(&s).await;
    assert_eq!(s.account(), Account::SignedIn("Ada".into()));

    let base = serve(|_| async { answer(400, json!({"error": "invalid_grant"})) }).await;
    let (t, s, d) = signed_in("refused", &base);
    t.start(&s).await;
    assert_eq!(s.account(), Account::Rejected);
    assert!(!d.join("credentials.json").exists());
    assert_eq!(t.grant(&s).await.err(), Some(ErrCode::Rejected));
}

#[tokio::test]
async fn a_saved_sign_in_without_rights_goes() {
    let base = serve(|_| async { answer(200, json!({"access_token": "a1", "expires_in": 3600, "scope": ""})) }).await;
    let (t, s, d) = signed_in("norights", &base);
    t.start(&s).await;
    assert_eq!(s.account(), Account::Rejected);
    assert!(!d.join("credentials.json").exists());
}

#[tokio::test]
async fn a_server_failure_keeps_the_account() {
    let base = serve(|_| async { answer(503, json!({})) }).await;
    let (t, s, d) = signed_in("down", &base);
    assert_eq!(t.grant(&s).await.err(), Some(ErrCode::Server));
    assert_eq!(s.account(), Account::Offline);
    assert!(d.join("credentials.json").exists());
}

#[tokio::test]
async fn device_flow_signs_in_and_out() {
    let polls = Arc::new(AtomicUsize::new(0));
    let p = polls.clone();
    let base = serve(move |r| {
        let p = p.clone();
        async move {
            if r.uri().path() == "/device_authorization" {
                return answer(200, json!({"deviceCode": "dev", "userCode": "ABCDE", "verificationUri": "link.tidal.com", "expiresIn": 300, "interval": 1}));
            }
            let f = form(r).await;
            assert!(f.contains(&("device_code".into(), "dev".into())) && f.contains(&("client_secret".into(), "sec".into())));
            if p.fetch_add(1, Ordering::Relaxed) == 0 {
                return answer(400, json!({"error": "authorization_pending"}));
            }
            answer(200, json!({"access_token": "a", "refresh_token": "r", "expires_in": 9, "scope": "r_usr", "user": {"userId": 7, "countryCode": "AU", "username": "ada"}}))
        }
    })
    .await;
    let d = tmp("flow");
    let (t, s) = client(&d, &base);
    let (ctx, mut rx) = crate::spot::test_ctx(t.clone(), s.clone(), &d);
    signin::advertise(&ctx, &t, crate::proto::Frame { ty: crate::proto::Type::Advertise as u8, id: 5, payload: b"1".to_vec() });
    assert_eq!(rx.recv().await.unwrap().id, 5);
    let code = rx.recv().await.unwrap();
    assert_eq!(crate::proto::fields(&code.payload), ["signed_out", "", "ABCDE", "link.tidal.com"]);
    let mut state = s.on_change();
    tokio::time::timeout(Duration::from_secs(10), state.wait_for(|a| *a == Account::SignedIn("ada".into()))).await.unwrap().unwrap();
    assert_eq!(polls.load(Ordering::Relaxed), 2);
    let creds = d.join("credentials.json");
    assert_eq!(fs::metadata(&creds).unwrap().permissions().mode() & 0o777, 0o600);
    assert!(!fs::read_to_string(&creds).unwrap().contains("\"a\""), "the access token is not saved");
    t.sign_out(&s).await;
    assert!(!creds.exists());
    assert_eq!(s.account(), Account::SignedOut);
}

#[tokio::test]
async fn lists_page_and_map() {
    let base = serve(|r| async move {
        let at = offset(&r);
        match r.uri().path() {
            "/token" => token(),
            "/users/7/favorites/tracks" => {
                assert_eq!(r.headers()["authorization"], "Bearer a1");
                let items: Vec<Value> = (at..250.min(at + 100)).map(song).collect();
                answer(200, json!({"totalNumberOfItems": 250, "items": items}))
            }
            "/users/7/favorites/albums" => answer(200, json!({"totalNumberOfItems": 1, "items": [{"item": {"id": 9, "title": "Al", "artist": {"name": "Ann"}, "cover": UUID}}]})),
            "/users/7/playlistsAndFavoritePlaylists" => answer(200, json!({"totalNumberOfItems": 2, "items": [
                {"playlist": {"uuid": UUID, "title": "Mine", "numberOfTracks": 4, "creator": {"id": 7}, "squareImage": UUID}},
                {"playlist": {"uuid": UUID, "title": "Theirs", "numberOfTracks": 5, "creator": {"id": 0}, "squareImage": null}}]})),
            "/albums/9/items" => answer(200, json!({"totalNumberOfItems": 2, "items": [song(1), {"type": "video", "item": {"id": 2}}]})),
            p => panic!("{p}"),
        }
    })
    .await;
    let (t, s, _) = signed_in("lists", &base);
    let ids = library::list(&t, &s, "likes").await.unwrap();
    assert_eq!(ids.len(), 250);
    assert_eq!(ids[249], ["249"]);
    let liked = library::list(&t, &s, "liked").await.unwrap();
    assert_eq!(liked.len(), 250);
    assert_eq!(liked[1], ["1", "Song (Live)", "Ann", "Al", "61000", UUID, "1", "9", "8"]);
    assert_eq!(liked[3][6], "0", "not streamable");
    assert!(liked.iter().enumerate().all(|(i, r)| r[0] == i.to_string()), "the pages keep their order");
    assert_eq!(library::list(&t, &s, "albums").await.unwrap(), [["9", "Al", "Ann", UUID]]);
    let pl = library::list(&t, &s, "playlists").await.unwrap();
    assert_eq!(pl, [[UUID, "Mine", "4", "Ada", UUID, "1"], [UUID, "Theirs", "5", "TIDAL", "", "0"]]);
    assert_eq!(library::list(&t, &s, "album:9").await.unwrap().len(), 1, "a video is left out");
    for bad in ["album:../x", "playlist:9", "nothing"] {
        assert_eq!(library::list(&t, &s, bad).await.unwrap_err().0, ErrCode::BadRequest);
    }
}

#[tokio::test]
async fn mixes_are_the_saved_then_tidals_own() {
    let base = serve(|r| async move {
        let host = format!("http://{}", r.headers()["host"].to_str().unwrap());
        let mix = |id: &str, kind: &str| {
            json!({"id": id, "title": id, "subTitle": "Ann", "mixType": kind, "images": {"SMALL": {"url": format!("{host}/pic/{id}?token=x")}}})
        };
        let second = r.uri().query().unwrap_or("").contains("cursor=c2");
        match r.uri().path() {
            "/token" => token(),
            "/v2/favorites/mixes" if second => answer(200, json!({"cursor": null, "items": [mix("b2", "TRACK_MIX")]})),
            "/v2/favorites/mixes" => answer(200, json!({"cursor": "c2", "items": [mix("a1", "DAILY_MIX")]})),
            "/v1/pages/my_collection_my_mixes" => answer(200, json!({"rows": [{"modules": [{"pagedList": {"items":
                [mix("c3", "DISCOVERY_MIX"), mix("a1", "DAILY_MIX"), mix("v9", "VIDEO_DAILY_MIX"), mix("../x", "DAILY_MIX")]}}]}]})),
            p => {
                assert_eq!(r.uri().query(), Some("token=x"));
                Response::new(full(p.to_string()))
            }
        }
    })
    .await;
    let (_, s, d) = signed_in("mixes", &base);
    let servers = Servers { id: "id".into(), secret: "sec".into(), api: format!("{base}/v1"), auth: base.clone(), images: base };
    let t = Tidal::new(&d, servers);
    let all = library::list(&t, &s, "mixes").await.unwrap();
    assert_eq!(all.iter().map(|r| r[0].as_str()).collect::<Vec<_>>(), ["a1", "b2", "c3"]);
    assert_eq!(all[0][1..3], ["a1", "Ann"]);
    assert_eq!(library::cover(&t, &s, &all[2][3]).await.unwrap(), b"/pic/c3");
    // A helper started again has no addresses yet: the list is fetched for them.
    t.mix_covers.lock().await.clear();
    assert_eq!(library::cover(&t, &s, &all[1][3]).await.unwrap(), b"/pic/b2");
    assert_eq!(library::cover(&t, &s, "mix:0").await.unwrap_err().0, ErrCode::BadRequest);
}

#[tokio::test]
async fn an_old_token_is_replaced_once() {
    let tokens = Arc::new(AtomicUsize::new(0));
    let n = tokens.clone();
    let base = serve(move |r| {
        let n = n.clone();
        async move {
            if r.uri().path() == "/token" {
                let k = n.fetch_add(1, Ordering::Relaxed) + 1;
                return answer(200, json!({"access_token": format!("a{k}"), "expires_in": 3600}));
            }
            match r.headers()["authorization"].to_str().unwrap() {
                "Bearer a1" => answer(401, json!({"subStatus": 11003})),
                _ if r.uri().path() == "/asset" => answer(401, json!({"subStatus": 4005})),
                _ => answer(200, json!({"ok": true})),
            }
        }
    })
    .await;
    let (t, s, _) = signed_in("old", &base);
    assert_eq!(t.get(&s, "/x", &[]).await.unwrap()["ok"], true);
    assert_eq!(tokens.load(Ordering::Relaxed), 2);
    // A track the account may not play is not a matter of the token.
    assert_eq!(t.get(&s, "/asset", &[]).await.unwrap_err().0, ErrCode::Refused);
    assert_eq!(tokens.load(Ordering::Relaxed), 2);
}

// The pages asked for together all find the old token refused: one of them fetches the new one.
#[tokio::test]
async fn pages_refused_together_fetch_one_token() {
    let (tokens, refused) = (Arc::new(AtomicUsize::new(0)), Arc::new(tokio::sync::Barrier::new(4)));
    let n = tokens.clone();
    let base = serve(move |r| {
        let (n, refused) = (n.clone(), refused.clone());
        async move {
            if r.uri().path() == "/token" {
                let k = n.fetch_add(1, Ordering::Relaxed);
                return answer(200, json!({"access_token": format!("a{k}"), "expires_in": 3600}));
            }
            let at = offset(&r);
            if at > 0 && r.headers()["authorization"] == "Bearer a0" {
                refused.wait().await;
                return answer(401, json!({"subStatus": 11003}));
            }
            answer(200, json!({"totalNumberOfItems": 500, "items": (at..at + 100).map(song).collect::<Vec<_>>()}))
        }
    })
    .await;
    let (t, s, _) = signed_in("together", &base);
    assert_eq!(library::list(&t, &s, "likes").await.unwrap().len(), 500);
    assert_eq!(tokens.load(Ordering::Relaxed), 2);
}

// The address renewed gives another file (the account's quality fell): its bytes never go on from the first's.
#[tokio::test]
async fn another_file_at_the_renewed_address_is_not_spliced_in() {
    let resolves = Arc::new(AtomicUsize::new(0));
    let base = serve(move |r| {
        let n = resolves.clone();
        async move {
            let host = format!("http://{}", r.headers()["host"].to_str().unwrap());
            let size = match r.uri().path() {
                "/token" => return token(),
                "/tracks/1/playbackinfopostpaywall" => {
                    let k = n.fetch_add(1, Ordering::Relaxed);
                    let m = json!({"mimeType": "audio/flac", "encryptionType": "NONE", "urls": [format!("{host}/file{k}")]});
                    return answer(200, playback(m, "application/vnd.tidal.bts"));
                }
                "/file0" if r.headers()["range"] != "bytes=0-" => return answer(403, json!({})),
                "/file0" => 300_000,
                _ => 200_000,
            };
            let from: usize = r.headers()["range"].to_str().unwrap()[6..].trim_end_matches('-').parse().unwrap();
            let range = format!("bytes {from}-{}/{size}", size - 1);
            Response::builder().status(206).header("content-range", range).body(full(vec![1; size - from])).unwrap()
        }
    })
    .await;
    let (t, s, _) = signed_in("another", &base);
    let (r, _, _) = stream::open(&t, &s, "1", 1411).await.unwrap();
    assert_eq!(r.block(2).await, Err(ErrCode::Offline));
}

fn playback(manifest: Value, kind: &str) -> Value {
    json!({"assetPresentation": "FULL", "audioQuality": "LOSSLESS", "manifestMimeType": kind, "trackReplayGain": -7.5,
        "trackPeakAmplitude": 0.9, "manifest": STANDARD.encode(manifest.to_string())})
}

#[tokio::test]
async fn blocks_come_from_one_response_and_the_address_is_renewed() {
    let data: Arc<Vec<u8>> = Arc::new((0..300_000u32).map(|i| (i / 7) as u8).collect());
    let (gets, resolves) = (Arc::new(AtomicUsize::new(0)), Arc::new(AtomicUsize::new(0)));
    let (d, g, n) = (data.clone(), gets.clone(), resolves.clone());
    let base = serve(move |r| {
        let (d, g, n) = (d.clone(), g.clone(), n.clone());
        async move {
            let host = format!("http://{}", r.headers()["host"].to_str().unwrap());
            match r.uri().path() {
                "/token" => token(),
                "/tracks/1/playbackinfopostpaywall" => {
                    let k = n.fetch_add(1, Ordering::Relaxed);
                    let m = json!({"mimeType": "audio/flac", "encryptionType": "NONE", "urls": [format!("{host}/file{k}")]});
                    answer(200, playback(m, "application/vnd.tidal.bts"))
                }
                p => {
                    let k = g.fetch_add(1, Ordering::Relaxed);
                    if p == "/file0" && k >= 2 {
                        return answer(403, json!({}));
                    }
                    let from: usize = r.headers()["range"].to_str().unwrap()[6..].trim_end_matches('-').parse().unwrap();
                    Response::builder()
                        .status(206)
                        .header("content-range", format!("bytes {from}-{}/{}", d.len() - 1, d.len()))
                        .body(full(d[from..].to_vec()))
                        .unwrap()
                }
            }
        }
    })
    .await;
    let (t, s, _) = signed_in("blocks", &base);
    let (r, kbps, gain) = stream::open(&t, &s, "1", 1411).await.unwrap();
    assert_eq!((r.size(), kbps), (300_000, 1411));
    let gain = gain.unwrap();
    assert!(gain[0] == -7.5 && gain[2].is_nan());
    const B: usize = spot::cache::BLOCK;
    for b in 0..5 {
        assert_eq!(r.block(b as u64).await.unwrap(), data[b * B..(b + 1) * B], "block {b}");
    }
    assert_eq!(gets.load(Ordering::Relaxed), 1, "in order: one request");
    assert_eq!(r.block(9).await.unwrap(), data[9 * B..], "the last, short");
    assert_eq!(gets.load(Ordering::Relaxed), 2);
    assert_eq!(resolves.load(Ordering::Relaxed), 1);
    // The address has run out: a new one is asked for, and the block still comes.
    assert_eq!(r.block(2).await.unwrap(), data[2 * B..3 * B]);
    assert_eq!(resolves.load(Ordering::Relaxed), 2);
    assert_eq!(r.block(10).await.unwrap(), Vec::<u8>::new());
}

#[tokio::test]
async fn only_plain_files_play() {
    let base = serve(|r| async move {
        let plain = "application/vnd.tidal.bts";
        match r.uri().path() {
            "/token" => token(),
            "/tracks/1/playbackinfopostpaywall" => {
                answer(200, playback(json!({"mimeType": "audio/flac", "encryptionType": "OLD_AES", "urls": ["http://x/"]}), plain))
            }
            "/tracks/2/playbackinfopostpaywall" => answer(200, playback(json!({}), "application/dash+xml")),
            "/tracks/3/playbackinfopostpaywall" => answer(200, json!({"assetPresentation": "PREVIEW"})),
            "/tracks/4/playbackinfopostpaywall" => answer(404, json!({})),
            p => panic!("{p}"),
        }
    })
    .await;
    let (t, s, _) = signed_in("plain", &base);
    for (id, code) in [("1", ErrCode::Unplayable), ("2", ErrCode::Unplayable), ("3", ErrCode::Refused), ("4", ErrCode::Unplayable)] {
        assert_eq!(stream::open(&t, &s, id, 1411).await.err(), Some(code), "track {id}");
    }
}

#[test]
fn ids() {
    assert!(valid_id("77646168") && !valid_id("") && !valid_id("1/../2") && !valid_id("123456789012345678901"));
    assert!(valid_uuid(UUID) && !valid_uuid(&UUID.replace('-', "/")) && !valid_uuid(""));
}

#[tokio::test]
async fn remove_uses_unfiltered_positions_and_one_revision() {
    for changed in [false, true] {
        let deleted = Arc::new(AtomicUsize::new(0));
        let calls = deleted.clone();
        let base = serve(move |r| {
            let calls = calls.clone();
            async move {
                if r.uri().path() == "/token" {
                    return token();
                }
                if r.method() == hyper::Method::DELETE {
                    assert_eq!(r.uri().path(), format!("/playlists/{UUID}/items/0,2"));
                    assert_eq!(r.headers()["if-none-match"], "\"a\"");
                    calls.fetch_add(1, Ordering::Relaxed);
                    return answer(200, json!({}));
                }
                let first = offset(&r) == 0;
                let items = if first { json!([song(7), {"type":"video","item":{"id":7}}]) } else { json!([song(7)]) };
                let mut res = answer(200, json!({"items":items,"totalNumberOfItems":3}));
                res.headers_mut().insert("etag", if changed && !first { "\"b\"" } else { "\"a\"" }.parse().unwrap());
                res
            }
        }).await;
        let (t, s, _) = signed_in("remove", &base);
        let result = library::pl_edit(&t, &s, format!("{UUID}\x1f7\x1f0").as_bytes()).await;
        assert_eq!(result.is_ok(), !changed);
        assert_eq!(deleted.load(Ordering::Relaxed), usize::from(!changed));
    }
}

#[tokio::test]
async fn writes_reject_invalid_ids_and_report_missing_scope() {
    let base = serve(|r| async move {
        if r.uri().path() == "/token" {
            return token();
        }
        assert_eq!(r.uri().path(), "/users/7/favorites/tracks");
        assert_eq!(form(r).await, [("trackId".into(), "42".into())]);
        answer(403, json!({"subStatus":11004}))
    }).await;
    let (t, s, _) = signed_in("scope", &base);
    assert_eq!(library::like(&t, &s, b"../42\x1f1").await.unwrap_err().0, ErrCode::BadRequest);
    assert_eq!(library::pl_edit(&t, &s, b"42\x1f7\x1f1").await.unwrap_err().0, ErrCode::BadRequest);
    assert_eq!(library::like(&t, &s, b"42\x1f1").await.unwrap_err(), (ErrCode::Refused, "write_scope".into()));
}

#[tokio::test]
async fn follow_and_unfollow_artist() {
    let base = serve(|r| async move {
        if r.uri().path() == "/token" {
            return token();
        }
        if r.method() == hyper::Method::POST {
            assert_eq!(r.uri().path(), "/users/7/favorites/artists");
            assert_eq!(form(r).await, [("artistId".into(), "8".into())]);
        } else {
            assert_eq!(r.method(), hyper::Method::DELETE);
            assert_eq!(r.uri().path(), "/users/7/favorites/artists/8");
        }
        answer(200, json!({}))
    }).await;
    let (t, s, _) = signed_in("follow", &base);
    library::follow(&t, &s, b"8\x1f1").await.unwrap();
    library::follow(&t, &s, b"8\x1f0").await.unwrap();
}
