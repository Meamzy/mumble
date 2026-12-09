# Mumble Screen Share 0.9.9

| Download | Use | SHA-256 |
| --- | --- | --- |
| [Windows x64 client ZIP](Mumble-Screen-Share-Client-0.9.9-windows-x64.zip) | Share or watch with the integrated Mumble client | [Checksum](Mumble-Screen-Share-Client-0.9.9-windows-x64.zip.sha256) |
| [Docker server kit for Linux amd64](Mumble-Screen-Share-Server-0.9.9-docker-amd64.zip) | Run Mumble and the relay using Docker Compose | [Checksum](Mumble-Screen-Share-Server-0.9.9-docker-amd64.zip.sha256) |

[Client setup](../screen-share/release/CLIENT.md) and [Docker server setup](../screen-share/docker/README.md).

The Docker image passed an authenticated TLS login and advertised the configured relay UDP port in a WebRTC answer. Two-client audio and video playback remains to be verified.
