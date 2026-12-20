//! Cleaning of the names senders give, collisions and part names (pure).
use std::path::{Path, PathBuf};

/// The longest file name in bytes (exFAT counts UTF-16 units, ext4 bytes; bytes is the stricter).
const NAME_MAX: usize = 255;

/// The longest prefix of `s` of at most `max` bytes that ends on a character boundary.
fn cut(s: &str, max: usize) -> &str {
    if s.len() <= max {
        return s;
    }
    let mut n = max;
    while !s.is_char_boundary(n) {
        n -= 1;
    }
    &s[..n]
}

fn trim_end(s: &str) -> &str {
    s.trim_end_matches(['.', ' '])
}

/// Splits a sent name (which may hold a relative path) into safe parts: separators `/` and `\`; empty, `.` and
/// `..` parts dropped; `"*:<>?|` and control characters made `_`; trailing dots and spaces trimmed; each part cut
/// to 255 bytes on a character boundary; a leading dot made `_`. Nothing left gives `["file"]`.
///
/// No part starts with a dot, so nothing a sender names lands in a hidden folder (the app's state folder on the card,
/// `.r1player` or `.koto`, holds its databases) or is named like a part file (`.x.part`, which a later session's
/// cleanup deletes).
pub fn clean_rel(name: &str) -> Vec<String> {
    let mut parts = Vec::new();
    for raw in name.split(['/', '\\']) {
        if raw.is_empty() || raw == "." || raw == ".." {
            continue;
        }
        let safe: String =
            raw.chars().map(|c| if c.is_control() || "\"*:<>?|".contains(c) { '_' } else { c }).collect();
        let part = trim_end(cut(trim_end(&safe), NAME_MAX));
        if part.is_empty() {
            continue;
        }
        let shown = part.trim_start_matches('.');
        let dots = part.len() - shown.len();
        parts.push(format!("{}{shown}", "_".repeat(dots)));
    }
    if parts.is_empty() {
        parts.push("file".to_string());
    }
    parts
}

/// `name` split into stem and extension (`.flac`); a leading dot is part of the stem.
fn split_ext(name: &str) -> (&str, &str) {
    match name.rfind('.') {
        Some(i) if i > 0 => (&name[..i], &name[i..]),
        _ => (name, ""),
    }
}

/// `dir/name` when `taken` says it is free, else `dir/name (1).ext`, `(2)`, … (the stem cut to keep 255 bytes).
pub fn unique_path_by(dir: &Path, name: &str, taken: impl Fn(&Path) -> bool) -> PathBuf {
    let first = dir.join(name);
    if !taken(&first) {
        return first;
    }
    let (stem, ext) = split_ext(name);
    for n in 1u32.. {
        let suffix = format!(" ({n})");
        let stem = cut(stem, NAME_MAX.saturating_sub(suffix.len() + ext.len()));
        let p = dir.join(format!("{stem}{suffix}{ext}"));
        if !taken(&p) {
            return p;
        }
    }
    unreachable!()
}

/// `dir/name`, or the first `name (n).ext` that does not exist. (The session uses `unique_path_by`, which also
/// skips names other uploads' parts hold.)
#[cfg_attr(not(test), allow(dead_code))]
pub fn unique_path(dir: &Path, name: &str) -> PathBuf {
    unique_path_by(dir, name, |p| p.symlink_metadata().is_ok())
}

/// The part file a file is written to before it is complete: `.<name>.part` beside it.
pub fn part_path(final_: &Path) -> PathBuf {
    let name = final_.file_name().map(|n| n.to_string_lossy()).unwrap_or_default();
    let name = cut(&name, NAME_MAX - ".".len() - ".part".len());
    final_.with_file_name(format!(".{name}.part"))
}

