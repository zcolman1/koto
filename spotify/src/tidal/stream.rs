//! A TIDAL track's file: its address and quality from the API's playback manifest, then its bytes, read through one
//! open response (the blocks are mostly asked for in order, and a request for each would wait a round trip each).
//!
//! Only a manifest that names one plain file is played. An encrypted one, or one in segments (MPEG-DASH, which the
//! Max tier uses), answers unplayable.
use std::sync::Arc;

use base64::{engine::general_purpose::STANDARD, Engine};
use bytes::{Buf, Bytes};
use hyper::{body::Incoming, Response};
use serde_json::Value;

use super::{net_code, Tidal};
use crate::{
    net::{content_length, Error},
    proto::ErrCode,
    spot::{cache::BLOCK, session::Sessions},
};

/// Tries of one block: the open response gone, then the address asked for again.
const TRIES: usize = 3;

pub struct Remote {
    tidal: Arc<Tidal>,
    sessions: Sessions,
    id: String,
    kbps: u32,
    size: u64,
    /// The stream's fetcher asks for one block at a time: never waited for.
    at: tokio::sync::Mutex<At>,
}

struct At {
    url: String,
    body: Option<Body>,
}

/// A response being read: the place of its next byte, and the bytes that came and are not taken.
struct Body {
    resp: Response<Incoming>,
    pos: u64,
    rest: Bytes,
}

/// What a manifest gives.
#[derive(Debug, PartialEq)]
struct File {
    url: String,
    kbps: u32,
    gain: Option<[f32; 4]>,
}

fn quality(kbps: u32) -> &'static str {
    match kbps {
        1411 => "LOSSLESS",
        320 => "HIGH",
        _ => "LOW",
    }
}

/// The file of a playback answer; Err is why there is none.
fn file_of(v: &Value) -> Result<File, String> {
    let kind = v["manifestMimeType"].as_str().unwrap_or("");
    if kind != "application/vnd.tidal.bts" {
        return Err(format!("a {kind} manifest"));
    }
    let raw = STANDARD.decode(v["manifest"].as_str().unwrap_or("")).map_err(|e| e.to_string())?;
    let m: Value = serde_json::from_slice(&raw).map_err(|e| e.to_string())?;
    match m["encryptionType"].as_str() {
        None | Some("NONE") => {}
        Some(_) => return Err("an encrypted file".into()),
    }
    let mime = m["mimeType"].as_str().unwrap_or("");
    let kbps = match (mime, v["audioQuality"].as_str().unwrap_or("")) {
        ("audio/flac", _) => 1411,
        ("audio/mp4", "LOW") => 96,
        ("audio/mp4", _) => 320,
        _ => return Err(format!("a {mime} file")),
    };
    let url = m["urls"][0].as_str().ok_or("no address")?.to_string();
    let f = |k: &str| v[k].as_f64().map_or(f32::NAN, |x| x as f32);
    let gain = [f("trackReplayGain"), f("trackPeakAmplitude"), f("albumReplayGain"), f("albumPeakAmplitude")];
    Ok(File { url, kbps, gain: gain.iter().any(|x| x.is_finite()).then_some(gain) })
}

async fn resolve(t: &Tidal, sessions: &Sessions, id: &str, kbps: u32) -> Result<File, ErrCode> {
    let q = [("audioquality", quality(kbps)), ("playbackmode", "STREAM"), ("assetpresentation", "FULL")];
    let v = t.get(sessions, &format!("/tracks/{id}/playbackinfopostpaywall"), &q).await.map_err(|(code, _)| match code {
        ErrCode::BadRequest => ErrCode::Unplayable, // no such track any more
        c => c,
    })?;
    // A preview is not the song: the account may not play it.
    if v["assetPresentation"].as_str().is_some_and(|p| p != "FULL") {
        log::warn!("track {id}: a preview only");
        return Err(ErrCode::Refused);
    }
    file_of(&v).map_err(|why| {
        log::warn!("track {id}: {why}, not played");
        ErrCode::Unplayable
    })
}

