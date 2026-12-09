# Screen-share release checks

## Relay limits

- Publishing and watching require a TLS 1.2 or newer Mumble connection and permission to enter the channel. The publisher also needs permission to speak and must be free of server mute or suppression. The server rechecks active streams and viewers every second.
- The relay accepts up to eight viewers per stream. Authenticated media ingress per virtual server is limited to 10 Mbps and 2,500 packets per second. The process shares an egress limit of 80 Mbps and 20,000 packets per second across its virtual servers. Forwarding to eight viewers consumes eight copies of the media budget.
- Set `MUMBLE_SCREEN_SHARE_MAX_EGRESS_KBPS` to an integer from 1000 to 80000 to cap outgoing relay traffic on a smaller host. Repair packets are limited separately within the relay budget. Measure actual link and container capacity with simultaneous voice and media traffic.
- WebRTC encrypts media on both legs of the relay. The Mumble server operator can access the media. Use a certificate participants can verify. The relay limits apply at the application layer after authentication.

## Validation before release

Build and package using the [build guide](BUILD.md). Keep the candidate artifacts separate from the published downloads until these checks pass.

1. Join the relay with a stock Mumble client and confirm voice and text compatibility. Join with two screen-share clients on isolated networks that can reach the server but cannot reach each other. Verify video and audio arrive in both directions.
2. Share a window and a fullscreen application. Verify 480p, 720p, 1080p and 1440p caps, 24/30/60 FPS settings, initial audio volume, fullscreen controls, and recovery after a capture interruption.
3. Check disconnect, channel move, permission removal and reconnection. Run an eight-viewer session while measuring CPU, packet drops and uplink. Exercise refusal when the viewer limit is reached.
4. Repeat the media checks on the target Linux server build. The automated Linux startup check verifies TLS and Mumble authentication. Record media playback results separately.
5. Record the source commit, dependency revisions, binary hashes and independent review. Sign the release binaries and packages before wider distribution.
