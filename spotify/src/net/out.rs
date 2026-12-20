//! The answers: one JSON object per line, each flushed as written (the app reads them as they come).
use super::{Done, Error};
use serde::Serialize;
use std::io::Write;

pub fn line(w: &mut dyn Write, v: &impl Serialize) -> Result<(), Error> {
    let mut s = serde_json::to_vec(v).map_err(|e| Error::Io(e.to_string()))?;
    s.push(b'\n');
    w.write_all(&s)?;
    w.flush()?;
    Ok(())
}

#[derive(Serialize)]
struct DoneCount {
    done: bool,
    count: usize,
}

#[derive(Serialize)]
struct DoneSize {
    done: bool,
    size: u64,
}

#[derive(Serialize)]
struct Failed {
    error: String,
    detail: String,
}

/// The last line: `{"done":true,...}` or `{"error":<code>,"detail":<text>}`.
pub fn last(w: &mut dyn Write, r: &Result<Done, Error>) -> Result<(), Error> {
    match r {
        Ok(Done::Count(count)) => line(w, &DoneCount { done: true, count: *count }),
        Ok(Done::Size(size)) => line(w, &DoneSize { done: true, size: *size }),
        Ok(Done::Quiet) => Ok(()),
        Err(e) => line(w, &Failed { error: e.code(), detail: e.detail() }),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn net_last_lines() {
        let mut out = Vec::new();
        last(&mut out, &Ok(Done::Count(3))).unwrap();
        last(&mut out, &Ok(Done::Size(42))).unwrap();
        last(&mut out, &Err(Error::Http(404))).unwrap();
        last(&mut out, &Err(Error::Usage("r1net get <url> <path>".into()))).unwrap();
        assert_eq!(
            String::from_utf8(out).unwrap(),
            concat!(
                "{\"done\":true,\"count\":3}\n",
                "{\"done\":true,\"size\":42}\n",
                "{\"error\":\"http-404\",\"detail\":\"Not Found\"}\n",
                "{\"error\":\"usage\",\"detail\":\"r1net get <url> <path>\"}\n",
            )
        );
    }
}
