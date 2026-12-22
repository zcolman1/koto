//! `update-check` and `update-get`: koto's own updates, from the project's GitHub releases. A release carries two
//! files: `r1.upt`, the firmware image, and `update.txt`, which says what it is and is signed (tools/release.py):
//!   koto-update 1
//!   version 0.10.0
//!   size 48068608
//!   sha256 <64 hex digits>
//!   signature <base64: Ed25519 over the lines above, their newlines included>
//! The signature is checked against KEY before anything in the file is believed, so neither GitHub nor anything
//! between it and the R1 has to be trusted. The version is signed with the hash: an old image cannot be passed off as a
//! new one. An image is on the card under its name only once its SHA-256 is the signed one.
use super::{get, out, Done, Error, Net};
use base64::Engine;
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};

/// The releases' address; `R1NET_UPDATE_URL` replaces it (tests).
pub const BASE: &str = "https://github.com/zcolman1/koto/releases";
/// The Ed25519 public key of the releases (tools/release.py keygen prints it), base64.
pub const KEY: &str = "EjNjFOOqSKdaHqQkv/X3T/vdZbnPG2jx3HvQ7eT1gBk=";
/// The largest update.txt read.
const MANIFEST_MAX: usize = 4 << 10;
/// The largest image: uptcheck.h's UPT_FILE_MAX.
const IMAGE_MAX: u64 = 64 << 20;

/// What a release's update.txt says.
#[derive(Debug, PartialEq, Serialize)]
pub struct Update {
    pub version: String,
    pub size: u64,
    pub sha256: String,
}

#[derive(Serialize)]
struct UpdateLine {
    update: Update,
}

/// `1.2.3`: three numbers, nothing else (it goes into an address and a file's name).
fn version_ok(v: &str) -> bool {
    let parts: Vec<&str> = v.split('.').collect();
    parts.len() == 3 && parts.iter().all(|p| (1..=5).contains(&p.len()) && p.bytes().all(|b| b.is_ascii_digit()))
}

