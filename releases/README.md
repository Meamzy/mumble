# Mumble Screen Share 0.9.10

| Download | Use | SHA-256 |
| --- | --- | --- |
| [Windows x64 client ZIP](Mumble-Screen-Share-Client-0.9.10-windows-x64.zip) | Share or watch with the integrated Mumble client | [Checksum](Mumble-Screen-Share-Client-0.9.10-windows-x64.zip.sha256) |
| [Docker server kit for Linux amd64](Mumble-Screen-Share-Server-0.9.10-docker-amd64.zip) | Run Mumble and the relay using Docker Compose | [Checksum](Mumble-Screen-Share-Server-0.9.10-docker-amd64.zip.sha256) |

[Client setup](../screen-share/release/CLIENT.md) and [Docker server setup](../screen-share/docker/README.md).

## Changes

- Sharing and watching keep the error visible when the relay connection fails.
- A sustained capture-size mismatch shows the last frame blurred until a verified frame arrives.
- Docker Compose passes the configured relay egress cap to the server.
- Windows validation accepts separate client and server packages.

## Validation

The 0.9.10 Docker image passed a certificate-verified TLS startup test and a Compose egress-cap check. Its Debian relay binary matches the one used in the two-client VM test. In that run, two Windows clients decoded generated 1920?1080 video at about 29?30 fps and a test tone in both directions. The Windows source picker timed out during automation. Real window capture and app-audio capture remain unverified.

These preview packages include SHA-256 checksums.
