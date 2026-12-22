# Notice

## Origin

This repository is a modified version of **TailRemote**
(<https://github.com/LewisOrton/tailremote>) by Lewis Orton and the
TailRemote contributors, based on upstream v2.4.0 (commit `f35f252`), with
the improvements from **CokacRemote** (<https://github.com/kstost/cokactail>)
ported to the Windows host and web viewer. Everything is released under the
GNU Affero General Public License, version 3 (AGPL-3.0); see
[LICENSE](LICENSE). The complete upstream commit history, with its
authorship, is preserved in this repository's version control history.

    TailRemote      Copyright (C) Lewis Orton and TailRemote Contributors
    CokacRemote     Copyright (C) 2026 CokacRemote Contributors (modifications)

This is not the official TailRemote, and is not affiliated with or endorsed
by its author or by the CokacRemote contributors.

## Modifications (from CokacRemote)

- A remote password is required before any remote screen, input, clipboard
  or file access. Until one is set, remote access is refused. Verifiers are
  stored as Argon2id; sessions are bound to the caller's tailnet address,
  expire when idle, and are revoked on logout or password change.
- An access log (`%LOCALAPPDATA%\TailRemote\access.log`, read it with
  `tailremote log`): sign-ins that worked or failed, attempts blocked by
  the retry limit, sign-outs, password changes, and remote sessions
  starting and ending. Nothing is ever deleted; a full file is set aside
  under a timestamped name, and repeated failed attempts are counted, not
  listed.
- Direct Network (LAN / VPN) mode is disabled, because it would carry the
  password over plain HTTP.
- Automatic updates are disabled; the host contacts no update server.
- Locale packs are served by the host instead of a content delivery network.
- The media socket is tied to the Tailscale interface
  (`IP_UNICAST_IF`/`IPV6_UNICAST_IF` on Windows); a session is refused if
  that cannot be done.
- Requests to other tailnet devices are bounded (32 KB replies, short
  timeouts, no redirects), as in CokacRemote 1.3.1.

CokacRemote's macOS login-window remote access is macOS-only and is not
part of this port. The macOS and Linux hosts in this tree are upstream's
and do not carry the password step; only the Windows host and the web
viewer do.
