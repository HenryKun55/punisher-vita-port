#!/usr/bin/env python3
"""The Vita update check's certificate list: a few roots out of curl's bundle.

On the console every certificate OpenSSL parses holds kernel semaphores (its
locks: pthread_rwlock_init in the vitasdk's pthread makes them with
sceKernelCreateSema), and the whole bundle (121 roots) ran out of them:
"BIO_new: malloc failure", then curl 77. Only the roots GitHub's chains end at
are kept, and a few in reserve.

    tools/vita_cacert.py cacert-full.pem > platform/vita/updater/cacert.pem

(cacert-full.pem: https://curl.se/ca/cacert.pem). The chains, checked with
"openssl s_client -showcerts" (2026-12-18):
  github.com, api.github.com, codeload.github.com:
    Sectigo DV E36 <- Sectigo Public Server Authentication Root E46
    <- USERTrust ECC Certification Authority
  objects.githubusercontent.com, release-assets.githubusercontent.com:
    Let's Encrypt YR2 <- ISRG Root YR <- ISRG Root X1
"""
import re
import sys

ROOTS = [
    # the chains' ends now
    "USERTrust ECC Certification Authority",
    "ISRG Root X1",
    # in reserve: the same issuers' other roots, and GitHub's earlier one
    "Sectigo Public Server Authentication Root E46",
    "Sectigo Public Server Authentication Root R46",
    "USERTrust RSA Certification Authority",
    "ISRG Root X2",
    "DigiCert Global Root G2",
]


def main():
    text = open(sys.argv[1], encoding="utf-8").read()
    date = re.search(r"Certificate data from Mozilla as of: (.*)", text)
    blocks = {}
    for m in re.finditer(r"\n([^\n#=][^\n]*)\n=+\n(-----BEGIN CERTIFICATE-----.*?-----END CERTIFICATE-----)\n", text, re.S):
        blocks[m.group(1).strip()] = m.group(2)
    missing = [n for n in ROOTS if n not in blocks]
    if missing:
        sys.exit("not in the bundle: " + ", ".join(missing))
    out = ["## The Vita update check's root certificates: %d of curl's bundle (curl.se/ca, MPL 2.0)" % len(ROOTS),
           "## Certificate data from Mozilla as of: %s" % (date.group(1) if date else "?"),
           "## Made by tools/vita_cacert.py (why so few: see there).", ""]
    for n in ROOTS:
        out += [n, "=" * len(n), blocks[n], ""]
    sys.stdout.write("\n".join(out))


main()
