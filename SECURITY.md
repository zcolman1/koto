# Security Policy

## Reporting a vulnerability

If you find a security issue in koto, please report it privately using GitHub's
[Private Vulnerability Reporting](https://github.com/zcolman1/koto/security/advisories/new)
instead of opening a public issue.

## Known device tradeoffs

The following are already documented in [KNOWN-ISSUES.md](KNOWN-ISSUES.md) and do not need to be
reported as vulnerabilities:

- **ADB has no password.** It is off by default and can be switched on in **Settings > System > ADB**.
- **Saved Wi-Fi passwords and service logins** are stored unencrypted in `/data/koto` on the R1's
  internal storage.