/// Whether a file name is a part file's.
pub fn is_part(name: &str) -> bool {
    name.len() > ".part".len() + 1 && name.starts_with('.') && name.ends_with(".part")
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    fn tmp(tag: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("r1send-names-{}-{tag}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn clean_rel_drops_dots() {
        assert_eq!(clean_rel("../..\\x.txt"), vec!["x.txt"]);
    }

    #[test]
    fn clean_rel_path() {
        assert_eq!(clean_rel("Album/CD1/01 a.flac"), vec!["Album", "CD1", "01 a.flac"]);
    }

    #[test]
    fn clean_rel_bad_chars() {
        assert_eq!(clean_rel("a:b?.flac"), vec!["a_b_.flac"]);
        assert_eq!(clean_rel("a\"*<>|\u{1}b"), vec!["a______b"]);
    }

    #[test]
    fn clean_rel_trailing() {
        assert_eq!(clean_rel("CON .txt"), vec!["CON .txt"]);
        assert_eq!(clean_rel("name. "), vec!["name"]);
        assert_eq!(clean_rel("dir. /x"), vec!["dir", "x"]);
    }

    #[test]
    fn clean_rel_utf8() {
        assert_eq!(clean_rel("日本語🎵.flac"), vec!["日本語🎵.flac"]);
    }

    #[test]
    fn clean_rel_long() {
        let ok = "é".repeat(100) + ".flac";
        assert_eq!(ok.len(), 205);
        assert_eq!(clean_rel(&ok), vec![ok.clone()]);
        let long = "é".repeat(200);
        let got = clean_rel(&long);
        assert_eq!(got.len(), 1);
        assert_eq!(got[0].len(), 254);
        assert_eq!(got[0], "é".repeat(127));
    }

    #[test]
    fn clean_rel_part_name() {
        assert_eq!(clean_rel("a/.x.part"), vec!["a", "_x.part"]);
        assert_eq!(clean_rel(".x.part/y"), vec!["_x.part", "y"]);
        assert_eq!(clean_rel("x.part"), vec!["x.part"]);
        let long = format!(".{}.part", "a".repeat(249));
        assert_eq!(clean_rel(&long)[0].len(), 255);
        assert!(!is_part(&clean_rel(&long)[0]));
    }

    #[test]
    fn clean_rel_no_dot_parts() {
        // The app's state folders, any case (exFAT ignores it), and any hidden name, at any depth.
        assert_eq!(clean_rel(".r1player/user.db"), vec!["_r1player", "user.db"]);
        assert_eq!(clean_rel(".R1Player/library.db"), vec!["_R1Player", "library.db"]);
        assert_eq!(clean_rel(".koto/user.db"), vec!["_koto", "user.db"]);
        assert_eq!(clean_rel("Album/..koto/.x"), vec!["Album", "__koto", "_x"]);
        assert_eq!(clean_rel("./.r1player\\user.db"), vec!["_r1player", "user.db"]);
        assert_eq!(clean_rel(". .r1player/x"), vec!["_ .r1player", "x"]);
        assert_eq!(clean_rel("..."), vec!["file"]);
        for s in [".r1player/user.db", "a/.b/c", ".", "..", ". ./x", "\\.koto\\x", " .x"] {
            assert!(clean_rel(s).iter().all(|p| !p.starts_with('.') && !p.is_empty()), "{s:?}: {:?}", clean_rel(s));
        }
    }

    #[test]
    fn clean_rel_empty() {
        for s in ["/", "", ".."] {
            assert_eq!(clean_rel(s), vec!["file"], "{s:?}");
        }
    }

    #[test]
    fn unique_path_free() {
        let d = tmp("free");
        assert_eq!(unique_path(&d, "a.flac"), d.join("a.flac"));
    }

    #[test]
    fn unique_path_taken() {
        let d = tmp("taken");
        std::fs::write(d.join("a.flac"), b"").unwrap();
        assert_eq!(unique_path(&d, "a.flac"), d.join("a (1).flac"));
        std::fs::write(d.join("a (1).flac"), b"").unwrap();
        assert_eq!(unique_path(&d, "a.flac"), d.join("a (2).flac"));
    }

    #[test]
    fn unique_path_hidden_and_noext() {
        let d = tmp("hidden");
        std::fs::write(d.join(".hidden"), b"").unwrap();
        std::fs::write(d.join("noext"), b"").unwrap();
        assert_eq!(unique_path(&d, ".hidden"), d.join(".hidden (1)"));
        assert_eq!(unique_path(&d, "noext"), d.join("noext (1)"));
    }

    #[test]
    fn unique_path_long_stays_short() {
        let d = tmp("long");
        let name = "é".repeat(125) + ".flac";
        std::fs::write(d.join(&name), b"").unwrap();
        let p = unique_path(&d, &name);
        let got = p.file_name().unwrap().to_str().unwrap();
        assert!(got.len() <= 255, "{}", got.len());
        assert!(got.ends_with(" (1).flac"));
    }

    #[test]
    fn part_path_beside() {
        assert_eq!(part_path(Path::new("/m/Album/01.flac")), Path::new("/m/Album/.01.flac.part"));
        let long = "é".repeat(127);
        let p = part_path(&Path::new("/m").join(&long));
        assert!(p.file_name().unwrap().len() <= 255);
    }
}
