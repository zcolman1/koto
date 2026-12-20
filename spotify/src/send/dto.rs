//! The LocalSend JSON types (serde; unknown fields ignored, nullable fields optional).
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;

/// What the R1 says about itself: `GET info`, the reply to `register`, and the multicast announcement's base.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "camelCase")]
pub struct Info {
    pub alias: String,
    pub version: String,
    pub device_model: Option<String>,
    pub device_type: Option<String>,
    pub fingerprint: String,
    pub port: u16,
    pub protocol: String,
    pub download: bool,
}

impl Info {
    pub fn r1(alias: &str, fingerprint: &str, port: u16) -> Info {
        Info {
            alias: alias.to_string(),
            version: "2.1".to_string(),
            device_model: Some("R1".to_string()),
            device_type: Some("headless".to_string()),
            fingerprint: fingerprint.to_string(),
            port,
            protocol: "http".to_string(),
            download: false,
        }
    }
}

/// What a sender says about itself (`register`'s body, `prepare-upload`'s `info`). Only the alias is required.
#[derive(Debug, Clone, Default, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct Sender {
    pub alias: String,
    #[serde(default)]
    pub device_model: Option<String>,
    #[serde(default)]
    pub fingerprint: Option<String>,
}

#[derive(Debug, Clone, Default, Deserialize)]
pub struct Metadata {
    #[serde(default)]
    pub modified: Option<String>,
    #[serde(default)]
    pub accessed: Option<String>,
}

/// One file of an offer (its id is the `files` map's key).
#[derive(Debug, Clone, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct FileInfo {
    #[serde(default)]
    pub file_name: String,
    #[serde(default)]
    pub size: u64,
    #[serde(default)]
    pub sha256: Option<String>,
    #[serde(default)]
    pub metadata: Option<Metadata>,
}

/// `prepare-upload`'s body. `files` keeps the sender's order (the first names are what the sheet shows).
#[derive(Debug, Clone, Deserialize)]
pub struct PrepareUpload {
    pub info: Sender,
    #[serde(deserialize_with = "ordered")]
    pub files: Vec<(String, FileInfo)>,
}

/// `prepare-upload`'s reply: the session and one token per file id.
#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct PrepareResponse {
    pub session_id: String,
    pub files: BTreeMap<String, String>,
}

/// A JSON object as its (key, value) pairs in order.
fn ordered<'de, D: serde::Deserializer<'de>>(d: D) -> Result<Vec<(String, FileInfo)>, D::Error> {
    struct V;
    impl<'de> serde::de::Visitor<'de> for V {
        type Value = Vec<(String, FileInfo)>;
        fn expecting(&self, f: &mut std::fmt::Formatter) -> std::fmt::Result {
            f.write_str("a map of files")
        }
        fn visit_map<A: serde::de::MapAccess<'de>>(self, mut m: A) -> Result<Self::Value, A::Error> {
            let mut v = Vec::new();
            while let Some(kv) = m.next_entry::<String, FileInfo>()? {
                v.push(kv);
            }
            Ok(v)
        }
    }
    d.deserialize_map(V)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn dto_prepare_real_body() {
        // As the LocalSend app sends it: nulls, extra fields, a folder transfer's relative name.
        let body = r#"{
            "info": {"alias": "Nice Orange", "version": "2.1", "deviceModel": null, "deviceType": "mobile",
                     "fingerprint": "abc", "port": 53317, "protocol": "https", "download": true, "extra": [1]},
            "files": {
                "zz-1": {"id": "zz-1", "fileName": "Album/02.flac", "size": 1234, "fileType": "audio/flac",
                         "sha256": null, "preview": null, "metadata": {"modified": "2024-05-01T10:00:00Z",
                         "accessed": null}, "legacy": false},
                "aa-2": {"id": "aa-2", "fileName": "notes.txt", "size": 5, "fileType": "text/plain"}
            }
        }"#;
        let p: PrepareUpload = serde_json::from_str(body).unwrap();
        assert_eq!(p.info.alias, "Nice Orange");
        assert_eq!(p.info.device_model, None);
        assert_eq!(p.files.len(), 2);
        assert_eq!(p.files[0].0, "zz-1");
        assert_eq!(p.files[0].1.file_name, "Album/02.flac");
        assert_eq!(p.files[0].1.metadata.as_ref().unwrap().modified.as_deref(), Some("2024-05-01T10:00:00Z"));
        assert_eq!(p.files[1].1.size, 5);
        assert!(p.files[1].1.metadata.is_none());
    }

    #[test]
    fn dto_register_minimal() {
        let s: Sender = serde_json::from_str(r#"{"alias": "PC", "deviceType": null}"#).unwrap();
        assert_eq!(s.alias, "PC");
        assert!(serde_json::from_str::<Sender>(r#"{"deviceType": "desktop"}"#).is_err());
    }

    #[test]
    fn dto_info_camel_case() {
        let v = serde_json::to_value(Info::r1("HiBy R1", "0123", 53317)).unwrap();
        assert_eq!(v["deviceModel"], "R1");
        assert_eq!(v["deviceType"], "headless");
        assert_eq!(v["download"], false);
    }
}
