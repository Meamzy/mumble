# Screen-share release checks

## Relay limits

- Publishing and watching require a TLS 1.2 or newer Mumble connection and permission to enter the channel. The publisher also needs permission to speak and must be free of server mute or suppression. The server rechecks active streams and viewers every second.
- Each virtual server accepts up to four live broadcasts and up to eight viewers per broadcast. Each publisher has a 10 Mbps and 2,500 packets per second ingress budget. The virtual server limits the aggregate to 40 Mbps and 10,000 packets per second.
- The process defaults to 80 Mbps of outgoing relay traffic across all virtual servers. Set `MUMBLE_SCREEN_SHARE_MAX_EGRESS_KBPS` from 1000 to 320000. Forwarding consumes one copy of the media budget per viewer. The process also limits packet rate and retransmissions. Measure the relay with voice and media active together.
- The client uses multiple streams only after the relay advertises support. Older clients can publish or select one stream at a time.
- WebRTC encrypts media on both legs of the relay. The Mumble server operator can access the media. Use a certificate participants can verify. The relay limits apply at the application layer after authentication.

## Validation before release

Build and package using the [build guide](BUILD.md). Keep the candidate artifacts separate from the published downloads until these checks pass.

1. Join the relay with a stock Mumble client and confirm voice and text compatibility. Join with two screen-share clients on isolated networks that can reach the server but cannot reach each other. Verify video and audio arrive in both directions.
2. Share a window and a fullscreen application. Verify 480p, 720p, 1080p and 1440p caps, 24/30/60 FPS settings, initial audio volume, fullscreen controls, and recovery after a capture interruption.
3. Check disconnect, channel move, permission removal and reconnection. Start four broadcasts and watch several while sharing. Stop a watched stream and the local broadcast separately, checking that the other playback continues. Check that the relay refuses a fifth broadcaster and a ninth viewer for one broadcast.
4. Repeat the media checks on the target Linux server build. The automated Linux startup check verifies TLS, Mumble authentication, the disabled relay response, and the enabled relay capability and UDP endpoint. Record media playback results separately.
5. Record the source commit, dependency revisions, binary hashes and independent review. Sign the release binaries and packages before wider distribution.
