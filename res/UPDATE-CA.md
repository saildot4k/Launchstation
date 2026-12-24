# Updater trust bundle

Both controller variants embed `res/LAUNCHSTATION-CA.PEM` in the ELF for
HTTPS updates and HDD installer downloads. The ZIP and PSU packages need
no separate PEM file. To supply your own bundle of public root certificates,
place `LAUNCHSTATION-CA.PEM` beside the running ELF. This replaces the
embedded bundle for new connections. The old filename is ignored.

Reviewed October 26, 2026. SHA-256 fingerprints below identify the DER
certificates, independently of PEM whitespace or line endings.

| Root | DER SHA-256 | Role |
| --- | --- | --- |
| Sectigo Public Server Authentication Root E46 | `c90f26f0fb1b4018b22227519b5ca2b53e2ca5b3be5cf18efe1bef47380c5383` | Observed GitHub API and website ECC certificate chains. |
| Sectigo Public Server Authentication Root R46 | `7bb647a62aeeac88bf257aa522d01ffea395e0ab45c73f93f65654ec38f25a06` | Retained Sectigo RSA root. |
| ISRG Root X1 | `96bcec06264976f37460779acf28c5a7cfe8a3c0aae11a8ffcee05c0bddf08c6` | Observed GitHub release-asset download chains. |
| Go Daddy Root Certificate Authority - G2 | `45140b3247eb9cc8c5b4f0d7b53091f73292089e6e5a63e2749dd3aca9198eda` | Archive.org system and language downloads. |

Sectigo publishes the roots in its [root hierarchy guide](https://www.sectigo.com/knowledge-base/detail/Access-New-Sectigo-Certificate-Chain).
Root E46 was downloaded from its published certificate URL,
`http://crt.sectigo.com/SectigoPublicServerAuthenticationRootE46.crt`, and its
DER bytes were checked against the fingerprint above and the distribution's
trusted self-signed Root E46. See [Let's Encrypt's certificate inventory](https://letsencrypt.org/certificates/) for ISRG Root X1.

The previous bundle lacked E46. A live check reproduced an issuer trust
failure for `api.github.com` and `github.com`; adding E46 allowed both to
verify. Both `release-assets.githubusercontent.com` and
`objects.githubusercontent.com` also verified with this bundle. These
observations do not guarantee future certificate chains will stay the same.

When changing the bundle, verify root fingerprints/provenance, repeat live
checks against API, website and actual release redirect hosts, and run
`tests/test_https_tls.py` plus the package/updater tests. Certificate/hostname/date
verification stays required. Do not add an unauthenticated fallback.

The updater leaves a custom CA file untouched. To return to the embedded
roots, move the override out of the app folder and restart Launchstation.
