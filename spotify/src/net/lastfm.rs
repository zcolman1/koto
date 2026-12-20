//! `lastfm-signin` and `lastfm-send`: Last.fm's signed POSTs. The secrets (password, session key) come on stdin and
//! are never printed.
use super::feed::named_ref;
use super::{out, Done, Error, Net, MAX_DEPTH};
use md5::{Digest, Md5};
use quick_xml::events::{BytesStart, Event};
use quick_xml::Reader;
use serde::{Deserialize, Serialize};
use std::io::Write;
use url::form_urlencoded;

/// Last.fm's API address; `R1NET_LASTFM_URL` replaces it (tests).
pub const BASE: &str = "https://ws.audioscrobbler.com/2.0/";
/// The most stdin a job reads, in bytes.
pub const STDIN_MAX: usize = 64 << 10;
/// The most plays in one request.
pub const PLAYS_MAX: usize = 50;

/// One play, a line of `lastfm-send`'s stdin.
#[derive(Deserialize)]
struct Play {
    id: i64,
    artist: String,
    title: String,
    #[serde(default)]
    album: String,
    started: i64,
    duration_s: i64,
}

#[derive(Serialize)]
struct Session<'a> {
    name: &'a str,
    key: &'a str,
}

#[derive(Serialize)]
struct SessionLine<'a> {
    session: Session<'a>,
}

#[derive(Serialize)]
struct Scrobble {
    id: i64,
    ignored: u32,
}

#[derive(Serialize)]
struct ScrobbleLine {
    scrobble: Scrobble,
}

/// A call's signature: the parameters sorted by name, each name then value, then the secret, MD5 in hex. (`format`
/// and `callback` are never passed in.)
pub fn sign(params: &[(&str, &str)], secret: &str) -> String {
    let mut sorted: Vec<&(&str, &str)> = params.iter().collect();
    sorted.sort_by(|a, b| a.0.as_bytes().cmp(b.0.as_bytes()));
    let mut md5 = Md5::new();
    for (name, value) in sorted {
        md5.update(name.as_bytes());
        md5.update(value.as_bytes());
    }
    md5.update(secret.as_bytes());
    md5.finalize().iter().map(|b| format!("{b:02x}")).collect()
}

/// `params` signed and form-encoded, as the POST's body.
fn encode(params: &[(&str, &str)], secret: &str) -> String {
    let sig = sign(params, secret);
    let mut f = form_urlencoded::Serializer::new(String::new());
    for (name, value) in params {
        f.append_pair(name, value);
    }
    f.append_pair("api_sig", &sig).finish()
}

/// What an `<lfm>` answer holds that the jobs use.
#[derive(Default)]
struct Lfm {
    name: String,
    key: String,
    /// The `ignoredMessage` code of each `<scrobble>`, None when it has none.
    codes: Vec<Option<u32>>,
}

fn attr(e: &BytesStart, name: &[u8]) -> String {
    e.attributes()
        .flatten()
        .find(|a| a.key.as_ref() == name)
        .and_then(|a| a.unescape_value().ok())
        .map(|v| v.into_owned())
        .unwrap_or_default()
}

