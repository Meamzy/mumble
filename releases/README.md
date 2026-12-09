# Mumble Screen Share downloads

| Component | Version | Download | SHA-256 |
| --- | --- | --- | --- |
| Windows x64 client | 0.9.11 | [ZIP](Mumble-Screen-Share-Client-0.9.11-windows-x64.zip) | [Checksum](Mumble-Screen-Share-Client-0.9.11-windows-x64.zip.sha256) |
| Linux amd64 Docker server | 0.9.10 | [ZIP](Mumble-Screen-Share-Server-0.9.10-docker-amd64.zip) | [Checksum](Mumble-Screen-Share-Server-0.9.10-docker-amd64.zip.sha256) |

[Client setup](../screen-share/release/CLIENT.md) and [Docker server setup](../screen-share/docker/README.md).

## Client 0.9.11

- **Application audio** is the default. The client shares verified window audio and drops system-audio fallback.
- **System audio** is available for a session and includes the desktop mix. **Off** shares video only.
- Attempting to start a second share while watching through the relay keeps playback open and explains the relay's one-share limit.

The 0.9.11 client works with the 0.9.10 relay. The capture audio fallback and portable package checks passed. Application-audio isolation remains unverified in a live Windows stream.

[0.9.10 release notes and server validation](https://github.com/Meamzy/mumble/blob/screen-share-v0.9.10/releases/README.md)
