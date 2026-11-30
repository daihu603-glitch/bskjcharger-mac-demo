"""Check signed EJC candidates with a ChargeStudio test build pinned to their public key."""
import argparse
import hashlib
import subprocess
import tempfile
from pathlib import Path
from zipfile import ZIP_STORED, ZipFile

from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("native", type=Path)
    parser.add_argument("packages", type=Path, nargs="+")
    args = parser.parse_args()
    native = args.native.resolve()
    for package in args.packages:
        subprocess.run([native, "simulate-internal", package], check=True)
        with ZipFile(package) as archive:
            original = {name: archive.read(name) for name in archive.namelist()}
        with tempfile.TemporaryDirectory() as folder:
            altered = Path(folder) / "altered.otazip"
            renamed = Path(folder) / "firmware.zip"
            renamed.write_bytes(package.read_bytes())
            if not subprocess.run([native, "signed-package", renamed], capture_output=True).returncode:
                raise AssertionError("An OTAZIP renamed to .zip was accepted")

            def reject(files):
                with ZipFile(altered, "w", ZIP_STORED) as archive:
                    for name, content in files.items():
                        archive.writestr(name, content)
                if not subprocess.run([native, "signed-package", altered], capture_output=True).returncode:
                    raise AssertionError("Invalid signed package was accepted")

            for name, data in original.items():
                reject({**original, name: data[:-1] + bytes([data[-1] ^ 1])})
            reject({name: data for name, data in original.items() if name != "ticket.sig"})
            key = ec.generate_private_key(ec.SECP256R1())
            manifest = original["manifest.json"] + b" "
            ticket = original["ticket.bin"][:92] + hashlib.sha256(manifest).digest()
            reject({**original, "manifest.json": manifest, "ticket.bin": ticket,
                    "ticket.sig": key.sign(ticket, ec.ECDSA(hashes.SHA256()))})
            print(f"{package.name}: tampered entries, missing signature and foreign signer rejected")


if __name__ == "__main__":
    main()