/// Reads an `<lfm>` answer: `status="failed"` is the `LastFm` error it carries, anything but XML with `status="ok"`
/// is the malformed error.
fn read(xml: &[u8]) -> Result<Lfm, Error> {
    let bad = |e: &dyn std::fmt::Display| Error::BadFeed(e.to_string());
    let mut r = Reader::from_reader(xml);
    let mut lfm = Lfm::default();
    let mut status = String::new();
    let mut error_code = None;
    let mut message = String::new();
    // The open elements' names, and the text of the innermost.
    let mut path: Vec<Vec<u8>> = Vec::new();
    let mut text = String::new();
    loop {
        let ev = r.read_event().map_err(|e| bad(&e))?;
        match ev {
            Event::Start(ref e) | Event::Empty(ref e) => {
                let start = matches!(ev, Event::Start(_));
                let name = e.name().as_ref().to_vec();
                match (path.last().map(Vec::as_slice), name.as_slice()) {
                    (None, b"lfm") => status = attr(e, b"status"),
                    (None, _) => return Err(bad(&"not an lfm answer")),
                    (Some(b"lfm"), b"error") => error_code = Some(attr(e, b"code")),
                    (Some(b"scrobbles"), b"scrobble") => lfm.codes.push(None),
                    (Some(b"scrobble"), b"ignoredMessage") => {
                        if let Some(c) = lfm.codes.last_mut() {
                            *c = Some(attr(e, b"code").parse().map_err(|_| bad(&"ignoredMessage code"))?);
                        }
                    }
                    _ => {}
                }
                text.clear();
                if start {
                    if path.len() == MAX_DEPTH {
                        return Err(bad(&"nested too deep"));
                    }
                    path.push(name);
                }
            }
            Event::Text(t) => text += &String::from_utf8_lossy(&t),
            Event::CData(t) => text += &String::from_utf8_lossy(&t),
            Event::GeneralRef(g) => match (g.resolve_char_ref(), named_ref(&g)) {
                (Ok(Some(c)), _) => text.push(c),
                (_, Some(s)) => text += s,
                _ => text += &format!("&{};", String::from_utf8_lossy(&g)),
            },
            Event::End(_) => {
                let name = path.pop().unwrap_or_default();
                let t = text.trim();
                match (path.last().map(Vec::as_slice), name.as_slice()) {
                    (Some(b"lfm"), b"error") => message = t.into(),
                    (Some(b"session"), b"name") => lfm.name = t.into(),
                    (Some(b"session"), b"key") => lfm.key = t.into(),
                    _ => {}
                }
                text.clear();
            }
            Event::Eof => break,
            _ => {}
        }
    }
    if !path.is_empty() {
        return Err(bad(&"cut short"));
    }
    match (status.as_str(), error_code) {
        ("failed", Some(code)) => Err(Error::LastFm { code: code.parse().map_err(|_| bad(&"error code"))?, message }),
        ("ok", _) => Ok(lfm),
        _ => Err(bad(&"not an lfm answer")),
    }
}

/// The session's name and key from `auth.getMobileSession`'s answer.
pub fn parse_session(xml: &[u8]) -> Result<(String, String), Error> {
    let lfm = read(xml)?;
    if lfm.name.is_empty() || lfm.key.is_empty() {
        return Err(Error::BadFeed("no session".into()));
    }
    Ok((lfm.name, lfm.key))
}

/// The `ignoredMessage` code of each play from `track.scrobble`'s answer; its count must be that of the `n` plays sent.
pub fn parse_scrobbles(xml: &[u8], n: usize) -> Result<Vec<u32>, Error> {
    let lfm = read(xml)?;
    let codes: Option<Vec<u32>> = lfm.codes.into_iter().collect();
    match codes {
        Some(codes) if codes.len() == n => Ok(codes),
        _ => Err(Error::BadFeed(format!("not {n} scrobbles"))),
    }
}

/// POSTs `params` signed to `base` and answers the body; a failed `lfm` answer is an error whatever the HTTP status.
async fn call<T>(
    net: &Net,
    base: &str,
    secret: &str,
    params: &[(&str, &str)],
    parse: impl Fn(&[u8]) -> Result<T, Error>,
) -> Result<T, Error> {
    let (status, body) = net.post(base, encode(params, secret)).await?;
    match parse(&body) {
        // An error page of some proxy's: the status says more than "malformed".
        Err(Error::BadFeed(_)) if !status.is_success() => Err(Error::Http(status.as_u16())),
        r => r,
    }
}

/// `signin`: stdin is the username, a newline and the password. Answers the session.
pub async fn signin(net: &Net, base: &str, key: &str, secret: &str, stdin: &str, w: &mut dyn Write) -> Result<Done, Error> {
    if key.is_empty() || secret.is_empty() {
        return Err(Error::NoKey);
    }
    let usage = || Error::Usage("stdin: the username, a newline and the password".into());
    let (user, password) = stdin.split_once('\n').ok_or_else(usage)?;
    let password = password.strip_suffix('\n').unwrap_or(password);
    if user.is_empty() || password.is_empty() {
        return Err(usage());
    }
    let params =
        [("method", "auth.getMobileSession"), ("username", user), ("password", password), ("api_key", key)];
    let (name, sk) = call(net, base, secret, &params, parse_session).await?;
    out::line(w, &SessionLine { session: Session { name: &name, key: &sk } })?;
    Ok(Done::Count(1))
}