/// Opens track `id` at the quality asked, or the best below it the account gets: the file, its bitrate (1411:
/// lossless) and its gain.
pub async fn open(t: &Arc<Tidal>, sessions: &Sessions, id: &str, kbps: u32) -> Result<(Remote, u32, Option<[f32; 4]>), ErrCode> {
    let f = resolve(t, sessions, id, kbps).await?;
    let (body, size) = t.body(&f.url, 0).await.map_err(|e| {
        log::warn!("track {id}: {}", e.code());
        net_code(&e)
    })?;
    let at = tokio::sync::Mutex::new(At { url: f.url, body: Some(body) });
    Ok((Remote { tidal: t.clone(), sessions: sessions.clone(), id: id.to_string(), kbps, size, at }, f.kbps, f.gain))
}

impl Tidal {
    /// The file at `url` from byte `pos` on, and its whole size.
    async fn body(&self, url: &str, pos: u64) -> Result<(Body, u64), Error> {
        let resp = self.net.get(url, Some(pos)).await?;
        let size = if resp.status() == 206 {
            let range = resp.headers().get("content-range").and_then(|v| v.to_str().ok());
            range.and_then(|r| r.rsplit('/').next()).and_then(|n| n.parse().ok())
        } else if pos == 0 {
            content_length(&resp) // (the whole file, a server without ranges)
        } else {
            None
        };
        let size = size.filter(|n| *n > 0).ok_or_else(|| Error::Network("no size or range in the answer".into()))?;
        Ok((Body { resp, pos, rest: Bytes::new() }, size))
    }

    async fn take(&self, b: &mut Body, len: usize) -> Result<Vec<u8>, Error> {
        let mut out = Vec::with_capacity(len);
        while out.len() < len {
            if b.rest.is_empty() {
                b.rest = self.net.data(b.resp.body_mut()).await?.ok_or_else(|| Error::Network("cut short".into()))?;
            }
            let n = b.rest.len().min(len - out.len());
            out.extend_from_slice(&b.rest[..n]);
            b.rest.advance(n);
        }
        b.pos += len as u64;
        Ok(out)
    }
}

impl Remote {
    pub fn size(&self) -> u64 {
        self.size
    }

    /// Block `block`: from the open response when it is there, else from a new one.
    pub async fn block(&self, block: u64) -> Result<Vec<u8>, ErrCode> {
        let off = block * BLOCK as u64;
        if off >= self.size {
            return Ok(Vec::new());
        }
        let len = (self.size - off).min(BLOCK as u64) as usize;
        let mut at = self.at.lock().await;
        let mut why = ErrCode::Offline;
        for _ in 0..TRIES {
            // Out of the lock's value while it is read: a read cut off midway (the stream closed) leaves no body
            // whose place is wrong.
            let body = match at.body.take().filter(|b| b.pos == off) {
                Some(b) => Ok(b),
                // Another size is another file (a renewed address can give another quality): its bytes do not go on from
                // the ones read, so the stream is lost, and koto opens the track again at its place.
                None => match self.tidal.body(&at.url, off).await {
                    Ok((_, size)) if size != self.size => Err(Error::Network(format!("{size} bytes, not {}", self.size))),
                    r => r.map(|(b, _)| b),
                },
            };
            let read = match body {
                Ok(mut b) => self.tidal.take(&mut b, len).await.map(|v| (b, v)),
                Err(e) => Err(e),
            };
            match read {
                Ok((b, v)) => {
                    at.body = Some(b);
                    return Ok(v);
                }
                // The address ran out (it is signed, for a time): asked for again.
                Err(Error::Http(s)) if (400..500).contains(&s) => {
                    at.url = resolve(&self.tidal, &self.sessions, &self.id, self.kbps).await?.url;
                }
                Err(e) => {
                    log::warn!("block {block}: {}", e.code());
                    why = net_code(&e);
                }
            }
        }
        Err(why)
    }
}
