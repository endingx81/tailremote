#!/usr/bin/env python3
"""Generate the fork update feed (upstream latest.json format).

The fork publishes Windows builds at ai-open.kr/programs; the in-app
updater reads https://ai-open.kr/programs/tailremote-latest.json.
Run this for every fork release and upload the result next to the
setup/zip downloads. See FORK.md.
"""
import argparse
import hashlib
import json
import pathlib
import sys

BASE_URL = "https://ai-open.kr/programs/downloads"


def sha256_file(path: pathlib.Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--version", required=True)
    ap.add_argument("--setup", required=True, help="TailRemote-<version>-windows-x64-setup.exe")
    ap.add_argument("--zip", required=True, help="TailRemote-<version>-windows-x64.zip")
    ap.add_argument("--notes", default="")
    ap.add_argument("--notes-ko", default="")
    ap.add_argument("--output", default="tailremote-latest.json")
    args = ap.parse_args()

    version = args.version.lstrip("vV")
    setup = pathlib.Path(args.setup)
    zip_path = pathlib.Path(args.zip)
    for p in (setup, zip_path):
        if not p.is_file():
            print(f"missing artifact: {p}", file=sys.stderr)
            return 1

    manifest = {
        "version": version,
        "notes": args.notes or f"TailRemote {version} (endingx81 fork)",
        "platforms": {
            "windows-x64": {
                "version": version,
                "urls": [f"{BASE_URL}/{zip_path.name}"],
                "sha256": sha256_file(zip_path),
            },
            "windows-x64-setup": {
                "version": version,
                "urls": [f"{BASE_URL}/{setup.name}"],
                "sha256": sha256_file(setup),
            },
        },
    }
    if args.notes_ko:
        manifest["notesI18n"] = {"ko": args.notes_ko}

    out = pathlib.Path(args.output)
    out.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    print(out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
