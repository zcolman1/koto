//! The channel to r1player: the LS_* frame types (src/core/lsproto.h) and their payloads.
use crate::send::proto::{join_fields, join_records, Frame};

pub const LS_HELLO: u8 = 0x01;
pub const LS_CANCEL: u8 = 0x02;
pub const LS_OK: u8 = 0x40;
pub const LS_ERR: u8 = 0x41;
pub const LS_OFFER: u8 = 0x81;
pub const LS_GONE: u8 = 0x82;
pub const LS_PROGRESS: u8 = 0x83;
pub const LS_DONE: u8 = 0x84;
pub const LS_PEER: u8 = 0x85;

/// The most file records an OFFER carries (its count field is the real total).
pub const OFFER_MAX_FILES: usize = 200;

/// What becomes of a file whose name exists in the folder (the OFFER reply's second field).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Existing {
    /// Saved beside it as `name (1).ext` (also when the field is missing or unknown).
    Keep,
    /// Written to its part as usual and renamed over the old file when complete; a folder of that name is kept.
    Replace,
    /// Left out of the tokens: the sender never sends it.
    Skip,
}

impl Existing {
    pub fn parse(s: &str) -> Existing {
        match s {
            "replace" => Existing::Replace,
            "skip" => Existing::Skip,
            _ => Existing::Keep,
        }
    }
}

/// An OFFER's LS_OK payload: the absolute folder, then the mode (keep when it is missing). The folder is taken as
/// bytes, lossily, as it was before the mode.
pub fn parse_ok(payload: &[u8]) -> (String, Existing) {
    let mut it = payload.splitn(2, |&b| b == 0x1F);
    let folder = String::from_utf8_lossy(it.next().unwrap_or_default()).into_owned();
    let mode = it.next().map(|m| Existing::parse(&String::from_utf8_lossy(m))).unwrap_or(Existing::Keep);
    (folder, mode)
}

/// The frames waiting for r1player at most: past them (r1player not reading, a flood) new ones are dropped.
pub const OUT_CAP: usize = 256;

/// Where the helper's frames go; main.rs writes them to fd 3. Bounded: a frame that does not fit is dropped (logged
/// at the 1st, 2nd, 4th, 8th... drop), never waited for.
#[derive(Clone)]
pub struct Out {
    tx: tokio::sync::mpsc::Sender<Frame>,
    dropped: std::sync::Arc<std::sync::atomic::AtomicU32>,
}

/// r1player has gone: the channel's reader closed.
#[derive(Debug)]
pub struct Closed;

impl Out {
    pub fn new(cap: usize) -> (Out, tokio::sync::mpsc::Receiver<Frame>) {
        let (tx, rx) = tokio::sync::mpsc::channel(cap);
        (Out { tx, dropped: Default::default() }, rx)
    }

    pub fn send(&self, f: Frame) -> Result<(), Closed> {
        use tokio::sync::mpsc::error::TrySendError;
        match self.tx.try_send(f) {
            Ok(()) => Ok(()),
            Err(TrySendError::Full(f)) => {
                let n = self.dropped.fetch_add(1, std::sync::atomic::Ordering::Relaxed) + 1;
                if n.is_power_of_two() {
                    eprintln!("r1send: the channel to r1player is full: frame {:#x} dropped ({n} so far)", f.ty);
                }
                Ok(())
            }
            Err(TrySendError::Closed(_)) => Err(Closed),
        }
    }
}

fn event(ty: u8, payload: Vec<u8>) -> Frame {
    Frame { ty, id: 0, payload }
}

/// LS_OK to a request of r1player's (HELLO).
pub fn ok(id: u32, payload: &str) -> Frame {
    Frame { ty: LS_OK, id, payload: payload.as_bytes().to_vec() }
}

/// LS_ERR to a request of r1player's (HELLO when the port cannot be bound): the reason.
pub fn err(id: u32, reason: &str) -> Frame {
    Frame { ty: LS_ERR, id, payload: reason.as_bytes().to_vec() }
}

