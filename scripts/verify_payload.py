#!/usr/bin/env python3
"""Checks the official signed OBS Game Capture payload without Windows.

Every file must have the pinned SHA-256 and carry an Authenticode signature
that was made over this file with the pinned certificate. The pins are in
runtime-dependencies.json; the manifest next to the files has to agree with
them but is not trusted by itself.

The signature is checked completely against the pinned certificate: digest of
the file, digest of the signed content, and the RSA or ECDSA signature. Whether the
certificate leads to a trusted root is left to osslsigncode and to the Windows
gate, because it depends on the root store of the system.

Usage: verify_payload.py [--payload <dir>] [--pins <runtime-dependencies.json>] [--staged]

--staged checks the obs-hook folder of a build or package: the official files
as above, Shard's Vulkan layer descriptions as they are in the source tree and
the graphics-offsets helpers.
"""

import argparse
import hashlib
import json
import pathlib
import struct
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

OID_SIGNED_DATA = bytes.fromhex("2a864886f70d010702")
OID_INDIRECT_DATA = bytes.fromhex("2b060104018237020104")
OID_MESSAGE_DIGEST = bytes.fromhex("2a864886f70d010904")
OID_RSA = bytes.fromhex("2a864886f70d010101")
OID_EC = bytes.fromhex("2a8648ce3d0201")
HASHES = {
    bytes.fromhex("2b0e03021a"): "sha1",
    bytes.fromhex("608648016503040201"): "sha256",
    bytes.fromhex("608648016503040202"): "sha384",
    bytes.fromhex("608648016503040203"): "sha512",
}
# NIST P-256 and P-384: prime, b, order, generator (a is -3).
CURVES = {
    bytes.fromhex("2a8648ce3d030107"): (
        0xFFFFFFFF00000001000000000000000000000000FFFFFFFFFFFFFFFFFFFFFFFF,
        0x5AC635D8AA3A93E7B3EBBD55769886BC651D06B0CC53B0F63BCE3C3E27D2604B,
        0xFFFFFFFF00000000FFFFFFFFFFFFFFFFBCE6FAADA7179E84F3B9CAC2FC632551,
        (
            0x6B17D1F2E12C4247F8BCE6E563A440F277037D812DEB33A0F4A13945D898C296,
            0x4FE342E2FE1A7F9B8EE7EB4A7C0F9E162BCE33576B315ECECBB6406837BF51F5,
        ),
    ),
    bytes.fromhex("2b81040022"): (
        0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEFFFFFFFF0000000000000000FFFFFFFF,
        0xB3312FA7E23EE7E4988E056BE3F82D19181D9C6EFE8141120314088F5013875AC656398D8A2ED19D2A85C8EDD3EC2AEF,
        0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFC7634D81F4372DDF581A0DB248B0A77AECEC196ACCC52973,
        (
            0xAA87CA22BE8B05378EB1C71EF320AD746E1D3B628BA79B9859F741E082542A385502F25DBF55296C3A545E3872760AB7,
            0x3617DE4A96262C6F5D9E98BF9292DC29F8F41DBD289A147CE9DA3113B5F0B8C00A60B1CE1D7E819D7A431D7C90EA0E5F,
        ),
    ),
}


class Bad(Exception):
    pass


class Node:
    """One DER element."""

    def __init__(self, data, start=0):
        self.tag = data[start]
        length = data[start + 1]
        head = 2
        if length & 0x80:
            count = length & 0x7F
            if not 1 <= count <= 4:
                raise Bad("unsupported DER length")
            length = int.from_bytes(data[start + 2 : start + 2 + count], "big")
            head += count
        self.value = data[start + head : start + head + length]
        self.raw = data[start : start + head + length]
        if len(self.value) != length:
            raise Bad("truncated DER element")

    def children(self):
        items, at = [], 0
        while at < len(self.value):
            items.append(Node(self.value, at))
            at += len(items[-1].raw)
        return items


