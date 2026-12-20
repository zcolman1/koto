//! A TLS failure on a certificate's dates, at this device's time: r1net's `clock` error and r1spot's.
use tokio_rustls::rustls;

/// Whether `e`, or an error under it, is a server certificate refused for its dates: not valid yet, or expired, at
/// this device's time. rustls's error comes inside an io::Error (tokio-rustls's handshake), whose own `source` skips
/// it, so each io::Error's inner error is looked into as well.
pub fn cert_dates(e: &(dyn std::error::Error + 'static)) -> bool {
    use rustls::CertificateError as C;
    let mut at = Some(e);
    while let Some(e) = at {
        if let Some(rustls::Error::InvalidCertificate(c)) = e.downcast_ref::<rustls::Error>() {
            if matches!(c, C::Expired | C::ExpiredContext { .. } | C::NotValidYet | C::NotValidYetContext { .. }) {
                return true;
            }
        }
        if let Some(inner) = e.downcast_ref::<std::io::Error>().and_then(|io| io.get_ref()) {
            if cert_dates(inner) {
                return true;
            }
        }
        at = e.source();
    }
    false
}