/// `send`: stdin is the session key, then a JSON play a line. Answers a line per play.
pub async fn send(net: &Net, base: &str, key: &str, secret: &str, stdin: &str, w: &mut dyn Write) -> Result<Done, Error> {
    if key.is_empty() || secret.is_empty() {
        return Err(Error::NoKey);
    }
    let usage = |d: &str| Error::Usage(format!("stdin: {d}"));
    if stdin.len() > STDIN_MAX {
        return Err(usage("over 64 KB"));
    }
    let mut lines = stdin.lines();
    let sk = lines.next().filter(|l| !l.is_empty()).ok_or_else(|| usage("the session key, then a play a line"))?;
    let mut plays = Vec::new();
    for line in lines.filter(|l| !l.trim().is_empty()) {
        if plays.len() == PLAYS_MAX {
            return Err(usage("over 50 plays"));
        }
        plays.push(serde_json::from_str::<Play>(line).map_err(|e| usage(&format!("a play: {e}")))?);
    }
    if plays.is_empty() {
        return Err(usage("no plays"));
    }
    // The values as text, to borrow from.
    let numbers: Vec<(String, String)> =
        plays.iter().map(|p| (p.started.to_string(), p.duration_s.to_string())).collect();
    let mut fields: Vec<(String, &str)> = Vec::new();
    for (i, (p, (started, duration))) in plays.iter().zip(&numbers).enumerate() {
        fields.push((format!("artist[{i}]"), &p.artist));
        fields.push((format!("track[{i}]"), &p.title));
        if !p.album.is_empty() {
            fields.push((format!("album[{i}]"), &p.album));
        }
        fields.push((format!("timestamp[{i}]"), started));
        fields.push((format!("duration[{i}]"), duration));
    }
    let mut params = vec![("method", "track.scrobble"), ("api_key", key), ("sk", sk)];
    params.extend(fields.iter().map(|(n, v)| (n.as_str(), *v)));
    let codes = call(net, base, secret, &params, |b| parse_scrobbles(b, plays.len())).await?;
    for (p, ignored) in plays.iter().zip(codes) {
        out::line(w, &ScrobbleLine { scrobble: Scrobble { id: p.id, ignored } })?;
    }
    Ok(Done::Count(plays.len()))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::testing::{full, serve};
    use crate::net::{Done, Error, Net};
    use http_body_util::BodyExt;
    use hyper::Response;
    use std::sync::{Arc, Mutex};

    const OK: &str = r#"<?xml version="1.0" encoding="utf-8"?><lfm status="ok"><scrobbles accepted="2" ignored="0">
        <scrobble><track corrected="0">A</track><artist corrected="0">B</artist><ignoredMessage code="0"></ignoredMessage></scrobble>
        <scrobble><track corrected="0">C</track><artist corrected="0">D</artist><ignoredMessage code="0"></ignoredMessage></scrobble>
        </scrobbles></lfm>"#;
    const SESSION: &str = r#"<lfm status="ok"><session><name>colman</name><key>SK123</key><subscriber>0</subscriber></session></lfm>"#;
    const FAILED: &str = r#"<lfm status="failed"><error code="9">Invalid session key &amp; so on</error></lfm>"#;

    fn one(code: &str) -> String {
        format!(
            r#"<lfm status="ok"><scrobbles accepted="0" ignored="1"><scrobble><track>A</track><ignoredMessage code="{code}">x</ignoredMessage></scrobble></scrobbles></lfm>"#
        )
    }

    #[test]
    fn lastfm_sign_matches_known_values() {
        let p = [("username", "colman"), ("password", "a&b+c d%"), ("method", "auth.getMobileSession"), ("api_key", "KEY")];
        assert_eq!(sign(&p, "SECRET"), "7038861a894931cad18ad4c26575ab4b");
        let p = [
            ("album[0]", "Divide"),
            ("api_key", "KEY"),
            ("artist[0]", "Beyonc\u{e9} & \"Jay\""),
            ("duration[0]", "200"),
            ("method", "track.scrobble"),
            ("sk", "SK"),
            ("timestamp[0]", "1700000000"),
            ("track[0]", "D\u{e9}j\u{e0}"),
        ];
        assert_eq!(sign(&p, "SECRET"), "c9a5701c56961ceb3733943b0cc5f75d");
        let mut rev = p;
        rev.reverse();
        assert_eq!(sign(&rev, "SECRET"), "c9a5701c56961ceb3733943b0cc5f75d");
    }

    #[test]
    fn lastfm_parse_scrobbles() {
        assert_eq!(parse_scrobbles(OK.as_bytes(), 2), Ok(vec![0, 0]));
        assert_eq!(parse_scrobbles(one("3").as_bytes(), 1), Ok(vec![3]));
        assert_eq!(parse_scrobbles(one("5").as_bytes(), 1), Ok(vec![5]));
        assert_eq!(
            parse_scrobbles(FAILED.as_bytes(), 1),
            Err(Error::LastFm { code: 9, message: "Invalid session key & so on".into() })
        );
        assert!(matches!(parse_scrobbles(b"<html>nope", 1), Err(Error::BadFeed(_))));
        assert!(matches!(parse_scrobbles(b"not xml at all", 1), Err(Error::BadFeed(_))));
        // A count unlike the plays sent.
        assert!(matches!(parse_scrobbles(OK.as_bytes(), 3), Err(Error::BadFeed(_))));
        assert!(matches!(parse_scrobbles(OK.as_bytes(), 1), Err(Error::BadFeed(_))));
        let deep = format!("<lfm status=\"ok\">{}", "<a>".repeat(40));
        assert_eq!(parse_scrobbles(deep.as_bytes(), 1), Err(Error::BadFeed("nested too deep".into())));
    }

    #[test]
    fn lastfm_parse_session() {
        assert_eq!(parse_session(SESSION.as_bytes()), Ok(("colman".into(), "SK123".into())));
        let e4 = r#"<lfm status="failed"><error code="4">Invalid authentication token supplied</error></lfm>"#;
        assert_eq!(
            parse_session(e4.as_bytes()),
            Err(Error::LastFm { code: 4, message: "Invalid authentication token supplied".into() })
        );
        assert!(matches!(parse_session(br#"<lfm status="ok"></lfm>"#), Err(Error::BadFeed(_))));
    }

    /// (the body as received, the content type) of each request the server saw.
    type Seen = Arc<Mutex<Vec<(String, String)>>>;

    async fn server(status: u16, body: String) -> (String, Seen) {
        let seen: Seen = Arc::default();
        let s = seen.clone();
        let base = serve(move |req| {
            let s = s.clone();
            let body = body.clone();
            async move {
                let kind = req.headers().get("content-type").and_then(|v| v.to_str().ok()).unwrap_or("").to_string();
                let got = req.into_body().collect().await.unwrap().to_bytes();
                s.lock().unwrap().push((String::from_utf8(got.to_vec()).unwrap(), kind));
                Response::builder().status(status).body(full(body)).unwrap()
            }
        })
        .await;
        (base, seen)
    }

    fn form(body: &str) -> Vec<(String, String)> {
        url::form_urlencoded::parse(body.as_bytes()).into_owned().collect()
    }

    fn get<'a>(f: &'a [(String, String)], k: &str) -> Option<&'a str> {
        f.iter().find(|(n, _)| n == k).map(|(_, v)| v.as_str())
    }

    /// The signature `f` carries is the one `sign` gives its other parameters.
    fn signed(f: &[(String, String)], secret: &str) -> bool {
        let rest: Vec<(&str, &str)> =
            f.iter().filter(|(n, _)| n != "api_sig").map(|(n, v)| (n.as_str(), v.as_str())).collect();
        get(f, "api_sig") == Some(sign(&rest, secret).as_str())
    }

    #[tokio::test]
    async fn lastfm_signin_posts_signed_form() {
        let (base, seen) = server(200, SESSION.into()).await;
        let mut out = Vec::new();
        let r = signin(&Net::new(), &base, "KEY", "SECRET", "colman\na&b+c d%\n", &mut out).await;
        assert_eq!(r, Ok(Done::Count(1)));
        let out = String::from_utf8(out).unwrap();
        assert_eq!(out, "{\"session\":{\"name\":\"colman\",\"key\":\"SK123\"}}\n");
        assert!(!out.contains("a&b"));
        let seen = seen.lock().unwrap();
        assert_eq!(seen.len(), 1);
        assert_eq!(seen[0].1, "application/x-www-form-urlencoded");
        let f = form(&seen[0].0);
        assert_eq!(get(&f, "password"), Some("a&b+c d%"));
        assert_eq!(get(&f, "username"), Some("colman"));
        assert_eq!(get(&f, "method"), Some("auth.getMobileSession"));
        assert_eq!(get(&f, "api_key"), Some("KEY"));
        assert_eq!(get(&f, "format"), None);
        assert!(signed(&f, "SECRET"));
    }

    #[tokio::test]
    async fn lastfm_signin_errors() {
        let (base, _) = server(403, r#"<lfm status="failed"><error code="4">Invalid</error></lfm>"#.into()).await;
        let r = signin(&Net::new(), &base, "KEY", "SECRET", "u\np", &mut Vec::new()).await;
        assert_eq!(r, Err(Error::LastFm { code: 4, message: "Invalid".into() }));
        let r = signin(&Net::new(), &base, "", "SECRET", "u\np", &mut Vec::new()).await;
        assert_eq!(r, Err(Error::NoKey));
        let r = signin(&Net::new(), &base, "KEY", "", "u\np", &mut Vec::new()).await;
        assert_eq!(r, Err(Error::NoKey));
        let r = signin(&Net::new(), &base, "KEY", "SECRET", "just a name", &mut Vec::new()).await;
        assert!(matches!(r, Err(Error::Usage(_))));
        // The error line does not carry the password.
        assert_eq!(Error::LastFm { code: 4, message: "Invalid".into() }.detail(), "4: Invalid");
        assert_eq!(Error::NoKey.code(), "no_key");
    }

    fn play(id: u32, album: &str) -> String {
        format!(
            r#"{{"id":{id},"artist":"Beyoncé & \"Jay\"","title":"Déjà","album":"{album}","started":1700000000,"duration_s":200}}"#
        )
    }

    #[tokio::test]
    async fn lastfm_send_posts_signed_batch() {
        let (base, seen) = server(200, OK.into()).await;
        let stdin = format!("SK\n{}\n{}\n", play(7, "Divide"), play(9, ""));
        let mut out = Vec::new();
        let r = send(&Net::new(), &base, "KEY", "SECRET", &stdin, &mut out).await;
        assert_eq!(r, Ok(Done::Count(2)));
        let out = String::from_utf8(out).unwrap();
        assert_eq!(out, "{\"scrobble\":{\"id\":7,\"ignored\":0}}\n{\"scrobble\":{\"id\":9,\"ignored\":0}}\n");
        let f = form(&seen.lock().unwrap()[0].0);
        assert_eq!(get(&f, "method"), Some("track.scrobble"));
        assert_eq!(get(&f, "sk"), Some("SK"));
        assert_eq!(get(&f, "artist[0]"), Some("Beyonc\u{e9} & \"Jay\""));
        assert_eq!(get(&f, "track[1]"), Some("D\u{e9}j\u{e0}"));
        assert_eq!(get(&f, "timestamp[0]"), Some("1700000000"));
        assert_eq!(get(&f, "duration[1]"), Some("200"));
        assert_eq!(get(&f, "album[0]"), Some("Divide"));
        assert_eq!(get(&f, "album[1]"), None);
        assert_eq!(get(&f, "format"), None);
        assert!(signed(&f, "SECRET"));
    }

    #[tokio::test]
    async fn lastfm_send_ignored_codes_pass_through() {
        let body = OK.replacen(r#"code="0""#, r#"code="3""#, 1);
        let (base, _) = server(200, body).await;
        let stdin = format!("SK\n{}\n{}\n", play(1, "x"), play(2, "x"));
        let mut out = Vec::new();
        assert_eq!(send(&Net::new(), &base, "KEY", "SECRET", &stdin, &mut out).await, Ok(Done::Count(2)));
        assert_eq!(
            String::from_utf8(out).unwrap(),
            "{\"scrobble\":{\"id\":1,\"ignored\":3}}\n{\"scrobble\":{\"id\":2,\"ignored\":0}}\n"
        );
    }

    #[tokio::test]
    async fn lastfm_send_failures() {
        let stdin = format!("SK\n{}\n", play(1, "x"));
        // A failed answer under a 403 is Last.fm's error, not a network one; nothing is printed.
        let (base, _) = server(403, FAILED.into()).await;
        let mut out = Vec::new();
        let r = send(&Net::new(), &base, "KEY", "SECRET", &stdin, &mut out).await;
        assert!(matches!(r, Err(Error::LastFm { code: 9, .. })));
        assert!(out.is_empty());
        // Not XML, or the wrong count: malformed, nothing printed.
        let (base, _) = server(200, "<html>".into()).await;
        let r = send(&Net::new(), &base, "KEY", "SECRET", &stdin, &mut out).await;
        assert!(matches!(r, Err(Error::BadFeed(_))));
        let (base, _) = server(200, OK.into()).await;
        let r = send(&Net::new(), &base, "KEY", "SECRET", &stdin, &mut out).await;
        assert!(matches!(r, Err(Error::BadFeed(_))));
        assert!(out.is_empty());
        // An error page with no Last.fm answer in it keeps its status.
        let (base, _) = server(502, "<html>bad gateway</html>".into()).await;
        let r = send(&Net::new(), &base, "KEY", "SECRET", &stdin, &mut out).await;
        assert_eq!(r, Err(Error::Http(502)));
        // No key.
        let r = send(&Net::new(), &base, "", "", &stdin, &mut out).await;
        assert_eq!(r, Err(Error::NoKey));
    }

    #[tokio::test]
    async fn lastfm_send_refuses_bad_stdin() {
        let (base, seen) = server(200, OK.into()).await;
        let net = Net::new();
        let mut w = Vec::new();
        // Over 64 KB.
        let big = format!("SK\n{}\n", "x".repeat(65536));
        assert!(matches!(send(&net, &base, "KEY", "SECRET", &big, &mut w).await, Err(Error::Usage(_))));
        // Over 50 plays.
        let many = format!("SK\n{}", format!("{}\n", play(1, "a")).repeat(51));
        assert!(matches!(send(&net, &base, "KEY", "SECRET", &many, &mut w).await, Err(Error::Usage(_))));
        let fifty = format!("SK\n{}", format!("{}\n", play(1, "a")).repeat(50));
        assert!(!matches!(send(&net, &base, "KEY", "SECRET", &fifty, &mut w).await, Err(Error::Usage(_))));
        // A line that is not JSON; no plays; no key line.
        assert!(matches!(send(&net, &base, "KEY", "SECRET", "SK\nnot json\n", &mut w).await, Err(Error::Usage(_))));
        assert!(matches!(send(&net, &base, "KEY", "SECRET", "SK\n", &mut w).await, Err(Error::Usage(_))));
        assert!(matches!(send(&net, &base, "KEY", "SECRET", "", &mut w).await, Err(Error::Usage(_))));
        // Only the 50 reached the server; the usage error does not echo the session key.
        assert_eq!(seen.lock().unwrap().len(), 1);
        let e = send(&net, &base, "KEY", "SECRET", "SESSIONKEY\nnot json\n", &mut w).await.unwrap_err();
        assert!(!e.detail().contains("SESSIONKEY"));
    }

    #[tokio::test]
    async fn lastfm_post_does_not_follow_redirects() {
        let base = serve(|_| async {
            Response::builder().status(302).header("location", "http://127.0.0.1:1/").body(full("")).unwrap()
        })
        .await;
        let r = Net::new().post(&base, "a=b".into()).await;
        assert!(matches!(r, Err(Error::Network(_))));
    }

    #[tokio::test]
    async fn lastfm_post_ends_at_the_deadline() {
        // An answer that never comes whole, within the stall time: `deadline`.
        let base = serve(|_| async { Response::new(crate::net::testing::stalling("<lfm")) }).await;
        let mut net = Net::new();
        net.deadline = std::time::Duration::from_millis(300);
        let t = std::time::Instant::now();
        let r = net.post(&base, "a=b".into()).await;
        assert_eq!(r, Err(Error::Deadline(0)));
        assert!(t.elapsed() < std::time::Duration::from_secs(3), "{:?}", t.elapsed());
    }
}
