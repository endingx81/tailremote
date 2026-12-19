# Security Policy

## Security Model

CokacRemote is designed around peer-to-peer, end-to-end encrypted remote access:

- **Tailscale mode (default)**: All signaling and media run directly over your private Tailscale WireGuard tailnet via Tailscale Serve HTTPS (`7443`) and WebRTC DTLS/SRTP, with no third-party relay servers and no CokacRemote account.
- **Remote password**: Every remote connection must enter a host password before it can view the screen, send input, use the clipboard, or transfer files. Set it on the host from the footer of the CokacRemote hub window (on Linux the panel opens a terminal prompt), from the macOS menu bar, or with `cokacremote password`; until one is set, remote access is refused.
  - The host stores only an Argon2id verifier (64 MiB, 3 passes), never the password: `settings.json` on macOS and Windows, `password.phc` (mode `0600`) on Linux. Passwords are 8 to 1024 bytes.
  - A successful login issues a random 256-bit session token that lives only in the page's memory, is bound to the caller's tailnet address, expires after 2 minutes without contact or 12 hours in total, and is revoked on logout. Reloading the page or opening another tab asks for the password again.
  - Changing the password closes every remote session. Five wrong passwords from one address start an increasing wait (up to 64 seconds); 25 across all addresses apply the wait to everyone.
  - Without a password, tailnet peers can still read `GET /api/device` (device name, type, LAN interface addresses used for Wake-on-LAN) use `/api/control-state` (which only reports or ends the caller's own sessions), and `POST /api/wake` (which makes this host send a Wake-on-LAN packet on its own LAN). Other CokacRemote hosts need these for peer discovery, reverse control, and relayed wake. The static web UI files are also served without a password.
  - **Direct Mode is disabled** on all three hosts, because it would carry the password over plain HTTP. The description below applies to upstream TailRemote builds only.
- **Direct Mode (LAN / VPN)**: Serves the web UI, authentication, and signaling over plain HTTP (no built-in TLS) using a host-generated access token, per-IP rate limiting, and `HttpOnly`/`SameSite` session cookies, with WebRTC DTLS/SRTP for media and data. Because HTTP authentication and WebRTC signaling are unencrypted, an active or passive attacker on an untrusted LAN can intercept the access token or session cookie, or perform a man-in-the-middle attack on signaling SDP (including DTLS fingerprints). Use Direct Mode only on a trusted private LAN or inside an encrypted VPN/mesh tunnel, and never expose the Direct Mode port to the public internet or untrusted networks.
- **Privileged input (Remote Unlock)**: On macOS, uses a minimal local-only `SMAppService` LaunchDaemon that accepts input only from the authenticated local host process for the active console user. On Windows, runs via a `LocalSystem` Windows Service that launches the host in the active console session for Session 0, lock-screen capture, and SAS (`Ctrl+Alt+Del`) access, and requires a protected admin-only installation directory (such as the standard installer).

## Platform Coverage

The security model above, including the remote password, has been checked by the maintainer on macOS only. The same code is present in the Windows and Linux hosts, but it has not been verified there, so do not assume the password requirement is effective on those platforms until you have tested it.

## Releases, Updates & Privacy

- CokacRemote has no update feed: the hosts never contact an update server. macOS builds are published as GitHub releases of `https://github.com/kstost/cokactail`, signed with a Developer ID certificate and notarized by Apple, with SHA-256 checksums in `SHA256SUMS.txt` and the git tag they were built from. There are no Windows or Linux builds.
- CokacRemote collects zero telemetry, analytics, or user data. All video, audio, and input stays peer-to-peer on your own network.
- On Windows, the optional virtual display driver is downloaded from the driver project's GitHub release, with upstream TailRemote's download host as a hash-pinned fallback mirror.

## Reporting a Vulnerability

Please do not report security vulnerabilities through public issues. Use **[GitHub Private Vulnerability Reporting](https://github.com/kstost/cokactail/security/advisories/new)** on this repository, and include a clear description, the impact, and steps to reproduce. Do not attach memory dumps to public issues; they can contain clipboard contents or session data.

If the problem also exists in upstream TailRemote, please report it there as well: `https://github.com/LewisOrton/tailremote/security`.

## Security Acknowledgments (upstream TailRemote)

Thanks to the following community members for responsibly reporting security improvements:

- **v2.3.0**: @ATTILA-KRB, @BenjaminJornet, @gavinmcfall, @imateusdev, @Laertees, @Liam-G, @sancri430-dev, @stilwellj1983, @sudoBrandino