def authenticode_parts(data):
    """The signature blob and the bytes of the file that it covers."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    if data[:2] != b"MZ" or data[pe : pe + 4] != b"PE\0\0":
        raise Bad("not a Windows program")
    optional = pe + 24
    magic = struct.unpack_from("<H", data, optional)[0]
    entry = optional + (112 if magic == 0x20B else 96) + 4 * 8
    table, size = struct.unpack_from("<II", data, entry)
    if table == 0 or size < 8:
        raise Bad("not signed")
    if table + size != len(data):
        raise Bad("data after the signature")
    length, _revision, kind = struct.unpack_from("<IHH", data, table)
    if kind != 2 or length > size:
        raise Bad("unknown signature type")
    checksum = optional + 64
    covered = data[:checksum] + data[checksum + 4 : entry] + data[entry + 8 : table]
    return data[table + 8 : table + length], covered


def check_rsa(key_bits, signature, digest_name, digest):
    """PKCS #1 v1.5."""
    modulus, exponent = (int.from_bytes(n.value, "big") for n in Node(key_bits).children())
    size = (modulus.bit_length() + 7) // 8
    message = pow(int.from_bytes(signature, "big"), exponent, modulus).to_bytes(size, "big")
    oid = next(k for k, v in HASHES.items() if v == digest_name)
    inner = bytes([6, len(oid)]) + oid
    for parameters in (b"\x05\x00", b""):
        algorithm = bytes([0x30, len(inner + parameters)]) + inner + parameters
        body = algorithm + bytes([4, len(digest)]) + digest
        info = bytes([0x30, len(body)]) + body
        if message == b"\x00\x01" + b"\xff" * (size - len(info) - 3) + b"\x00" + info:
            return True
    return False


def check_ecdsa(curve, key_bits, signature, digest):
    prime, b, order, generator = curve

    def add(left, right):
        if left is None or right is None:
            return left or right
        (x1, y1), (x2, y2) = left, right
        if x1 == x2:
            if (y1 + y2) % prime == 0:
                return None
            slope = (3 * x1 * x1 - 3) * pow(2 * y1, -1, prime)
        else:
            slope = (y2 - y1) * pow(x2 - x1, -1, prime)
        x = (slope * slope - x1 - x2) % prime
        return x, (slope * (x1 - x) - y1) % prime

    def multiply(factor, point):
        result = None
        while factor:
            if factor & 1:
                result = add(result, point)
            point = add(point, point)
            factor >>= 1
        return result

    size = (prime.bit_length() + 7) // 8
    if len(key_bits) != 1 + 2 * size or key_bits[0] != 4:
        raise Bad("unsupported key format")
    key = int.from_bytes(key_bits[1 : 1 + size], "big"), int.from_bytes(key_bits[1 + size :], "big")
    if (key[1] ** 2 - (key[0] ** 3 - 3 * key[0] + b)) % prime:
        raise Bad("the signer's key is not valid")
    r, s = (int.from_bytes(n.value, "big") for n in Node(signature).children())
    if not (0 < r < order and 0 < s < order):
        return False
    value = int.from_bytes(digest, "big") >> max(0, len(digest) * 8 - order.bit_length())
    inverse = pow(s, -1, order)
    point = add(multiply(value * inverse % order, generator), multiply(r * inverse % order, key))
    return point is not None and point[0] % order == r


def check_signature(data):
    """Returns the SHA-1 thumbprint and common name of the actual signer."""
    blob, covered = authenticode_parts(data)
    content_info = Node(blob).children()
    if content_info[0].value != OID_SIGNED_DATA:
        raise Bad("no signed data")
    signed = content_info[1].children()[0].children()
    encapsulated = signed[2].children()
    if encapsulated[0].value != OID_INDIRECT_DATA:
        raise Bad("no Authenticode content")
    content = encapsulated[1].children()[0]
    algorithm, digest = content.children()[1].children()
    name = HASHES.get(algorithm.children()[0].value)
    if name is None or name == "sha1":
        raise Bad("the file digest does not use SHA-2")
    if hashlib.new(name, covered).digest() != digest.value:
        raise Bad("the file was changed after it was signed")

    certificates = next(n for n in signed[3:] if n.tag == 0xA0).children()
    infos = signed[-1].children()
    if len(infos) != 1:
        raise Bad("expected one signer")
    info = infos[0].children()
    issuer, serial = info[1].children()
    digest_name = HASHES[info[2].children()[0].value]
    attributes = info[3]
    if attributes.tag != 0xA0:
        raise Bad("no signed attributes")
    recorded = None
    for attribute in attributes.children():
        oid, values = attribute.children()
        if oid.value == OID_MESSAGE_DIGEST:
            recorded = values.children()[0].value
    if recorded != hashlib.new(digest_name, content.value).digest():
        raise Bad("the signed content was changed")

    # The certificate that belongs to this signature, not just any one that
    # was put into the file.
    for certificate in certificates:
        fields = certificate.children()[0].children()
        fields = fields[1:] if fields[0].tag == 0xA0 else fields
        if fields[0].raw == serial.raw and fields[2].raw == issuer.raw:
            break
    else:
        raise Bad("the signer's certificate is missing")
    subject, key_info = fields[4], fields[5]
    digest = hashlib.new(digest_name, b"\x31" + attributes.raw[1:]).digest()
    algorithm = key_info.children()[0].children()
    key_bits = key_info.children()[1].value[1:]
    if algorithm[0].value == OID_RSA:
        valid = check_rsa(key_bits, info[5].value, digest_name, digest)
    elif algorithm[0].value == OID_EC and algorithm[1].value in CURVES:
        valid = check_ecdsa(CURVES[algorithm[1].value], key_bits, info[5].value, digest)
    else:
        raise Bad("the signer uses an unknown kind of key")
    if not valid:
        raise Bad("the signature does not belong to the certificate")

    common_name = ""
    for part in subject.children():
        oid_node, text = part.children()[0].children()
        if oid_node.value == b"\x55\x04\x03":
            common_name = text.value.decode("utf-8", "replace")
    return hashlib.sha1(certificate.raw).hexdigest().upper(), common_name


