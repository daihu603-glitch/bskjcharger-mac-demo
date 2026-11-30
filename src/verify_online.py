"""Verify native OTA downloads against a disposable local HTTPS server."""
import datetime as dt
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from ipaddress import ip_address
import json
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
from threading import Thread

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID


def create_certificates(root):
    def name(text):
        return x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, text)])

    def build(subject, issuer, key):
        now = dt.datetime.now(dt.timezone.utc)
        return (x509.CertificateBuilder().subject_name(subject).issuer_name(issuer)
                .public_key(key.public_key()).serial_number(x509.random_serial_number())
                .not_valid_before(now - dt.timedelta(days=1))
                .not_valid_after(now + dt.timedelta(days=1)))

    ca_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    ca_name = name("ChargeStudio temporary test CA")
    ca = (build(ca_name, ca_name, ca_key)
          .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
          .sign(ca_key, hashes.SHA256()))
    server_key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    leaf = (build(name("127.0.0.1"), ca_name, server_key)
            .add_extension(x509.SubjectAlternativeName([x509.IPAddress(ip_address("127.0.0.1"))]), critical=False)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
            .sign(ca_key, hashes.SHA256()))
    (root / "ca.pem").write_bytes(ca.public_bytes(serialization.Encoding.PEM))
    (root / "server.pem").write_bytes(leaf.public_bytes(serialization.Encoding.PEM))
    (root / "server.key").write_bytes(server_key.private_bytes(
        serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))


PACKAGE = b"firmware-download-fixture" * 10000


def entry(version, product=1):
    target = {"product_id": product, "ports": 4, "width": 172, "height": 320, "boot_target": 0x171}
    return {"target": target, "version": version, "verification": "host", "min_boot": 4,
            "components": ["mcu_app", "spi_assets"], "notes": "HTTPS test package",
            "file": "fw.otazip", "url": "files/fw.otazip", "size": len(PACKAGE),
            "sha256": hashlib.sha256(PACKAGE).hexdigest()}


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/catalog.json":
            data = json.dumps({"schema": 1, "releases": [
                entry(7), entry(8), entry(6), entry(9, 3),
            ]}).encode()
        elif self.path == "/files/fw.otazip":
            data = PACKAGE
        elif self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "https://example.invalid/")
            self.end_headers()
            return
        else:
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except (BrokenPipeError, ConnectionResetError, ssl.SSLEOFError):
            pass

    def log_message(self, *_):
        pass


def main():
    binary = Path(sys.argv[1]).resolve()
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        create_certificates(root)
        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(root / "server.pem", root / "server.key")
            server.socket = ctx.wrap_socket(server.socket, server_side=True)
            worker = Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                subprocess.run([binary, "online", f"https://127.0.0.1:{server.server_port}/catalog.json",
                                root / "ca.pem"], check=True, timeout=35)
            finally:
                server.shutdown()
                worker.join()


if __name__ == "__main__":
    main()
