#!/usr/bin/env python3
"""Posts a release announcement to Telegram and Discord.

Secrets come from environment variables or from tools/announce.json (gitignored):
  TELEGRAM_BOT_TOKEN, TELEGRAM_CHAT_ID, DISCORD_WEBHOOK_URL

Usage: python tools/announce.py [3.1.6] [--dry-run] [--only telegram|discord]
Without a version, HR_APP_VERSION from src/ui/version.h is used.
"""
import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RELEASE_URL = "github.com/homaaio/HomRec/releases/tag/v{}"


def app_version():
    text = (ROOT / "src" / "ui" / "version.h").read_text(encoding="utf-8", errors="replace")
    match = re.search(r'#define\s+HR_APP_VERSION\s+"([^"]+)"', text)
    if not match:
        sys.exit("HR_APP_VERSION not found in src/ui/version.h")
    return match.group(1)


def setting(name):
    value = os.environ.get(name)
    if not value:
        path = ROOT / "tools" / "announce.json"
        if path.exists():
            value = json.loads(path.read_text(encoding="utf-8-sig")).get(name)
    if not value:
        sys.exit(f"{name} is not set")
    return str(value)


def post(url, payload):
    request = urllib.request.Request(
        url,
        data=json.dumps(payload).encode("utf-8"),
        # Discord rejects the default Python-urllib User-Agent.
        headers={"Content-Type": "application/json", "User-Agent": "HomRec-announce/1.0"},
    )
    with urllib.request.urlopen(request, timeout=30) as response:
        response.read()


def main():
    parser = argparse.ArgumentParser(description="Announce a HomRec release.")
    parser.add_argument("version", nargs="?", help="for example 3.1.6 or v3.1.6")
    parser.add_argument("--dry-run", action="store_true", help="print the messages, send nothing")
    parser.add_argument("--only", choices=("telegram", "discord"))
    args = parser.parse_args()

    version = (args.version or app_version()).removeprefix("v")
    telegram_text = f"v{version}\n\n{RELEASE_URL.format(version)}"
    messages = {"telegram": telegram_text, "discord": f"https://{RELEASE_URL.format(version)}\n\nv{version}\n\n@here"}
    targets = [args.only] if args.only else list(messages)

    if args.dry_run:
        for target in targets:
            print(f"--- {target} ---\n{messages[target]}")
        return 0

    # Read every secret before sending, so a missing one does not leave a half-done post.
    requests = {}
    for target in targets:
        if target == "telegram":
            url = f"https://api.telegram.org/bot{setting('TELEGRAM_BOT_TOKEN')}/sendMessage"
            payload = {"chat_id": setting("TELEGRAM_CHAT_ID"), "text": messages[target]}
        else:
            url = setting("DISCORD_WEBHOOK_URL")
            payload = {"content": messages[target], "allowed_mentions": {"parse": ["everyone"]}}
        requests[target] = (url, payload)

    failed = 0
    for target, (url, payload) in requests.items():
        try:
            post(url, payload)
            print(f"{target}: sent")
        except urllib.error.HTTPError as error:
            failed = 1
            print(f"{target}: HTTP {error.code} {error.read().decode(errors='replace')}", file=sys.stderr)
        except (urllib.error.URLError, OSError, ValueError) as error:
            failed = 1
            # The exception text of ValueError can contain the URL with the token.
            reason = "invalid URL" if isinstance(error, ValueError) else getattr(error, "reason", error)
            print(f"{target}: {reason}", file=sys.stderr)
    return failed


if __name__ == "__main__":
    sys.exit(main())