fn sha256_ok(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

/// update.txt's text, once its signature by `key` (base64) holds; anything else about it is `signature` too.
pub fn parse(text: &[u8], key: &str) -> Result<Update, Error> {
    let bad = |why: &str| Error::Signature(why.to_string());
    if text.len() > MANIFEST_MAX {
        return Err(bad("update.txt is too long"));
    }
    let text = std::str::from_utf8(text).map_err(|_| bad("update.txt is not text"))?;
    let at = text.find("\nsignature ").ok_or_else(|| bad("update.txt has no signature"))? + 1;
    let (signed, sig) = text.split_at(at);
    let b64 = base64::engine::general_purpose::STANDARD;
    let sig = b64.decode(sig["signature ".len()..].trim_end()).map_err(|_| bad("the signature is not base64"))?;
    let key = b64.decode(key).map_err(|_| bad("the key is not base64"))?;
    ring::signature::UnparsedPublicKey::new(&ring::signature::ED25519, key)
        .verify(signed.as_bytes(), &sig)
        .map_err(|_| bad("the signature is not koto's"))?;

    let mut lines = signed.lines();
    if lines.next() != Some("koto-update 1") {
        return Err(bad("update.txt is of a kind this koto does not know"));
    }
    let mut field = |name: &str| {
        lines.next().and_then(|l| l.strip_prefix(name)?.strip_prefix(' ')).ok_or_else(|| bad(&format!("update.txt has no {name}")))
    };
    let (version, size, sha256) = (field("version")?, field("size")?, field("sha256")?);
    let size = size.parse().ok().filter(|n| (1..=IMAGE_MAX).contains(n)).ok_or_else(|| bad("update.txt's size"))?;
    if !version_ok(version) || !sha256_ok(sha256) {
        return Err(bad("update.txt's version or sha256"));
    }
    Ok(Update { version: version.into(), size, sha256: sha256.into() })
}

/// A client that never leaves HTTPS when the releases' address is one (GitHub redirects to its file servers).
fn client(mut net: Net, base: &str) -> Net {
    net.https_only = base.starts_with("https:");
    net
}

/// The latest release's update.txt, as one line. `http-404`: that release has none.
pub async fn check(net: Net, base: &str, key: &str, w: &mut dyn Write) -> Result<Done, Error> {
    let text = client(net, base).fetch(&format!("{base}/latest/download/update.txt")).await?;
    out::line(w, &UpdateLine { update: parse(&text, key)? })?;
    Ok(Done::Count(1))
}

fn sha256_of(path: &Path) -> Result<String, Error> {
    let mut f = std::fs::File::open(path)?;
    let mut sum = Sha256::new();
    let mut buf = vec![0u8; 64 << 10];
    loop {
        match f.read(&mut buf)? {
            0 => break,
            n => sum.update(&buf[..n]),
        }
    }
    Ok(sum.finalize().iter().map(|b| format!("{b:02x}")).collect())
}

/// The image of the release `want` (as `check` gave it) to `path`, through `<path>.part`, resumed when there. An image
/// that is not the signed one is removed (`signature`).
pub async fn fetch(net: Net, base: &str, want: &Update, path: &Path, w: &mut dyn Write) -> Result<Done, Error> {
    if !version_ok(&want.version) || !sha256_ok(&want.sha256) || !(1..=IMAGE_MAX).contains(&want.size) {
        return Err(Error::Usage("update-get <version> <size> <sha256> <path>".into()));
    }
    let check = |part: &Path| match sha256_of(part)? {
        sum if sum == want.sha256 => Ok(()),
        sum => Err(Error::Signature(format!("the image's sha256 is {sum}"))),
    };
    // Whole already: stopped after its last byte, before its name.
    let part = PathBuf::from(format!("{}.part", path.display()));
    if std::fs::metadata(&part).is_ok_and(|m| m.len() >= want.size) {
        if check(&part).is_ok() {
            std::fs::rename(&part, path)?;
            return Ok(Done::Size(want.size));
        }
        std::fs::remove_file(&part)?;
    }
    let url = format!("{base}/download/v{}/r1.upt", want.version);
    let lim = get::Limits { max: want.size, deadline: None };
    get::run_checked(&client(net, base), &url, path, lim, &check, w).await
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::net::testing::{full, serve};
    use hyper::Response;
    use ring::signature::{Ed25519KeyPair, KeyPair};
    use std::sync::{Arc, Mutex};

    const IMAGE: &[u8] = b"an image, or near enough";

    fn pair(seed: u8) -> (Ed25519KeyPair, String) {
        let k = Ed25519KeyPair::from_seed_unchecked(&[seed; 32]).unwrap();
        let public = base64::engine::general_purpose::STANDARD.encode(k.public_key().as_ref());
        (k, public)
    }

    fn sign(k: &Ed25519KeyPair, body: &str) -> String {
        let sig = base64::engine::general_purpose::STANDARD.encode(k.sign(body.as_bytes()).as_ref());
        format!("{body}signature {sig}\n")
    }

    fn body(version: &str) -> String {
        let sum: String = Sha256::digest(IMAGE).iter().map(|b| format!("{b:02x}")).collect();
        format!("koto-update 1\nversion {version}\nsize {}\nsha256 {sum}\n", IMAGE.len())
    }

    fn update(version: &str) -> Update {
        let (k, public) = pair(1);
        parse(sign(&k, &body(version)).as_bytes(), &public).unwrap()
    }

    fn tmpdir() -> PathBuf {
        static N: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
        let n = N.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
        let d = std::env::temp_dir().join(format!("r1net-update-{}-{n}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn update_key_is_a_key() {
        assert_eq!(base64::engine::general_purpose::STANDARD.decode(KEY).unwrap().len(), 32);
    }

    #[test]
    fn update_signed_text_only() {
        let (k, public) = pair(1);
        let good = sign(&k, &body("0.10.0"));
        let u = parse(good.as_bytes(), &public).unwrap();
        assert_eq!((u.version.as_str(), u.size), ("0.10.0", IMAGE.len() as u64));

        let refused = |text: &str| assert!(matches!(parse(text.as_bytes(), &public), Err(Error::Signature(_))), "{text}");
        refused(&good.replace("0.10.0", "0.11.0"));
        refused(&good.replace("size 24", "size 25"));
        refused(&body("0.10.0"));
        refused(&sign(&pair(2).0, &body("0.10.0")));
        refused("");
        // Signed, and still not one of ours.
        refused(&sign(&k, &body("0.10.0").replace("koto-update 1", "koto-update 2")));
        for v in ["1.0", "1.0.0.0", "1.0.0-rc1", "../../x", "1..0", "", "1.0.123456"] {
            refused(&sign(&k, &body(v)));
        }
        refused(&sign(&k, &body("1.0.0").replace("size 24", "size 99999999999")));
        refused(&sign(&k, &body("1.0.0").replace("size 24", "size 0")));
        // Nothing after the signature is taken for part of what was signed.
        refused(&format!("{good}version 9.9.9\n"));
    }

    #[tokio::test]
    async fn update_check_reads_the_latest() {
        let (k, public) = pair(1);
        let text = sign(&k, &body("0.10.0"));
        let base = serve(move |r| {
            let text = text.clone();
            async move {
                match r.uri().path() {
                    "/latest/download/update.txt" => {
                        Response::builder().status(302).header("location", "/files/update.txt").body(full("")).unwrap()
                    }
                    "/files/update.txt" => Response::new(full(text)),
                    _ => Response::builder().status(404).body(full("")).unwrap(),
                }
            }
        })
        .await;
        let mut out = Vec::new();
        assert_eq!(check(Net::new(), &base, &public, &mut out).await, Ok(Done::Count(1)));
        let v: serde_json::Value = serde_json::from_slice(&out).unwrap();
        assert_eq!(v["update"]["version"], "0.10.0");
        assert_eq!(v["update"]["size"], 24);
        let mut out = Vec::new();
        assert!(matches!(check(Net::new(), &base, &pair(2).1, &mut out).await, Err(Error::Signature(_))));
        assert!(out.is_empty());
        assert_eq!(check(Net::new(), &format!("{base}/none"), &public, &mut out).await, Err(Error::Http(404)));
    }

    /// A server of `image` at v0.10.0's address, which takes a range; the ranges asked for.
    async fn images(image: &'static [u8]) -> (String, Arc<Mutex<Vec<String>>>) {
        let asked = Arc::new(Mutex::new(Vec::new()));
        let seen = asked.clone();
        let base = serve(move |r| {
            assert_eq!(r.uri().path(), "/download/v0.10.0/r1.upt");
            let range = r.headers().get("range").map(|v| v.to_str().unwrap().to_string()).unwrap_or_default();
            seen.lock().unwrap().push(range.clone());
            async move {
                match range.strip_prefix("bytes=").and_then(|v| v.trim_end_matches('-').parse::<usize>().ok()) {
                    Some(from) => Response::builder()
                        .status(206)
                        .header("content-range", format!("bytes {from}-{}/{}", image.len() - 1, image.len()))
                        .body(full(&image[from..]))
                        .unwrap(),
                    None => Response::new(full(image)),
                }
            }
        })
        .await;
        (base, asked)
    }

    #[tokio::test]
    async fn update_get_resumes_and_checks() {
        let (base, asked) = images(IMAGE).await;
        let dir = tmpdir();
        let (path, part) = (dir.join("u.upt"), dir.join("u.upt.part"));
        std::fs::write(&part, &IMAGE[..10]).unwrap();
        let r = fetch(Net::new(), &base, &update("0.10.0"), &path, &mut Vec::new()).await;
        assert_eq!(r, Ok(Done::Size(24)));
        assert_eq!(std::fs::read(&path).unwrap(), IMAGE);
        assert_eq!(*asked.lock().unwrap(), ["bytes=10-"]);

        // Whole already: its name, no request.
        std::fs::rename(&path, &part).unwrap();
        assert_eq!(fetch(Net::new(), &base, &update("0.10.0"), &path, &mut Vec::new()).await, Ok(Done::Size(24)));
        assert!(path.exists() && !part.exists());
        assert_eq!(asked.lock().unwrap().len(), 1);

        // As long, but not it: fetched again.
        std::fs::remove_file(&path).unwrap();
        std::fs::write(&part, [b'x'; 24]).unwrap();
        assert_eq!(fetch(Net::new(), &base, &update("0.10.0"), &path, &mut Vec::new()).await, Ok(Done::Size(24)));
        assert_eq!(std::fs::read(&path).unwrap(), IMAGE);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn update_get_refuses_another_image() {
        let dir = tmpdir();
        let path = dir.join("u.upt");
        for image in [&b"an image, or near enougH"[..], b"short", b"longer than what was signed by far"] {
            let (base, _) = images(image).await;
            let r = fetch(Net::new(), &base, &update("0.10.0"), &path, &mut Vec::new()).await;
            assert!(matches!(r, Err(Error::Signature(_) | Error::TooBig(_))), "{r:?}");
            assert_eq!(std::fs::read_dir(&dir).unwrap().count(), 0, "nothing is left");
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[tokio::test]
    async fn update_never_leaves_https() {
        let base = serve(|_| async { Response::new(full("x")) }).await;
        let mut net = Net::new();
        net.https_only = true;
        assert!(matches!(net.fetch(&base).await, Err(Error::Scheme(_))));
        assert!(client(Net::new(), BASE).https_only);
    }
}
