"""Prepare only the pinned library sources from the reference archive."""
import argparse
import hashlib
from pathlib import Path
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parent
DIGEST = "524db703502bfb29407a628fda979de8eb1e896f7c49ea7a869ba10fb2e33087"
PREFIX = "tai-lieu/reports/ESP32-QUIC/"
PARTS = {"components/ngtcp2/": "ngtcp2", "components/coreMQTT/": "coreMQTT",
         "managed_components/wolfssl__wolfssl/": "wolfssl"}

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path)
    args = parser.parse_args()
    if hashlib.sha256(args.archive.read_bytes()).hexdigest() != DIGEST:
        parser.error("Reference archive SHA-256 mismatch")
    with ZipFile(args.archive) as archive:
        for name in archive.namelist():
            if name.endswith("/"):
                continue
            for prefix, component in PARTS.items():
                if not name.startswith(PREFIX + prefix):
                    continue
                rel = Path(name[len(PREFIX + prefix):])
                if rel.name in {"idf_component.yml", ".git"} or ".git" in rel.parts:
                    continue
                dest = ROOT / "vendor" / component / rel
                dest.parent.mkdir(parents=True, exist_ok=True)
                data = archive.read(name)
                if component == "ngtcp2" and rel.as_posix() == "CMakeLists.txt":
                    data = data.replace(b"../../managed_components/wolfssl__wolfssl", b"../wolfssl")
                    data = data.replace(b'#define WORDS_BIGENDIAN 0', b'/* WORDS_BIGENDIAN undefined */')
                dest.write_bytes(data)
    print("Prepared ngtcp2, coreMQTT and wolfSSL in", ROOT / "vendor")

if __name__ == "__main__":
    main()
