//! `feed <url>`: an RSS feed's show and its audio episodes.
use super::{out, Done, Error, Net, MAX_DEPTH};
use quick_xml::events::{attributes::Attribute, BytesStart, Event};
use quick_xml::Reader;
use serde::Serialize;
use std::collections::HashSet;
use std::io::Write;

#[derive(Debug, Default, Serialize)]
pub struct Show {
    pub title: String,
    pub author: String,
    pub artwork: String,
}

#[derive(Clone, Debug, Default, Serialize)]
pub struct Episode {
    pub guid: String,
    pub title: String,
    /// Unix seconds, 0 unknown.
    pub published: i64,
    /// 0 unknown.
    pub duration_ms: u64,
    pub url: String,
    /// The enclosure's length, 0 unknown.
    pub size: u64,
    #[serde(rename = "type")]
    pub kind: String,
}

#[derive(Serialize)]
struct ShowLine<'a> {
    show: &'a Show,
}

#[derive(Serialize)]
struct EpLine<'a> {
    ep: &'a Episode,
}

/// Each episode's line is written as its item is read, so memory goes with an item, not with the feed. The show
/// line comes first, so the XML is read twice: for the show's fields (up to the first item when they are all
/// there before it, as usual; else to the channel's end), then for the episodes. A feed found malformed after some
/// episode lines still ends with the error line: the app takes the episodes only once the done line came.
pub async fn run(net: &Net, url: &str, w: &mut dyn Write) -> Result<Done, Error> {
    let xml = utf8(net.fetch(url).await?);
    let show = read(&xml, None)?;
    out::line(w, &ShowLine { show: &show })?;
    let mut count = 0;
    read(
        &xml,
        Some(&mut |ep: &Episode| {
            count += 1;
            out::line(w, &EpLine { ep })
        }),
    )?;
    Ok(Done::Count(count))
}

/// The feed as UTF-8: one that says it is Latin-1 (read as Windows-1252, as browsers do) and is not UTF-8 is converted. UTF-8 under a
/// wrong label with a few bad bytes is left as it is: most of its characters are good.
fn utf8(xml: Vec<u8>) -> Vec<u8> {
    // 0x80 to 0x9F; the five codes it leaves out as they are.
    const HIGH: [char; 32] = [
        '\u{20ac}', '\u{81}', '\u{201a}', '\u{192}', '\u{201e}', '\u{2026}', '\u{2020}', '\u{2021}', '\u{2c6}', '\u{2030}',
        '\u{160}', '\u{2039}', '\u{152}', '\u{8d}', '\u{17d}', '\u{8f}', '\u{90}', '\u{2018}', '\u{2019}', '\u{201c}',
        '\u{201d}', '\u{2022}', '\u{2013}', '\u{2014}', '\u{2dc}', '\u{2122}', '\u{161}', '\u{203a}', '\u{153}', '\u{9d}',
        '\u{17e}', '\u{178}',
    ];
    let head = String::from_utf8_lossy(&xml[..xml.len().min(200)]).to_ascii_lowercase();
    let decl = head.split_once("?>").map_or("", |(d, _)| d);
    if !["iso-8859-1", "windows-1252"].iter().any(|e| decl.contains(e)) {
        return xml;
    }
    let (mut good, mut bad) = (0, 0);
    for c in xml.utf8_chunks() {
        good += c.valid().chars().filter(|c| !c.is_ascii()).count();
        bad += usize::from(!c.invalid().is_empty());
    }
    if bad <= good {
        return xml;
    }
    let mut s = String::with_capacity(xml.len() + xml.len() / 8);
    s.extend(xml.iter().map(|&b| if (0x80..0xa0).contains(&b) { HIGH[b as usize - 0x80] } else { b as char }));
    s.into_bytes()
}

/// Something done with each episode as it is read.
type OnEpisode<'a> = &'a mut dyn FnMut(&Episode) -> Result<(), Error>;

