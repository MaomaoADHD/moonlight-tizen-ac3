#!/usr/bin/env python3
"""Install the pinned official Tizen certificate-generator into Tizen Studio."""
import io
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath

VERSION = "0.1.5"
ARCHIVE_URL = (
    "https://download.tizen.org/sdk/tizenstudio/official/binary/"
    f"certificate-generator_{VERSION}_ubuntu-64.zip"
)
OFFICIAL_HOST = "download.tizen.org"
MAX_ARCHIVE_SIZE = 64 * 1024 * 1024
CA_CERT = "certificates/developer/tizen-developer-ca.cer"
CA_KEY = "certificates/developer/tizen-developer-ca-privatekey.pem"


def fetch_archive():
    parsed = urllib.parse.urlparse(ARCHIVE_URL)
    if parsed.scheme != "https" or parsed.hostname != OFFICIAL_HOST:
        raise RuntimeError("Refusing certificate-generator download from a non-official host")
    request = urllib.request.Request(
        ARCHIVE_URL, headers={"User-Agent": "Moonlight-Tizen-Build/1.0"}
    )
    with urllib.request.urlopen(request, timeout=90) as response:
        data = response.read(MAX_ARCHIVE_SIZE + 1)
    if not data or len(data) > MAX_ARCHIVE_SIZE:
        raise RuntimeError(f"Unexpected certificate-generator archive size: {len(data)}")
    return data


def generator_relative_path(name):
    parts = PurePosixPath(name).parts
    for index in range(len(parts) - 1):
        if parts[index:index + 2] == ("tools", "certificate-generator"):
            return PurePosixPath(*parts[index + 2:])
    return None


def extract_generator(archive_bytes, staging):
    extracted = 0
    with zipfile.ZipFile(io.BytesIO(archive_bytes)) as archive:
        for info in archive.infolist():
            relative = generator_relative_path(info.filename)
            if relative is None or not relative.parts or info.is_dir():
                continue
            # Reject traversal and write only the certificate-generator subtree.
            if any(part in ("", ".", "..") for part in relative.parts):
                raise RuntimeError(f"Unsafe path in official archive: {info.filename}")
            destination = staging.joinpath(*relative.parts)
            destination.parent.mkdir(parents=True, exist_ok=True)
            with archive.open(info) as source, destination.open("wb") as target:
                shutil.copyfileobj(source, target)
            mode = (info.external_attr >> 16) & 0o777
            if mode:
                os.chmod(destination, mode)
            extracted += 1
    if not extracted:
        raise RuntimeError("certificate-generator directory not found in official archive")

    cert = staging / CA_CERT
    key = staging / CA_KEY
    if not cert.is_file() or not key.is_file():
        raise RuntimeError("The official package does not contain the expected Tizen developer CA and key")
    if not any(staging.rglob("*.jar")):
        raise RuntimeError("The official certificate-generator package contains no JAR files")


def openssl_certificate_args(cert):
    for form in ("DER", "PEM"):
        result = subprocess.run(
            ["openssl", "x509", "-in", str(cert), "-inform", form, "-noout"],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE,
        )
        if result.returncode == 0:
            return ["openssl", "x509", "-in", str(cert), "-inform", form]
    raise RuntimeError("Downloaded Tizen developer CA is not a readable X.509 certificate")


def validate_pair(staging):
    cert = staging / CA_CERT
    key = staging / CA_KEY
    conf = staging / "certificates/developer/conf.ini"
    if not conf.is_file():
        raise RuntimeError("The official package is missing certificates/developer/conf.ini")
    match = re.search(
        r"^\s*PASSWD_OF_ISSUER_FOR_DEV\s*=\s*(.*?)\s*$",
        conf.read_text(encoding="utf-8"),
        flags=re.MULTILINE,
    )
    if not match:
        raise RuntimeError("Could not read the developer CA key password from conf.ini")

    cert_cmd = openssl_certificate_args(cert)
    cert_public = subprocess.check_output(cert_cmd + ["-pubkey", "-noout"])
    key_result = subprocess.run(
        ["openssl", "pkey", "-in", str(key), "-passin", "stdin", "-pubout"],
        input=(match.group(1) + "\n").encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
    )
    if key_result.returncode:
        raise RuntimeError("The developer CA private key in the official package could not be decrypted")
    if cert_public.strip() != key_result.stdout.strip():
        raise RuntimeError("Tizen developer CA certificate and private key do not match")
    details = subprocess.check_output(
        cert_cmd + ["-subject", "-issuer", "-dates"], text=True
    ).strip()
    print(f"Validated official certificate-generator {VERSION}")
    print(details)


def install(staging, target):
    target.parent.mkdir(parents=True, exist_ok=True)
    # Tizen Studio package-manager directories can be mounted separately, so
    # rename() is not guaranteed to work across the SDK's filesystem layout.
    if target.is_symlink():
        target.unlink()
    elif target.exists():
        shutil.rmtree(target)
    shutil.copytree(staging, target)


def main():
    if len(sys.argv) != 2:
        raise SystemExit("Usage: install-certificate-generator.py TIZEN_STUDIO_TOOLS_DIR")
    tools_dir = Path(sys.argv[1]).resolve()
    target = tools_dir / "certificate-generator"
    if not tools_dir.is_dir():
        raise RuntimeError(f"Tizen Studio tools directory does not exist: {tools_dir}")

    with tempfile.TemporaryDirectory(prefix="moonlight-cert-generator-") as temporary:
        staging = Path(temporary) / "certificate-generator"
        staging.mkdir()
        extract_generator(fetch_archive(), staging)
        validate_pair(staging)
        install(staging, target)
    print(f"Installed certificate-generator {VERSION} at {target}")


if __name__ == "__main__":
    main()
