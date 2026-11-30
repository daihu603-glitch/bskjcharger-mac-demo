"""Exercise archive-bound OTA packages with a disposable signing key and native test build."""
from copy import deepcopy
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
import tempfile
from zipfile import ZipFile

from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec


def main():
    native = Path(__file__).resolve().parent
    key = ec.generate_private_key(ec.SECP256R1())
    app = struct.pack("<II", 0x20002000, 0x08004011) + bytes(range(128))
    assets = bytes(reversed(range(256)))
    app_hash, asset_hash = sha256(app).digest(), sha256(assets).digest()
    with tempfile.TemporaryDirectory(prefix="charge-archive-verification-") as tmp:
        root = Path(tmp)
        public = root / "fixture-public.pem"
        public.write_bytes(key.public_key().public_bytes(serialization.Encoding.PEM,
                                                         serialization.PublicFormat.SubjectPublicKeyInfo))
        build = root / "build"
        subprocess.run(["cmake", "-G", "Ninja", "-S", str(native), "-B", str(build),
                        "-DBUILD_TESTING=ON", "-DOTA_PUBLIC_KEY_FILE=" + public.as_posix()], check=True)
        subprocess.run(["cmake", "--build", str(build), "--target", "ota_native_test", "--parallel", "5"], check=True)
        tool = next(path for path in build.glob("ota_native_test*") if path.is_file())
        for combined in (False, True):
            meta = dict(schema=2, kind="otazip", verification="host", release_version="1.2.3-rc.1+build.2",
                        release_tag="BSKJ/TD009/v1.2.3-rc.1+build.2", min_boot=6,
                        target=dict(keil_target="TD_009_F071_APP", boot_target=0x171, product_id=1, ports=4,
                                    width=172, height=320, layout_id=0x10001),
                        components=[dict(type="mcu_app", file="app.bin", size=len(app), version=23, sha256=app_hash.hex())])
            if combined:
                meta["components"].append(dict(type="spi_assets", file="assets.bin", size=len(assets), sha256=asset_hash.hex()))
            else:
                meta["requires"] = {"spi_assets": {"size": len(assets), "sha256": asset_hash.hex()}}
            path = root / "fixture.otazip"

            def write(document, magic=b"OTAZIP02", target_id=0x171):
                encoded = json.dumps(document).encode()
                ticket = struct.pack("<8s4H3I", magic, target_id, 6, 23, 3 if combined else 1,
                                     0x10001, len(app), len(assets)) + app_hash + asset_hash + sha256(encoded).digest()
                with ZipFile(path, "w") as archive:
                    archive.writestr("manifest.json", encoded)
                    archive.writestr("ticket.bin", ticket)
                    archive.writestr("ticket.sig", key.sign(ticket, ec.ECDSA(hashes.SHA256())))
                    archive.writestr("app.bin", app)
                    if combined:
                        archive.writestr("assets.bin", assets)

            def reject():
                result = subprocess.run([tool, "signed-package", path], capture_output=True)
                if result.returncode == 0:
                    raise AssertionError("Invalid signed package accepted")

            write(meta)
            subprocess.run([tool, "simulate-internal", path], check=True)
            subprocess.run([tool, "verify-archive-entry", path], check=True)
            write(meta, magic=b"OTAZIP01")
            reject()
            write(meta, target_id=0x172)
            reject()
            for version in ("1.2.3-01", "stable"):
                write(dict(meta, release_version=version))
                reject()
            corrupted = deepcopy(meta)
            if combined:
                corrupted["components"][1]["sha256"] = "0" * 64
            else:
                corrupted["requires"]["spi_assets"]["size"] -= 1
            write(corrupted)
            reject()
        print("Signed MCU-only and combined updates, archive matching and mismatched metadata checks passed")


if __name__ == "__main__":
    main()
