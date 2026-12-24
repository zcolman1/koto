//! The r1spot wire protocol: frame codec and field/record helpers. Used by main.rs and every handler.

pub const VERSION: &str = "1";
/// Largest payload in bytes.
pub const MAX_FRAME: usize = 1 << 20;
const FS: u8 = 0x1F;
const RS: u8 = 0x1E;

#[repr(u8)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Type {
    Hello = 0x01,
    Advertise = 0x02,
    SignOut = 0x03,
    List = 0x04,
    Cover = 0x05,
    Prepare = 0x06,
    Quality = 0x07,
    Like = 0x08,
    PlEdit = 0x09,
    PlCreate = 0x0A,
    SaveAlbum = 0x0B,
    Follow = 0x0C,
    Fake = 0x7F,
    Open = 0x10,
    Read = 0x11,
    Close = 0x12,
    Ok = 0x40,
    Err = 0x41,
    Account = 0x81,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Frame {
    pub ty: u8,
    pub id: u32,
    pub payload: Vec<u8>,
}

#[derive(Debug, PartialEq, Eq)]
pub enum ProtoError {
    TooLong,
    TooShort,
    BadUtf8,
}

/// The protocol's error codes (ERR's first field).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ErrCode {
    SignedOut,
    Rejected,
    /// The account has no Premium: Spotify signs it in, but it cannot play.
    NotPremium,
    Offline,
    Refused,
    /// Spotify gives this account no audio keys (its code 1), Premium or not: librespot issue 1649.
    Blocked,
    Unplayable,
    RateLimited,
    Server,
    BadRequest,
    /// A server's certificate refused for its dates at this device's time (the R1's clock before the network set
    /// it): the app asks again once the clock is set.
    Clock,
}

impl ErrCode {
    pub fn as_str(self) -> &'static str {
        match self {
            ErrCode::SignedOut => "signed_out",
            ErrCode::Rejected => "rejected",
            ErrCode::NotPremium => "not_premium",
            ErrCode::Offline => "offline",
            ErrCode::Refused => "refused",
            ErrCode::Blocked => "blocked",
            ErrCode::Unplayable => "unplayable",
            ErrCode::RateLimited => "rate_limited",
            ErrCode::Server => "server",
            ErrCode::BadRequest => "bad_request",
            ErrCode::Clock => "clock",
        }
    }
}

pub fn encode(f: &Frame) -> Vec<u8> {
    let mut v = Vec::with_capacity(9 + f.payload.len());
    v.extend_from_slice(&((5 + f.payload.len()) as u32).to_le_bytes());
    v.push(f.ty);
    v.extend_from_slice(&f.id.to_le_bytes());
    v.extend_from_slice(&f.payload);
    v
}

/// Ok(None): need more bytes. Ok(Some((frame, used))): one frame and the bytes it took.
pub fn decode(buf: &[u8]) -> Result<Option<(Frame, usize)>, ProtoError> {
    if buf.len() < 4 {
        return Ok(None);
    }
    let len = u32::from_le_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
    if len > MAX_FRAME + 16 {
        return Err(ProtoError::TooLong);
    }
    if len < 5 {
        return Err(ProtoError::TooShort);
    }
    if buf.len() < 4 + len {
        return Ok(None);
    }
    let id = u32::from_le_bytes([buf[5], buf[6], buf[7], buf[8]]);
    let f = Frame { ty: buf[4], id, payload: buf[9..4 + len].to_vec() };
    Ok(Some((f, 4 + len)))
}

/// Split a payload on 0x1F. Invalid UTF-8 gives a single empty field list; use `try_fields` to see it.
pub fn fields(payload: &[u8]) -> Vec<&str> {
    try_fields(payload).unwrap_or_default()
}

pub fn try_fields(payload: &[u8]) -> Result<Vec<&str>, ProtoError> {
    let s = std::str::from_utf8(payload).map_err(|_| ProtoError::BadUtf8)?;
    Ok(s.split(FS as char).collect())
}

fn clean(s: &str) -> String {
    s.replace([FS as char, RS as char], " ")
}

pub fn join_fields(f: &[&str]) -> Vec<u8> {
    f.iter().map(|s| clean(s)).collect::<Vec<_>>().join(&(FS as char).to_string()).into_bytes()
}

