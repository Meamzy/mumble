# Mumble Screen Share relay server

The server relays screen video and audio for the matching Mumble Screen Share client. Stock Mumble clients can still connect for voice and chat. The Windows x64 ZIP and Ubuntu 24.04 amd64 tarball include a server executable, a loopback configuration, and binary hashes. Verify your archive against its accompanying SHA-256 file before extracting it.

Windows uses the x64 Microsoft Visual C++ Redistributable. [Visual C++ runtime](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170)

On Ubuntu, run `sha256sum -c` with the accompanying `.sha256` file. Install the system dependencies listed in `shared-libraries.txt` and the `libqt5sql5-sqlite` driver before starting the server.

## Start on loopback

For Windows, open Command Prompt in the extracted folder and run:

```bat
set "MUMBLE_SCREEN_SHARE_PORT=64740"
mumble-server.exe -fg -ini screen-share-local.ini
```

On Linux, open the extracted package in a writable test directory and run:

```bash
MUMBLE_SCREEN_SHARE_PORT=64740 ./mumble-server -fg -ini screen-share-local.ini
```

Connect the screen-share client to `127.0.0.1:64739`. The sample binds voice and relay to loopback. Setting `MUMBLE_SCREEN_SHARE_PORT` enables the relay.

## Connect from other machines

Use a server certificate participants can verify. Set `host` in the INI and `MUMBLE_SCREEN_SHARE_BIND_ADDRESS` to the server interface. If clients reach the server through NAT, set `MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS` to its reachable IPv4 address. Allow TCP and UDP on the Mumble port, 64739 by default. Allow UDP on the separate relay port, 64740 in the example, and forward it if needed.

The relay requires a TLS 1.2 or newer Mumble connection. It checks channel membership and Enter permission for all participants, plus Speak permission and server-side mute or suppression for publishers. Media is encrypted between each client and the server. Select a server operator your participants trust.