/// LS_OFFER: alias, model, file count, total bytes; then name and size per file (at most 200).
pub fn offer(id: u32, alias: &str, model: &str, total: u64, files: &[(String, u64)]) -> Frame {
    let mut recs = vec![vec![alias.to_string(), model.to_string(), files.len().to_string(), total.to_string()]];
    recs.extend(files.iter().take(OFFER_MAX_FILES).map(|(n, s)| vec![n.clone(), s.to_string()]));
    Frame { ty: LS_OFFER, id, payload: join_records(&recs) }
}

/// LS_GONE: the sender gave up the OFFER `offer_id`.
pub fn gone(offer_id: u32) -> Frame {
    event(LS_GONE, offer_id.to_string().into_bytes())
}

/// LS_PROGRESS: files done (received and failed), files total, bytes done, bytes total, the current name, files
/// received.
pub fn progress(files_done: usize, files: usize, bytes_done: u64, bytes: u64, name: &str, received: usize) -> Frame {
    let (a, b, c, d) = (files_done.to_string(), files.to_string(), bytes_done.to_string(), bytes.to_string());
    event(LS_PROGRESS, join_fields(&[&a, &b, &c, &d, name, &received.to_string()]))
}

/// LS_DONE: received, failed, reason ("", "cancelled", "sender_cancelled", "card_full", "timeout", "error"),
/// folder, skipped (files left out because they existed).
pub fn done(received: usize, failed: usize, reason: &str, folder: &str, skipped: usize) -> Frame {
    let (r, f, k) = (received.to_string(), failed.to_string(), skipped.to_string());
    event(LS_DONE, join_fields(&[&r, &f, reason, folder, &k]))
}

/// LS_PEER: a peer's alias (logged only).
pub fn peer(alias: &str) -> Frame {
    event(LS_PEER, join_fields(&[alias]))
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::send::proto::{fields, records};

    #[test]
    fn wire_offer_caps_records() {
        let files: Vec<(String, u64)> = (0..250).map(|i| (format!("f{i}"), i)).collect();
        let f = offer(9, "Phone", "Pixel", 31125, &files);
        assert_eq!((f.ty, f.id), (LS_OFFER, 9));
        let r = records(&f.payload);
        assert_eq!(r[0], vec!["Phone", "Pixel", "250", "31125"]);
        assert_eq!(r.len(), 1 + OFFER_MAX_FILES);
        assert_eq!(r[1], vec!["f0", "0"]);
    }

    #[test]
    fn wire_events() {
        assert_eq!(gone(7).payload, b"7");
        assert_eq!((err(3, "port 53317 in use").ty, err(3, "x").id), (LS_ERR, 3));
        let d = done(2, 0, "", "/m/x", 3);
        assert_eq!((d.ty, d.id), (LS_DONE, 0));
        assert_eq!(fields(&d.payload), vec!["2", "0", "", "/m/x", "3"]);
        assert_eq!(fields(&progress(1, 2, 3, 4, "a", 0).payload), vec!["1", "2", "3", "4", "a", "0"]);
    }

    #[test]
    fn out_bounded() {
        let (out, mut rx) = Out::new(4);
        for i in 0..100 {
            assert!(out.send(gone(i)).is_ok()); // never waits, never fails while r1player is there
        }
        let mut got = Vec::new();
        while let Ok(f) = rx.try_recv() {
            got.push(f.payload);
        }
        assert_eq!(got, [b"0".to_vec(), b"1".to_vec(), b"2".to_vec(), b"3".to_vec()]);
        drop(rx);
        assert!(out.send(gone(0)).is_err());
    }

    #[test]
    fn wire_ok_mode() {
        assert_eq!(parse_ok(b"/m/x"), ("/m/x".to_string(), Existing::Keep));
        assert_eq!(parse_ok(b"/m/x\x1fskip"), ("/m/x".to_string(), Existing::Skip));
        assert_eq!(parse_ok(b"/m/x\x1freplace"), ("/m/x".to_string(), Existing::Replace));
        assert_eq!(parse_ok(b"/m/x\x1fkeep"), ("/m/x".to_string(), Existing::Keep));
        assert_eq!(parse_ok(b"/m/x\x1fodd"), ("/m/x".to_string(), Existing::Keep));
    }
}
