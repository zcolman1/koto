pub fn tidal() -> String {
    open(
        include_bytes!(concat!(env!("OUT_DIR"), "/tidal.bin")),
        b"R1TIDAL-v1:",
    )
}

pub fn lastfm() -> String {
    open(
        include_bytes!(concat!(env!("OUT_DIR"), "/lastfm.bin")),
        b"R1LASTFM-v1:",
    )
}

// The firmware carries the decryption key too. This only prevents plaintext storage.
fn open(blob: &[u8], marker: &[u8]) -> String {
    use ring::aead::{Aad, LessSafeKey, Nonce, UnboundKey, CHACHA20_POLY1305};
    if blob.is_empty() {
        return String::new();
    }
    let (key, data) = blob.strip_prefix(marker).unwrap().split_at(32);
    let (nonce, ciphertext) = data.split_at(12);
    let key = LessSafeKey::new(UnboundKey::new(&CHACHA20_POLY1305, key).unwrap());
    let mut buf = ciphertext.to_vec();
    let plain = key
        .open_in_place(
            Nonce::try_assume_unique_for_key(nonce).unwrap(),
            Aad::empty(),
            &mut buf,
        )
        .expect("invalid embedded credentials");
    std::str::from_utf8(plain)
        .expect("invalid embedded encoding")
        .to_owned()
}

#[test]
fn built_in_credentials_match_key_files() {
    for (service, client) in [("tidal", tidal()), ("lastfm", lastfm())] {
        match std::fs::read_to_string(format!("../{service}.key")) {
            Ok(input) => {
                let normalized = input.replace([' ', '\r'], "");
                let expected = normalized.lines().take(2).collect::<Vec<_>>().join("\n");
                // Avoid printing credentials on failure.
                assert!(client == expected);
            }
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => assert!(client.is_empty()),
            Err(e) => panic!("cannot read {service}.key: {e}"),
        }
    }
}
