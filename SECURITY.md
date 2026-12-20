# Security Policy

## Security Model

CokacRemote is designed around peer-to-peer, end-to-end encrypted remote access:

- **Tailscale mode (default)**: All signaling and media run directly over your private Tailscale WireGuard tailnet via Tailscale Serve HTTPS (`7443`) and WebRTC DTLS/SRTP, with no third-party relay servers and no CokacRemote account.
- **Nothing listens on any other network**: the web and control service listens on the loopback address only and is reached through Tailscale Serve, whose requests are checked to come from the Tailscale process. The media socket of each session is tied to the Tailscale network interface (`IP_BOUND_IF`), so macOS does not deliver to it anything that arrives on Wi-Fi, Ethernet or another VPN, and packets whose source is not a Tailscale address are dropped as well. If the socket cannot be tied to that interface, the session is refused rather than opened on all interfaces. Requests arriving through Tailscale Funnel are refused.
- **Remote password**: Every remote connection must enter a host password before it can view the screen, send input, use the clipboard, or transfer files. Set it on the host from the footer of the CokacRemote hub window, from the menu bar, or with `cokacremote password`; until one is set, remote access is refused.
  - The host stores only an Argon2id verifier (64 MiB, 3 passes), never the password, in `settings.json`. Passwords are 8 to 1024 bytes.
  - A successful login issues a random 256-bit session token that lives only in the page's memory, is bound to the caller's tailnet address, expires after 2 minutes without contact or 12 hours in total, and is revoked on logout. Reloading the page or opening another tab asks for the password again.
  - Changing the password closes every remote session. Five wrong passwords from one address start an increasing wait (up to 64 seconds); 25 across all addresses apply the wait to everyone.
  - Without a password, tailnet peers can still read `GET /api/device` (device name, type, LAN interface addresses used for Wake-on-LAN) use `/api/control-state` (which only reports or ends the caller's own sessions), and `POST /api/wake` (which makes this host send a Wake-on-LAN packet on its own LAN). Other CokacRemote hosts need these for peer discovery, reverse control, and relayed wake. The static web UI files are also served without a password.
  - **Direct Mode is disabled**, because it would carry the password over plain HTTP. The description below applies to upstream TailRemote builds only.
- **Direct Mode (LAN / VPN)**: Serves the web UI, authentication, and signaling over plain HTTP (no built-in TLS) using a host-generated access token, per-IP rate limiting, and `HttpOnly`/`SameSite` session cookies, with WebRTC DTLS/SRTP for media and data. Because HTTP authentication and WebRTC signaling are unencrypted, an active or passive attacker on an untrusted LAN can intercept the access token or session cookie, or perform a man-in-the-middle attack on signaling SDP (including DTLS fingerprints). Use Direct Mode only on a trusted private LAN or inside an encrypted VPN/mesh tunnel, and never expose the Direct Mode port to the public internet or untrusted networks.
- **Privileged input (Remote Unlock)**: Uses a minimal local-only `SMAppService` LaunchDaemon that accepts input only from the authenticated local host process for the active console user.

## Remote Access at the Login Window (macOS)

Off by default. Turned on from the menu bar icon (Allow Remote Access at the Login Window) or with `cokacremote login-window on`, it lets a device that knows the remote password reach the Mac's login window after a restart or a logout, before anyone has logged in.

- **What runs**: a launchd job (`/Library/LaunchAgents/com.cokacdir.cokacremote.prelogin.plist`, limited to the login window's session) starts a second copy of the host, `CokacRemote --prelogin`, as root whenever the login window is shown. It does not run the app from where you installed it, because that place can be written without root: the daemon copies the app into `/Library/Application Support/CokacRemote/PreLogin.noindex/`, a folder only root can enter, checks that the copy is complete and carries this app's signature, and runs that copy. A replaced or modified app is refused, and the copy is refreshed when the daemon starts after an update. It listens on the same loopback port behind the same Tailscale Serve route, and quits as soon as a user logs in, when that user's own host takes over.
- **What it offers**: the screen, keyboard and mouse, after the same password check with the same attempt limits. Sound, clipboard, file transfer, display changes, Wake-on-LAN, updates and every local setting are refused in this mode, because the process is root and acts for no user.
- **What it stores**: the remote password's Argon2id verifier (not the password), this Mac's HTTPS address and its tailnet addresses, in `/Library/Application Support/CokacRemote/prelogin.json`, readable by root only. The user's host keeps it current when the password or the address changes. The viewer is not looked up in Tailscale before login, so sessions there are logged with the caller's tailnet address but no device name.
- **Who can change it**: the job and the saved state are written only by the Remote Unlock daemon, which accepts requests from this signed app run by an administrator at the console. Turning the option on also takes an administrator's password, asked for by macOS's own dialog and checked by the daemon, so a program that merely runs in an administrator's account cannot turn it on unseen. Turning it off, and keeping the saved password and address current, need no password. Turning Remote Unlock off removes the job. To remove it by hand: `sudo rm -r /Library/LaunchAgents/com.cokacdir.cokacremote.prelogin.plist "/Library/Application Support/CokacRemote/prelogin.json" "/Library/Application Support/CokacRemote/PreLogin.noindex"`.
- **Log**: sign-ins and sessions at the login window go to `/Library/Logs/CokacRemote/prelogin-access.log`, which only root can read. `cokacremote log` fetches them through the daemon and shows them in time order with the rest, marked `at=login-window`, to an administrator while Remote Unlock is on. The same file records the option being turned on or off and by which user ID (`login-window-on`, `login-window-off`), every refused request (`login-window-refused`, for instance without an administrator's password), the saved password and address being updated, the root copy being refreshed after an update or failing its signature check (`login-window-failed`), and each start and stop of the login window host with whether it had the Screen Recording and Accessibility permissions. What that host prints, including the reason for a crash, goes to `prelogin-host.log` in the same folder (`sudo cat`).
- **Requirements**: FileVault off (otherwise nothing runs after a restart until the disk is unlocked at the Mac), and Tailscale running as a system daemon so that it is connected before login.
- **Limits and risks**: a network-reachable service runs as root before login, protected by the remote password and by Tailscale alone, so use a long password that is used nowhere else. The remote password only shows the login window; logging in still takes an account password. A program running in your account can change the remote password in your settings, as it could before, and the changed password then applies at the login window too. With FileVault off, the disk can be read by anyone who has the Mac. This mode has unit tests but has not yet been confirmed on a real Mac; whether macOS lets the root copy capture the login window with the Screen Recording permission given to the app is the part most in need of that check.

## Access Log (macOS)

The macOS host keeps a record of who reached it and when, so that sign-in attempts you did not make are visible. Read it with `cokacremote log [N]`, in Console.app under Log Reports, or directly at `~/Library/Logs/CokacRemote/access.log`.

- **Recorded**: the host starting; each sign-in that worked (`login-ok`) or failed (`login-failed`); attempts refused while too many wrong passwords are being counted (`login-blocked`) or because no password is set (`login-refused`); sign-outs; password changes; connections that passed the password check but could not be started (`session-failed`, with the reason); and each remote session starting and ending, with its length and, when it was closed because the sign-in ended, the reason. Each line has the local time and the other device's tailnet address, and for sessions its Tailscale name.
- **Never recorded**: passwords (right or wrong), session tokens, anything shown on the screen or typed, clipboard contents, and file names.
- **Storage**: a text file readable only by your user (`0600`, in a `0700` folder). Nothing in it is ever deleted: when the file reaches about 1 MB it is set aside in the same folder under a name that carries the time (`access.log.20261220-213005-123`) and a new one is started. The files set aside stay until you remove them yourself, and `cokacremote log` reads back through them. Nothing is sent anywhere.
- **Repeated attempts are counted, not listed**: a sign-in attempt that fails or is refused can be made without limit by any device on the tailnet, so only the first from an address is written at once; while they continue, one line a minute gives their number (`login-blocked peer=... repeated=412 within=60s`). The same holds for refused requests in the login window's log. Otherwise such attempts could make the log grow without limit. Sign-ins that worked, sign-outs and sessions are always written one by one.
- **Limits**: someone with access to your user account on the host can read, edit or delete the file, so it is evidence against remote intruders, not against a compromised host. Requests that never try to sign in, such as a peer listing this device, are not recorded.

## Platform Coverage

CokacRemote is a macOS host only, and everything above describes that host. The Windows and Linux hosts of upstream TailRemote are not part of this project; their sources were removed in 1.3.0.

## Releases, Updates & Privacy

- CokacRemote has no update feed: the host never contacts an update server. Builds are published as GitHub releases of `https://github.com/kstost/cokactail`, signed with a Developer ID certificate and notarized by Apple, with SHA-256 checksums in `SHA256SUMS.txt` and the git tag they were built from.
- CokacRemote collects zero telemetry, analytics, or user data. All video, audio, and input stays peer-to-peer on your own network.

## Reporting a Vulnerability

Please do not report security vulnerabilities through public issues. Use **[GitHub Private Vulnerability Reporting](https://github.com/kstost/cokactail/security/advisories/new)** on this repository, and include a clear description, the impact, and steps to reproduce. Do not attach memory dumps to public issues; they can contain clipboard contents or session data.

If the problem also exists in upstream TailRemote, please report it there as well: `https://github.com/LewisOrton/tailremote/security`.

## Security Acknowledgments (upstream TailRemote)

Thanks to the following community members for responsibly reporting security improvements:

- **v2.3.0**: @ATTILA-KRB, @BenjaminJornet, @gavinmcfall, @imateusdev, @Laertees, @Liam-G, @sancri430-dev, @stilwellj1983, @sudoBrandino