/// Reads the feed: the show, and with `on_ep` each episode with an audio enclosure in the feed's order (a guid
/// seen before is skipped). Without `on_ep` it stops at the first item once the show's fields are all known.
fn read(xml: &[u8], mut on_ep: Option<OnEpisode>) -> Result<Show, Error> {
    let bad = |e: &dyn std::fmt::Display| Error::BadFeed(e.to_string());
    let mut r = Reader::from_reader(xml);
    r.config_mut().allow_dangling_amp = true; // ("Q & A" unescaped)
    let mut show = Show::default();
    let mut image_url = String::new();
    let mut guids = HashSet::new();
    // The open elements' names, the text of the innermost, and the item being read.
    let mut path: Vec<Vec<u8>> = Vec::new();
    let mut text = String::new();
    let mut item: Option<Episode> = None;
    let mut channel = false;
    loop {
        let ev = r.read_event().map_err(|e| bad(&e))?;
        match ev {
            Event::Start(ref e) | Event::Empty(ref e) => {
                let start = matches!(ev, Event::Start(_));
                let name = e.name().as_ref().to_vec();
                if path.is_empty() && name != b"rss" {
                    return Err(bad(&"not an RSS feed"));
                }
                match (path.last().map(Vec::as_slice), name.as_slice()) {
                    (Some(b"rss"), b"channel") => channel = true,
                    (Some(b"channel"), b"item") if start => {
                        if on_ep.is_some() {
                            item = Some(Episode::default());
                        } else if !show.title.is_empty()
                            && !show.author.is_empty()
                            && !(show.artwork.is_empty() && image_url.is_empty())
                        {
                            return Ok(with_artwork(show, image_url));
                        }
                    }
                    (Some(b"channel"), b"itunes:image") => show.artwork = attr(e, b"href"),
                    (Some(b"item"), b"enclosure") => {
                        if let Some(ep) = item.as_mut().filter(|ep| ep.url.is_empty()) {
                            enclosure(e, ep);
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
                // An HTML entity (&nbsp;...) as written.
                _ => text += &format!("&{};", String::from_utf8_lossy(&g)),
            },
            Event::End(_) => {
                let name = path.pop().unwrap_or_default();
                let parent = path.last().map(Vec::as_slice);
                let t = text.trim();
                match (parent, name.as_slice()) {
                    (Some(b"channel"), b"title") => show.title = t.into(),
                    (Some(b"channel"), b"itunes:author") => show.author = t.into(),
                    (Some(b"image"), b"url") if path.len() == 3 => image_url = t.into(),
                    (Some(b"channel"), b"item") => {
                        if let Some(mut ep) = item.take().filter(|ep| !ep.url.is_empty()) {
                            if ep.guid.is_empty() {
                                ep.guid = ep.url.clone();
                            }
                            if guids.insert(ep.guid.clone()) {
                                if let Some(f) = on_ep.as_mut() {
                                    f(&ep)?;
                                }
                            }
                        }
                    }
                    (Some(b"item"), field) => {
                        if let Some(ep) = item.as_mut() {
                            match field {
                                b"title" => ep.title = t.into(),
                                b"guid" => ep.guid = t.into(),
                                b"pubDate" => ep.published = rfc2822(t),
                                b"itunes:duration" => ep.duration_ms = duration_s(t).saturating_mul(1000),
                                _ => {}
                            }
                        }
                    }
                    _ => {}
                }
                text.clear();
            }
            Event::Eof => break,
            _ => {}
        }
    }
    if !path.is_empty() {
        return Err(bad(&"the feed ends early"));
    }
    if !channel {
        return Err(bad(&"no channel"));
    }
    Ok(with_artwork(show, image_url))
}

/// The show, its artwork `<image><url>` when it has no `itunes:image`.
fn with_artwork(mut show: Show, image_url: String) -> Show {
    if show.artwork.is_empty() {
        show.artwork = image_url;
    }
    show
}

/// An attribute's value, "" when absent.
fn attr(e: &BytesStart, name: &[u8]) -> String {
    match e.try_get_attribute(name) {
        Ok(Some(a)) => attr_text(&a),
        _ => String::new(),
    }
}

/// An attribute's value; as written when it does not unescape (a bare `&` in an address).
pub(super) fn attr_text(a: &Attribute) -> String {
    match a.unescape_value() {
        Ok(v) => v.trim().to_string(),
        Err(_) => String::from_utf8_lossy(&a.value).trim().to_string(),
    }
}

/// XML's own named references.
pub(super) fn named_ref(name: &[u8]) -> Option<&'static str> {
    Some(match name {
        b"amp" => "&",
        b"lt" => "<",
        b"gt" => ">",
        b"quot" => "\"",
        b"apos" => "'",
        _ => return None,
    })
}

/// Fills `ep` from an audio enclosure (by its type, or by its address's extension without one); others are left.
fn enclosure(e: &BytesStart, ep: &mut Episode) {
    let url = attr(e, b"url");
    let mut kind = attr(e, b"type").to_ascii_lowercase();
    if kind.is_empty() {
        let path = url.split(['?', '#']).next().unwrap_or("");
        let ext = path.rsplit_once('.').map(|(_, x)| x.to_ascii_lowercase()).unwrap_or_default();
        kind = match ext.as_str() {
            "mp3" => "audio/mpeg",
            "m4a" | "m4b" => "audio/mp4",
            "aac" => "audio/aac",
            "ogg" | "oga" => "audio/ogg",
            "opus" => "audio/opus",
            "flac" => "audio/flac",
            _ => "",
        }
        .into();
    }
    if url.is_empty() || !kind.starts_with("audio/") {
        return;
    }
    ep.size = attr(e, b"length").parse().unwrap_or(0);
    ep.url = url;
    ep.kind = kind;
}

/// itunes:duration in seconds: `s`, `m:s` or `h:m:s` (a fraction ignored); 0 when unreadable.
fn duration_s(s: &str) -> u64 {
    let whole = s.split('.').next().unwrap_or("");
    let parts: Vec<&str> = whole.split(':').collect();
    if parts.len() > 3 {
        return 0;
    }
    let mut secs = 0u64;
    for p in parts {
        match p.trim().parse::<u64>() {
            Ok(n) if !p.trim().starts_with('+') => secs = secs.saturating_mul(60).saturating_add(n),
            _ => return 0,
        }
    }
    secs
}

/// An RFC 2822 date (`[Tue, ]10 Jun 2003 04:00[:00] GMT|+hhmm`) in Unix seconds; 0 when unreadable. Lenient:
/// the weekday is not checked and an unknown zone counts as UTC.
fn rfc2822(s: &str) -> i64 {
    let s = s.split_once(',').map_or(s, |(_, rest)| rest);
    let mut f = s.split_whitespace();
    let (Some(day), Some(mon), Some(year), Some(time)) = (f.next(), f.next(), f.next(), f.next()) else {
        return 0;
    };
    const MONTHS: [&str; 12] = ["jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"];
    let mon = mon.get(..3).map(str::to_ascii_lowercase);
    let Some(m) = MONTHS.iter().position(|&x| Some(x) == mon.as_deref()) else {
        return 0;
    };
    let (Ok(d), Ok(mut y)) = (day.parse::<i64>(), year.parse::<i64>()) else {
        return 0;
    };
    if y < 50 {
        y += 2000;
    } else if y < 1000 {
        y += 1900;
    }
    let hms: Vec<i64> = time.split(':').map(|x| x.parse().unwrap_or(-1)).collect();
    let (h, min, sec) = match hms[..] {
        [h, m] => (h, m, 0),
        [h, m, s] => (h, m, s),
        _ => return 0,
    };
    if !(1900..=9999).contains(&y)
        || !(1..=31).contains(&d)
        || !(0..24).contains(&h)
        || !(0..60).contains(&min)
        || !(0..=60).contains(&sec)
    {
        return 0;
    }
    let zone = f.next().unwrap_or("");
    let offset_min = match zone.as_bytes() {
        [sign @ (b'+' | b'-'), digits @ ..] if digits.len() == 4 && digits.iter().all(u8::is_ascii_digit) => {
            let n = |i: usize| (digits[i] - b'0') as i64;
            let m = (n(0) * 10 + n(1)) * 60 + n(2) * 10 + n(3);
            if *sign == b'-' {
                -m
            } else {
                m
            }
        }
        _ => match zone.to_ascii_uppercase().as_str() {
            "EDT" => -4 * 60,
            "EST" | "CDT" => -5 * 60,
            "CST" | "MDT" => -6 * 60,
            "MST" | "PDT" => -7 * 60,
            "PST" => -8 * 60,
            _ => 0,
        },
    };
    days_from_civil(y, m as i64 + 1, d) * 86400 + h * 3600 + min * 60 + sec - offset_min * 60
}

/// Days from 1970-01-01 to a date of the proleptic Gregorian calendar (Howard Hinnant's algorithm).
fn days_from_civil(y: i64, m: i64, d: i64) -> i64 {
    let y = if m <= 2 { y - 1 } else { y };
    let era = y.div_euclid(400);
    let yoe = y - era * 400;
    let mp = (m + 9) % 12;
    let doy = (153 * mp + 2) / 5 + d - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    era * 146097 + doe - 719468
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::testing::{full, serve};
    use crate::net::{Done, Error, Net, FEED_MAX};
    use bytes::Bytes;
    use http_body_util::{BodyExt, StreamBody};
    use hyper::body::Frame;
    use hyper::Response;

    const FEED: &[u8] = include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/net/feed.xml"));
    const DUP: &[u8] = include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/net/feed-dup.xml"));
    const BAD: &[u8] = include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/net/feed-bad.xml"));

    /// The show and every episode, as `run` writes them.
    fn parse(xml: &[u8]) -> Result<(Show, Vec<Episode>), Error> {
        let show = read(xml, None)?;
        let mut eps = Vec::new();
        read(
            xml,
            Some(&mut |ep: &Episode| {
                eps.push(ep.clone());
                Ok(())
            }),
        )?;
        Ok((show, eps))
    }

    #[tokio::test]
    async fn feed_parses_rss_itunes() {
        let (show, eps) = parse(FEED).unwrap();
        assert_eq!(show.title, "Tom & Jerry\u{2019}s Show");
        assert_eq!(show.author, "Example Media");
        assert_eq!(show.artwork, "https://example.com/cover.jpg");
        // The video and the item without an enclosure are skipped.
        assert_eq!(eps.len(), 3);
        let e = &eps[0];
        assert_eq!((e.guid.as_str(), e.title.as_str()), ("ep-1", "Seconds only"));
        assert_eq!((e.published, e.duration_ms, e.size), (1055217600, 754_000, 12345678));
        assert_eq!((e.url.as_str(), e.kind.as_str()), ("https://example.com/ep1.mp3", "audio/mpeg"));
        let e = &eps[1];
        assert_eq!((e.guid.as_str(), e.title.as_str()), ("ep-2", "Minutes & seconds"));
        assert_eq!((e.published, e.duration_ms, e.size), (1055341815, 754_000, 0));
        assert_eq!(e.kind, "audio/x-m4a");
        let e = &eps[2];
        // No guid: the enclosure address stands in.
        assert_eq!((e.guid.as_str(), e.title.as_str()), ("https://example.com/ep3.mp3", "Hours, no guid"));
        assert_eq!((e.published, e.duration_ms, e.size), (1055460723, 3_723_000, 42));

        // The job over HTTP: the show line, an ep line per episode, and the count.
        let base = serve(|_| async { Response::new(full(FEED)) }).await;
        let mut out = Vec::new();
        let done = run(&Net::new(), &format!("{base}/feed.xml"), &mut out).await.unwrap();
        assert_eq!(done, Done::Count(3));
        let out = String::from_utf8(out).unwrap();
        let lines: Vec<&str> = out.lines().collect();
        assert_eq!(lines.len(), 4);
        assert_eq!(
            lines[0],
            r#"{"show":{"title":"Tom & Jerry’s Show","author":"Example Media","artwork":"https://example.com/cover.jpg"}}"#
        );
        assert_eq!(
            lines[1],
            r#"{"ep":{"guid":"ep-1","title":"Seconds only","published":1055217600,"duration_ms":754000,"url":"https://example.com/ep1.mp3","size":12345678,"type":"audio/mpeg"}}"#
        );
    }

    #[test]
    fn feed_odd_dates_and_durations() {
        assert_eq!(duration_s("1:02:03.5"), 3723);
        assert_eq!(duration_s(" 05:00 "), 300);
        for bad in ["", "abc", "1:2:3:4", "-5", "+5", "1::2"] {
            assert_eq!(duration_s(bad), 0, "{bad}");
        }
        assert_eq!(rfc2822("Tue, 10 Jun 03 04:00 EST"), 1055235600);
        assert_eq!(rfc2822("Tue, 10 Jun 2003 04:00:00 +0000 (UTC)"), 1055217600);
        assert_eq!(rfc2822("10 june 2003 04:00:00 Z"), 1055217600);
        for bad in [
            "",
            "yesterday",
            "2003-06-10T04:00:00Z",
            "Tue, 32 Jun 2003 04:00:00 GMT",
            "10 Jun 2003 25:00 GMT",
            "10 Jun 99999999999999 04:00 GMT",
            "10 Ju\u{e9} 2003 04:00 GMT",
        ] {
            assert_eq!(rfc2822(bad), 0, "{bad}");
        }
    }

    #[test]
    fn feed_nested_too_deep_is_bad_feed() {
        // Each open element costs memory: a deep document is refused at MAX_DEPTH, not read to its end.
        let deep = |n: usize| {
            let mut x = b"<rss><channel>".to_vec();
            x.extend(b"<a>".repeat(n));
            x.extend(b"</a>".repeat(n));
            x.extend(b"</channel></rss>");
            x
        };
        assert!(parse(&deep(MAX_DEPTH - 2)).is_ok());
        assert_eq!(parse(&deep(MAX_DEPTH - 1)).map(|_| ()), Err(Error::BadFeed("nested too deep".into())));
        assert_eq!(parse(&deep(1_000_000)).map(|_| ()), Err(Error::BadFeed("nested too deep".into())));
    }

    #[test]
    fn feed_bare_ampersand_in_enclosure_is_kept() {
        let xml = br#"<rss><channel><title>T</title><item><title>E</title>
            <enclosure url="http://x/a.mp3?a=1&b=2" type="audio/mpeg"/></item></channel></rss>"#;
        let (_, eps) = parse(xml).unwrap();
        assert_eq!(eps.len(), 1);
        assert_eq!(eps[0].url, "http://x/a.mp3?a=1&b=2");
    }

    #[test]
    fn feed_bare_ampersand_in_text_is_kept() {
        let xml = br#"<rss><channel><title>Q & A</title><item><title>R&B; now & then</title>
            <enclosure url="http://x/a.mp3" type="audio/mpeg"/></item></channel></rss>"#;
        let (show, eps) = parse(xml).unwrap();
        assert_eq!((show.title.as_str(), eps[0].title.as_str()), ("Q & A", "R&B; now & then"));
    }

    #[tokio::test]
    async fn feed_in_latin_1_is_read() {
        for name in ["ISO-8859-1", "windows-1252"] {
            let mut xml = format!("<?xml version=\"1.0\" encoding=\"{name}\"?><rss><channel><title>Caf").into_bytes();
            xml.extend(b"\xe9 \x96 \x93x\x94</title></channel></rss>");
            let base = serve(move |_| {
                let xml = xml.clone();
                async move { Response::new(full(xml)) }
            })
            .await;
            let mut out = Vec::new();
            run(&Net::new(), &base, &mut out).await.unwrap();
            let out = String::from_utf8(out).unwrap();
            assert!(out.contains("\"Caf\u{e9} \u{2013} \u{201c}x\u{201d}\""), "{out}");
        }
        // UTF-8 under a wrong label stays as it is.
        let xml = "<?xml version='1.0' encoding='iso-8859-1'?><rss>\u{e9}</rss>".as_bytes();
        assert_eq!(utf8(xml.to_vec()), xml);
        // So it does with a bad byte in it.
        let mut xml = "<?xml version='1.0' encoding='iso-8859-1'?><rss>\u{e9}\u{e8}".as_bytes().to_vec();
        xml.extend(b"\xe9 </rss>");
        assert_eq!(utf8(xml.clone()), xml);
    }

    #[tokio::test]
    async fn feed_streams_episodes_after_the_show() {
        // The show's fields after the items still lead: the show line is read first.
        const LATE: &[u8] = br#"<rss><channel>
            <item><guid>1</guid><enclosure url="http://x/1.mp3" type="audio/mpeg"/></item>
            <item><guid>2</guid><enclosure url="http://x/2.mp3" type="audio/mpeg"/></item>
            <title>Late</title><itunes:author>A</itunes:author></channel></rss>"#;
        // Malformed after its first item: that episode's line is written, then the job fails.
        const BROKEN: &[u8] = br#"<rss><channel><title>T</title><itunes:author>A</itunes:author>
            <itunes:image href="http://x/c.jpg"/>
            <item><guid>1</guid><enclosure url="http://x/1.mp3" type="audio/mpeg"/></item>
            <item><guid>2</item></channel></rss>"#;
        let base =
            serve(|r| async move { Response::new(full(if r.uri().path() == "/late" { LATE } else { BROKEN })) }).await;
        let mut out = Vec::new();
        assert_eq!(run(&Net::new(), &format!("{base}/late"), &mut out).await, Ok(Done::Count(2)));
        let out = String::from_utf8(out).unwrap();
        let lines: Vec<&str> = out.lines().collect();
        assert_eq!(lines[0], r#"{"show":{"title":"Late","author":"A","artwork":""}}"#);
        assert!(lines[1].contains(r#""guid":"1""#) && lines[2].contains(r#""guid":"2""#), "{out}");

        let mut out = Vec::new();
        let r = run(&Net::new(), &format!("{base}/broken"), &mut out).await;
        assert!(matches!(r, Err(Error::BadFeed(_))), "{r:?}");
        let out = String::from_utf8(out).unwrap();
        let lines: Vec<&str> = out.lines().collect();
        assert_eq!(lines.len(), 2, "{out}");
        assert!(lines[0].starts_with(r#"{"show":"#) && lines[1].contains(r#""guid":"1""#), "{out}");
    }

    #[test]
    fn feed_duplicate_guid_keeps_first() {
        let (show, eps) = parse(DUP).unwrap();
        assert_eq!(show.title, "Dups");
        assert_eq!(show.artwork, "");
        let titles: Vec<&str> = eps.iter().map(|e| e.title.as_str()).collect();
        assert_eq!(titles, ["First", "Third"]);
        assert_eq!(eps[0].url, "https://example.com/a.mp3");
        assert_eq!((eps[0].published, eps[0].duration_ms), (0, 0));
    }

    #[test]
    fn feed_malformed_is_bad_feed() {
        let half = &FEED[..FEED.len() / 2];
        for xml in [BAD, half, b"not xml at all", b"<html><body>hi</body></html>", b""] {
            match parse(xml) {
                Err(Error::BadFeed(_)) => {}
                other => panic!("{:?}: {:?}", String::from_utf8_lossy(xml), other.map(|(s, _)| s.title)),
            }
        }
    }

    #[tokio::test]
    async fn feed_over_10mb_is_too_big() {
        // Refused from the length the server gives, and while reading a body without one.
        let base = serve(|r| async move {
            if r.uri().path() == "/sized" {
                Response::new(full(vec![b' '; FEED_MAX as usize + 1]))
            } else {
                let chunks = (0..11).map(|_| Ok(Frame::data(Bytes::from(vec![b' '; 1 << 20]))));
                Response::new(StreamBody::new(futures_util::stream::iter(chunks)).boxed())
            }
        })
        .await;
        for path in ["/sized", "/chunked"] {
            let mut out = Vec::new();
            let r = run(&Net::new(), &format!("{base}{path}"), &mut out).await;
            assert_eq!(r, Err(Error::TooBig(FEED_MAX)), "{path}");
            assert!(out.is_empty());
        }
    }

    #[tokio::test]
    async fn feed_trickle_ends_at_the_deadline() {
        use futures_util::StreamExt;
        // A byte every 50 ms never stalls, and never ends within the deadline.
        let base = serve(|_| async {
            let s = futures_util::stream::iter(0..200).then(|_| async {
                tokio::time::sleep(std::time::Duration::from_millis(50)).await;
                Ok::<_, std::convert::Infallible>(Frame::data(Bytes::from_static(b" ")))
            });
            Response::new(BodyExt::boxed(StreamBody::new(s)))
        })
        .await;
        let mut net = Net::new();
        net.stall = std::time::Duration::from_secs(5);
        net.deadline = std::time::Duration::from_millis(400);
        let t = std::time::Instant::now();
        let mut out = Vec::new();
        let r = run(&net, &format!("{base}/feed"), &mut out).await;
        assert_eq!(r, Err(Error::Deadline(0)));
        assert!(t.elapsed() < std::time::Duration::from_secs(3), "{:?}", t.elapsed());
        assert!(out.is_empty());
    }
}