def verify(payload, pins_file, staged=False):
    obs = json.loads(pins_file.read_text(encoding="utf-8-sig"))["obs"]
    files = obs["hookPayloadFiles"]
    layers = obs["hookPayloadLayers"]
    programs = []
    if staged:
        source = ROOT / obs["hookPayloadStaged"]["layerSource"]
        layers = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in source.glob("*.json")}
        programs = obs["hookPayloadStaged"]["programs"]
    if not files:
        raise Bad(f"No Game Capture payload files are pinned in {pins_file}")
    manifest_path = payload / "manifest.json"
    if not manifest_path.is_file():
        raise Bad(f"Official OBS Game Capture payload manifest not found: {manifest_path}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    if manifest.get("obsVersion") != obs["version"]:
        raise Bad(f"payload version mismatch: expected {obs['version']}, got {manifest.get('obsVersion')}")
    if manifest.get("signer") != obs["hookPayloadSigner"] or manifest.get("files") != files:
        raise Bad("Payload manifest does not match the pins")
    expected = {*files, *layers, *programs, "manifest.json"}
    extra = [p for p in payload.rglob("*") if not p.is_dir() and str(p.relative_to(payload)) not in expected]
    if extra:
        raise Bad(f"Unexpected file in the Game Capture payload: {extra[0]}")
    # Without one of these, games of that architecture are never hooked, which
    # nothing else would report.
    for name in programs:
        if not (payload / name).is_file():
            raise Bad(f"Game Capture helper missing: {payload / name}")
    for name, pin in [*files.items(), *((n, {"sha256": h}) for n, h in layers.items())]:
        path = payload / name
        if not path.is_file():
            raise Bad(f"Official OBS Game Capture payload missing: {path}")
        data = path.read_bytes()
        if (actual := hashlib.sha256(data).hexdigest()) != pin["sha256"].lower():
            raise Bad(f"payload hash mismatch for {path}: expected {pin['sha256']}, got {actual}")
        if name in layers:
            continue
        try:
            thumbprint, signer = check_signature(data)
        except (Bad, IndexError, KeyError, StopIteration, ValueError, struct.error) as error:
            raise Bad(f"Authenticode verification failed for {path}: {error}") from error
        if thumbprint != pin["signerThumbprint"].upper() or signer != obs["hookPayloadSigner"]:
            raise Bad(f"payload signer mismatch for {path}: got '{signer}'/{thumbprint}")
    return len(files)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--payload", type=pathlib.Path)
    parser.add_argument("--pins", type=pathlib.Path, default=ROOT / "runtime-dependencies.json")
    parser.add_argument("--staged", action="store_true")
    arguments = parser.parse_args()
    payload = arguments.payload
    if payload is None:
        payload = ROOT / json.loads(arguments.pins.read_text(encoding="utf-8-sig"))["obs"]["hookPayload"]
    try:
        count = verify(payload, arguments.pins, arguments.staged)
    except Bad as error:
        sys.exit(f"{error}")
    print(f"==> Verified official signed OBS Studio Game Capture payload ({count} files) ==")


if __name__ == "__main__":
    main()
