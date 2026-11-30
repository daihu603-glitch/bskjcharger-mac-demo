"""Check native and Python formats with the native CTest helper."""
import pathlib
import struct
import subprocess
import sys
import tempfile
import zipfile
import hashlib

LEGACY_SOURCE = pathlib.Path(__file__).resolve().parents[1] / "archive" / "python" / "source"
sys.path.insert(0, str(LEGACY_SOURCE))
import ota_host
import encrypted_ota
from pack_ota import bundle_manifest, pack_bundle
from vendor import wpg_lib

PASSWORD = "ChargeStudio 测试密码 2026"


def main():
    native = pathlib.Path(sys.argv[1]).resolve()
    data = (pathlib.Path(sys.argv[2]).read_bytes() if len(sys.argv) > 2
            else struct.pack("<II", 0x20002000, 0x08004009) + b"firmware" * 15)
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        raw = root / "app.bin"
        raw.write_bytes(data)
        encrypted = root / "app.tdotac"
        decoded = root / "decoded.bin"
        packer = LEGACY_SOURCE / "pack_ota.py"
        command = [sys.executable, packer, raw, "--version", "v0.06", "--password-stdin"]
        password = (PASSWORD + "\n").encode("utf-8")
        subprocess.run(command, input=password, check=True)
        assert encrypted_ota.read_app(encrypted, PASSWORD) == (data, 6)
        package = encrypted.read_bytes()
        duplicate = subprocess.run(command, input=password, capture_output=True)
        assert duplicate.returncode == 1 and encrypted.read_bytes() == package
        assert subprocess.run([native, "unpack", encrypted, decoded], capture_output=True).returncode != 0
        encrypted.write_bytes(package[:-1] + bytes([package[-1] ^ 1]))
        assert subprocess.run([native, "unpack", encrypted, decoded], capture_output=True).returncode == 1
        ordinary = root / "app.tdota"
        ordinary.write_bytes(ota_host.build_image(data, 6))
        assert subprocess.run([native, "unpack", ordinary, decoded], capture_output=True).returncode != 0

        assets = b"asset" * 123
        paired = (struct.pack("<II", 0x20002000, 0x08004009) + b"VINAPRF\x01"
                  + struct.pack("<BBBHHHI", 1, 3, 2, 160, 80, 6, 0x30001)
                  + b"ASET" + hashlib.sha256(assets).digest())
        bundle = root / "bundle.zip"
        with zipfile.ZipFile(bundle, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            archive.writestr("app.tdota", ota_host.build_image(paired, 6))
            archive.writestr("assets.bin", assets)
        assert subprocess.run([native, "unpack", bundle, decoded], capture_output=True).returncode != 0
        with zipfile.ZipFile(bundle, "w", compression=zipfile.ZIP_STORED) as archive:
            archive.writestr("app.tdota", ota_host.build_image(paired, 6))
            archive.writestr("assets.bin", assets + b"x")
        rejected = subprocess.run([native, "unpack", bundle, decoded], capture_output=True)
        assert rejected.returncode != 0 and rejected.stderr

        four_port = (struct.pack("<II", 0x20002000, 0x08004009) + b"VINAPRF\x01"
                     + struct.pack("<BBBHHHI", 1, 1, 4, 172, 320, 6, 0x10001)
                     + b"ASET" + hashlib.sha256(assets).digest())
        raw.write_bytes(four_port)
        asset_path = root / "assets.bin"
        asset_path.write_bytes(assets)
        new_bundle = root / "four-port.tdotac"
        bundle_command = [sys.executable, packer, raw, "--assets", asset_path,
                          "--output", new_bundle, "--password-stdin"]
        subprocess.run(bundle_command, input=password, check=True)
        assert subprocess.run([native, "simulate-bundle", new_bundle], capture_output=True).returncode != 0
        asset_path.write_bytes(assets + b"x")
        mismatch = subprocess.run(bundle_command + ["--output", root / "bad.tdotac"],
                                  input=password, capture_output=True)
        assert mismatch.returncode == 1 and not (root / "bad.tdotac").exists()
        manifest = bundle_manifest(four_port, assets)
        manifest["target"]["product_id"] = 3
        new_bundle.write_bytes(pack_bundle(four_port, assets, PASSWORD, manifest))
        assert subprocess.run([native, "unpack", new_bundle, decoded], capture_output=True).returncode == 1

        width, height = 172, 320
        palette = [(0, 0, 0), (8, 4, 8), (248, 252, 248), (64, 128, 24)]
        rgb = [palette[(index // 73 + index % 127) % len(palette)] if index >= 1050
               else palette[0] for index in range(width * height)]
        ppm = root / "image.ppm"
        ppm.write_bytes(f"P6\n{width} {height}\n255\n".encode() + bytes(c for p in rgb for c in p))
        wpg = root / "image.wpg"
        subprocess.run([native, "wpg", ppm, wpg], check=True)
        pixels = [wpg_lib.rgb565(*p) for p in rgb]
        assert wpg.read_bytes() == (wpg_lib.encode_header(width, height)
                                    + wpg_lib.encode_v0_exact(pixels, width, height))
        print("Legacy packages rejected by ChargeStudio; Python packer and exact WPG checks passed")


if __name__ == "__main__":
    main()