pub fn join_records(r: &[Vec<String>]) -> Vec<u8> {
    let recs: Vec<String> = r.iter().map(|rec| rec.iter().map(|s| clean(s)).collect::<Vec<_>>().join("\x1F")).collect();
    recs.join("\x1E").into_bytes()
}

#[cfg(test)]
pub fn records(payload: &[u8]) -> Vec<Vec<&str>> {
    let Ok(s) = std::str::from_utf8(payload) else { return Vec::new() };
    if s.is_empty() {
        return Vec::new();
    }
    s.split(RS as char).map(|r| r.split(FS as char).collect()).collect()
}

pub fn err(id: u32, code: &str, msg: &str) -> Frame {
    Frame { ty: Type::Err as u8, id, payload: join_fields(&[code, msg]) }
}

pub fn ok(id: u32, payload: Vec<u8>) -> Frame {
    Frame { ty: Type::Ok as u8, id, payload }
}

/// Artist LIST: @profile, then nonempty sections. Ordinary track records keep their ids;
/// releases and related artists carry list keys. Section labels are translated by the player.
pub fn section(out: &mut Vec<Vec<String>>, tag: &str, prefix: &str, mut rows: Vec<Vec<String>>) {
    if rows.is_empty() {
        return;
    }
    out.push(vec![tag.into(), String::new()]);
    for row in &mut rows {
        row[0].insert_str(0, prefix);
    }
    out.extend(rows);
}

#[cfg(test)]
mod tests {
    use super::*;

    const ALL: [Type; 19] = [
        Type::Hello, Type::Advertise, Type::SignOut, Type::List, Type::Cover, Type::Prepare, Type::Quality, Type::Like, Type::PlEdit,
        Type::PlCreate, Type::SaveAlbum, Type::Follow,
        Type::Fake, Type::Open, Type::Read, Type::Close, Type::Ok, Type::Err, Type::Account,
    ];

    #[test]
    fn codec_roundtrip() {
        for (i, t) in ALL.iter().enumerate() {
            let f = Frame { ty: *t as u8, id: 0x01020304 + i as u32, payload: vec![i as u8; i * 3] };
            let b = encode(&f);
            assert_eq!(decode(&b), Ok(Some((f, b.len()))));
        }
    }

    #[test]
    fn codec_partial() {
        let b = encode(&Frame { ty: 0x40, id: 7, payload: b"hello".to_vec() });
        for n in 0..b.len() {
            assert_eq!(decode(&b[..n]), Ok(None), "prefix {n}");
        }
    }

    #[test]
    fn codec_too_long() {
        let len = (MAX_FRAME + 16 + 1) as u32;
        assert_eq!(decode(&len.to_le_bytes()), Err(ProtoError::TooLong));
        let ok = (MAX_FRAME + 16) as u32;
        assert_eq!(decode(&ok.to_le_bytes()), Ok(None));
    }

    #[test]
    fn codec_too_short() {
        for len in 0u32..5 {
            assert_eq!(decode(&len.to_le_bytes()), Err(ProtoError::TooShort));
        }
    }

    #[test]
    fn codec_two_frames() {
        let a = Frame { ty: 1, id: 1, payload: b"1".to_vec() };
        let b = Frame { ty: 0x40, id: 2, payload: vec![] };
        let mut buf = encode(&a);
        buf.extend(encode(&b));
        let (fa, n) = decode(&buf).unwrap().unwrap();
        assert_eq!(fa, a);
        let (fb, m) = decode(&buf[n..]).unwrap().unwrap();
        assert_eq!(fb, b);
        assert_eq!(n + m, buf.len());
    }

    #[test]
    fn codec_strips_separators() {
        let p = join_fields(&["a\x1Fb", "c\x1Ed"]);
        assert_eq!(fields(&p), vec!["a b", "c d"]);
    }

    #[test]
    fn records_roundtrip() {
        let recs: Vec<Vec<String>> = (0..3)
            .map(|r| (0..7).map(|f| if r == 1 && f == 3 { String::new() } else if r == 2 && f == 5 { "é🎵".into() } else { format!("r{r}f{f}") }).collect())
            .collect();
        let p = join_records(&recs);
        let back = records(&p);
        assert_eq!(back.len(), 3);
        for (a, b) in recs.iter().zip(back.iter()) {
            assert_eq!(a.iter().map(|s| s.as_str()).collect::<Vec<_>>(), *b);
        }
    }
}
