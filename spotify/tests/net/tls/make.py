#!/usr/bin/env python3
"""Makes the TLS test certificates here (python3 make.py; needs the cryptography module): a CA (ca.pem) and three
server certificates for 127.0.0.1 and localhost under it, with one key (leaf.key): ok.pem (valid 2000-2199),
future.pem (not valid before 2199: the R1's clock before ntpdate set it) and expired.pem (2000-2001). r1net's tests
and the host checks (tests/host/tlsserve.py) trust ca.pem through R1NET_TEST_ROOTS, which only host builds read."""
import datetime
import ipaddress
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import NameOID

HERE = Path(__file__).resolve().parent


def utc(y, m=1, d=1):
    return datetime.datetime(y, m, d, tzinfo=datetime.timezone.utc)


def name(cn):
    return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, cn)])


def pem(cert):
    return cert.public_bytes(serialization.Encoding.PEM)


ca_key = ec.generate_private_key(ec.SECP256R1())
ca = (x509.CertificateBuilder().subject_name(name("r1net test CA")).issuer_name(name("r1net test CA"))
      .public_key(ca_key.public_key()).serial_number(1).not_valid_before(utc(2000)).not_valid_after(utc(2199, 12, 31))
      .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
      .add_extension(x509.KeyUsage(digital_signature=True, content_commitment=False, key_encipherment=False,
                                   data_encipherment=False, key_agreement=False, key_cert_sign=True, crl_sign=True,
                                   encipher_only=False, decipher_only=False), critical=True)
      .sign(ca_key, hashes.SHA256()))
leaf_key = ec.generate_private_key(ec.SECP256R1())
(HERE / "ca.pem").write_bytes(pem(ca))
(HERE / "leaf.key").write_bytes(leaf_key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                                       serialization.NoEncryption()))
for serial, (file, start, end) in enumerate((("ok.pem", utc(2000), utc(2199, 12, 31)),
                                             ("future.pem", utc(2199), utc(2199, 12, 31)),
                                             ("expired.pem", utc(2000), utc(2001))), start=2):
    cert = (x509.CertificateBuilder().subject_name(name("localhost")).issuer_name(ca.subject)
            .public_key(leaf_key.public_key()).serial_number(serial).not_valid_before(start).not_valid_after(end)
            .add_extension(x509.SubjectAlternativeName([x509.DNSName("localhost"),
                                                        x509.IPAddress(ipaddress.ip_address("127.0.0.1"))]),
                           critical=False)
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            .add_extension(x509.ExtendedKeyUsage([x509.oid.ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
            .sign(ca_key, hashes.SHA256()))
    (HERE / file).write_bytes(pem(cert))
