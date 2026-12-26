//! `opml <path>`: the feeds an OPML file (another app's subscriptions) lists.
use super::{feed::attr_text, out, Done, Error, MAX_DEPTH, OPML_MAX};
use quick_xml::events::Event;
use quick_xml::Reader;
use serde::Serialize;
use std::io::{Read, Write};
use std::path::Path;

#[derive(Debug, Serialize)]
pub struct Sub {
    pub feed: String,
    pub title: String,
}

pub fn run(path: &Path, w: &mut dyn Write) -> Result<Done, Error> {
    let io = |e: std::io::Error| Error::Io(format!("{}: {e}", path.display()));
    let f = std::fs::File::open(path).map_err(io)?;
    // Read one byte past the limit, so a file that grew since it was chosen is refused too.
    let mut xml = Vec::new();
    f.take(OPML_MAX + 1).read_to_end(&mut xml).map_err(io)?;
    if xml.len() as u64 > OPML_MAX {
        return Err(Error::TooBig(OPML_MAX));
    }
    let subs = parse(&xml)?;
    for s in &subs {
        out::line(w, s)?;
    }
    Ok(Done::Count(subs.len()))
}

/// Every outline with an `xmlUrl`, nested ones too, in the file's order; its title is `title`, else `text`.
pub fn parse(xml: &[u8]) -> Result<Vec<Sub>, Error> {
    let mut r = Reader::from_reader(xml);
    r.config_mut().allow_dangling_amp = true;
    let mut subs = Vec::new();
    let mut depth = 0usize;
    loop {
        let ev = r.read_event().map_err(|e| Error::BadFeed(e.to_string()))?;
        match &ev {
            Event::Start(e) | Event::Empty(e) => {
                if matches!(ev, Event::Start(_)) {
                    if depth == MAX_DEPTH {
                        return Err(Error::BadFeed("nested too deep".into()));
                    }
                    depth += 1;
                }
                if e.local_name().as_ref() != b"outline" {
                    continue;
                }
                let (mut feed, mut title, mut text) = (String::new(), String::new(), String::new());
                for a in e.attributes().flatten() {
                    let v = || attr_text(&a);
                    match a.key.as_ref().to_ascii_lowercase().as_slice() {
                        b"xmlurl" => feed = v(),
                        b"title" => title = v(),
                        b"text" => text = v(),
                        _ => {}
                    }
                }
                if !feed.is_empty() {
                    subs.push(Sub { feed, title: if title.is_empty() { text } else { title } });
                }
            }
            Event::End(_) => depth = depth.saturating_sub(1),
            Event::Eof => break,
            _ => {}
        }
    }
    if depth != 0 {
        return Err(Error::BadFeed("the file ends early".into()));
    }
    Ok(subs)
}
#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::{Done, Error};

    const OPML: &[u8] = include_bytes!(concat!(env!("CARGO_MANIFEST_DIR"), "/tests/net/subs.opml"));

    #[test]
    fn opml_lists_outlines() {
        let subs = parse(OPML).unwrap();
        let got: Vec<(&str, &str)> = subs.iter().map(|s| (s.feed.as_str(), s.title.as_str())).collect();
        assert_eq!(
            got,
            [
                ("https://example.com/first.xml", "First Show"),
                ("https://example.com/second.xml?a=1&b=2", "Second & Co"),
                ("http://example.com/third.rss", "Top level"),
            ]
        );
        assert!(matches!(parse(b"<opml><body><outline></body></opml>"), Err(crate::net::Error::BadFeed(_))));

        let path = std::env::temp_dir().join(format!("r1net-opml-{}.opml", std::process::id()));
        std::fs::write(&path, OPML).unwrap();
        let mut out = Vec::new();
        assert_eq!(run(&path, &mut out), Ok(Done::Count(3)));
        std::fs::remove_file(&path).unwrap();
        let out = String::from_utf8(out).unwrap();
        assert_eq!(out.lines().next(), Some(r#"{"feed":"https://example.com/first.xml","title":"First Show"}"#));
        assert_eq!(out.lines().count(), 3);
        assert!(matches!(run(&path, &mut Vec::new()), Err(crate::net::Error::Io(_))));
    }

    // Apps that write addresses unescaped: the subscription is kept, not dropped without a word.
    #[test]
    fn opml_bare_ampersand_is_kept() {
        let subs = parse(br#"<opml><body><outline text="Q & A" xmlUrl="http://x/rss?a=1&b=2"/></body></opml>"#).unwrap();
        let got: Vec<(&str, &str)> = subs.iter().map(|s| (s.feed.as_str(), s.title.as_str())).collect();
        assert_eq!(got, [("http://x/rss?a=1&b=2", "Q & A")]);
    }

    #[test]
    fn opml_nested_too_deep_or_too_big_is_refused() {
        let deep = |n: usize| format!("<opml><body>{}{}</body></opml>", "<outline>".repeat(n), "</outline>".repeat(n));
        assert!(parse(deep(MAX_DEPTH - 2).as_bytes()).is_ok());
        assert_eq!(parse(deep(MAX_DEPTH - 1).as_bytes()).map(|_| ()), Err(Error::BadFeed("nested too deep".into())));

        let path = std::env::temp_dir().join(format!("r1net-opml-big-{}.opml", std::process::id()));
        let mut big = OPML.to_vec();
        big.resize(OPML_MAX as usize + 1, b' ');
        std::fs::write(&path, &big).unwrap();
        let mut out = Vec::new();
        assert_eq!(run(&path, &mut out), Err(Error::TooBig(OPML_MAX)));
        assert!(out.is_empty());
        big.truncate(OPML_MAX as usize);
        std::fs::write(&path, &big).unwrap();
        assert_eq!(run(&path, &mut Vec::new()), Ok(Done::Count(3)));
        std::fs::remove_file(&path).unwrap();
    }
}
