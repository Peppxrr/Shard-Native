#!/usr/bin/env python3
"""Proves that verify_payload.py refuses changed, unsigned and foreign files.

Where a case is about the signature, the pins and the manifest of the copy get
the changed file's own hash, so that only the signature check can refuse it.
"""

import hashlib
import json
import pathlib
import shutil
import struct
import sys
import tempfile

# Python started with -I does not look next to the script by itself.
sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import verify_payload as gate  # noqa: E402

PINS = gate.ROOT / "runtime-dependencies.json"


def unsigned(data):
    entry = security_entry(data)
    table = struct.unpack_from("<I", data, entry)[0]
    return data[:entry] + bytes(8) + data[entry + 8 : table]


def flip(data, at):
    return data[:at] + bytes([data[at] ^ 1]) + data[at + 1 :]


def main():
    obs = json.loads(PINS.read_text(encoding="utf-8"))["obs"]
    source = gate.ROOT / obs["hookPayload"]
    cases = 0
    with tempfile.TemporaryDirectory(prefix="shard-payload-test-") as folder:
        base = pathlib.Path(folder)
        payload, pins = base / "payload", base / "pins.json"

        def reset():
            shutil.rmtree(payload, ignore_errors=True)
            shutil.copytree(source, payload)
            shutil.copyfile(PINS, pins)

        def expect(name, thumbprint=None, only_manifest=False):
            digest = hashlib.sha256((payload / name).read_bytes()).hexdigest()
            for path in [payload / "manifest.json"] + ([] if only_manifest else [pins]):
                data = json.loads(path.read_text(encoding="utf-8"))
                entry = (data["obs"]["hookPayloadFiles"] if path == pins else data["files"])[name]
                entry["sha256"] = digest
                if thumbprint:
                    entry["signerThumbprint"] = thumbprint
                path.write_text(json.dumps(data), encoding="utf-8")

        def rejected(label, reason, staged=False):
            nonlocal cases
            try:
                gate.verify(payload, pins, staged)
            except gate.Bad as error:
                if reason not in str(error):
                    sys.exit(f"{label} failed for another reason than '{reason}': {error}")
                cases += 1
                print(f"  rejected: {label}")
                return
            sys.exit(f"{label} MUST fail the gate")

        reset()
        gate.verify(payload, pins)
        print("  accepted: clean copy")
        for name in obs["hookPayloadFiles"]:
            original = (source / name).read_bytes()
            reset()
            (payload / name).write_bytes(flip(original, 0x400))
            rejected(f"{name} with one changed byte", "hash mismatch")
            expect(name, only_manifest=True)
            rejected(f"{name} changed together with the manifest", "does not match the pins")
            expect(name)
            rejected(f"{name} changed, with a matching hash", "changed after it was signed")
            # The signature value is the last large block of the signer info;
            # flip bytes all through the certificate table.
            table = struct.unpack_from("<I", original, security_entry(original))[0]
            for at in range(table + 64, len(original) - 8, 997):
                (payload / name).write_bytes(flip(original, at))
                expect(name)
                try:
                    gate.verify(payload, pins)
                except gate.Bad:
                    continue
                # Only parts outside the signer's own data may change without
                # notice: other certificates and the timestamp.
                if gate.check_signature(flip(original, at)) != gate.check_signature(original):
                    sys.exit(f"{name}: a changed signature at {at} was accepted")
            (payload / name).write_bytes(unsigned(original))
            expect(name)
            rejected(f"{name} without its signature", "not signed")
            (payload / name).unlink()
            rejected(f"missing {name}", "payload missing")

        reset()
        shutil.copyfile(source / "inject-helper64.exe", payload / "graphics-hook64.dll")
        expect("graphics-hook64.dll")
        rejected("file signed with another OBS certificate", "signer mismatch")

        for foreign in foreign_signed_files():
            reset()
            shutil.copyfile(foreign, payload / "graphics-hook64.dll")
            expect("graphics-hook64.dll")
            rejected("file signed by another publisher", "signer mismatch")
            thumbprint, _ = gate.check_signature(foreign.read_bytes())
            expect("graphics-hook64.dll", thumbprint)
            rejected("other publisher with a matching thumbprint", "signer mismatch")

        reset()
        (payload / "extra.dll").write_bytes(b"MZ")
        rejected("additional program", "Unexpected file")
        reset()
        layer = payload / next(iter(obs["hookPayloadLayers"]))
        layer.write_text(layer.read_text(encoding="utf-8").replace("graphics-hook", "other-hook"), encoding="utf-8")
        rejected("Vulkan layer that loads another file", "hash mismatch")
        reset()
        (payload / "manifest.json").unlink()
        rejected("missing manifest", "manifest not found")
        layer_source = gate.ROOT / obs["hookPayloadStaged"]["layerSource"]

        def reset_staged():
            reset()
            for layer_file in layer_source.glob("*.json"):
                shutil.copyfile(layer_file, payload / layer_file.name)
            for name in obs["hookPayloadStaged"]["programs"]:
                (payload / name).write_bytes(b"MZ")

        reset_staged()
        gate.verify(payload, pins, staged=True)
        print("  accepted: clean staged folder")
        rejected("staged folder checked as the vendor folder", "Unexpected file")
        layer = payload / "shard-vulkan64.json"
        layer.write_text(layer.read_text(encoding="utf-8").replace("graphics-hook", "other-hook"), encoding="utf-8")
        rejected("staged Vulkan layer that loads another file", "hash mismatch", staged=True)
        reset_staged()
        (payload / "get-graphics-offsets32.exe").unlink()
        rejected("staged folder without the 32-bit helper", "helper missing", staged=True)
        reset_staged()
        (payload / "helper.exe").write_bytes(b"MZ")
        rejected("staged folder with another program", "Unexpected file", staged=True)
        reset_staged()
        (payload / "graphics-hook32.dll").write_bytes(flip((source / "graphics-hook32.dll").read_bytes(), 0x400))
        rejected("staged folder with a changed official file", "hash mismatch", staged=True)
    print(f"PASS payload gate accepts the clean copy and rejects {cases} kinds of tampering")


def security_entry(data):
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    return pe + 24 + (112 if struct.unpack_from("<H", data, pe + 24)[0] == 0x20B else 96) + 32


def foreign_signed_files():
    """A validly signed Windows program of somebody else, where there is one."""
    candidate = pathlib.Path("C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe")
    return [candidate] if candidate.is_file() else []


if __name__ == "__main__":
    main()
