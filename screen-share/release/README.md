# Mumble Screen Share 0.9.6 for Windows x64

Extract the archive before running the programs. This is a locally built, unsigned fork of Mumble 1.5.939. The client uses the Microsoft Edge WebView2 Runtime. To use the Russian interface, choose Russian in Mumble’s interface settings and restart the client, or launch it with `--locale ru_RU`.

To run the loopback server, use these commands from the extracted folder.

```bat
set "MUMBLE_SCREEN_SHARE_PORT=64740"
mumble-server.exe -fg -ini screen-share-local.ini
```

The client uses TCP and UDP port 64739 for the Mumble connection. The loopback configuration uses UDP port 64740 for screen sharing. Join `127.0.0.1:64739` from the included client. **Share Screen** opens the Windows picker. After choosing a source, set the resolution and frame-rate caps in the share pane. Shared audio is requested by default, and the picker controls which audio is available. The viewer can right-click the sharer and choose **Watch Screen Share**.

Resolution choices are 480p, 720p, 1080p, and 1440p. Larger sources are downscaled to fit and smaller sources keep their size. The frame-rate cap is set independently to 24, 30, or 60 fps. Actual capture rates depend on the source, Windows capture runtime, and hardware.

## Test from separate PCs

Use the included patched server and a channel restricted to your test group. Both sharer and viewer use the included client. Use a server certificate your group can verify.

- Set `host` in the server configuration to the server's reachable interface address. Set `MUMBLE_SCREEN_SHARE_BIND_ADDRESS` to an IPv4 address assigned to the server.
- If the server is behind a router, set `MUMBLE_SCREEN_SHARE_ADVERTISE_ADDRESS` to its reachable IPv4 address. Allow or forward the same media UDP port on both sides. The media port is set by `MUMBLE_SCREEN_SHARE_PORT`.
- Allow the Mumble voice port separately. The sample uses TCP and UDP 64739 for Mumble and UDP 64740 for the relay.

The relay handles media for authenticated clients in the same channel and enforces the channel's Speak permission for publishers. Media transport is encrypted on each client-to-server leg. The server terminates that encryption and forwards the stream, so the server operator is part of the trust boundary.

`version.json` records the upstream revisions and SHA-256 hashes of the packaged binaries. Compare the ZIP with its accompanying SHA-256 file before running it. The corresponding source is on the `screen-share` branch at tag `screen-share-v0.9.6`.
