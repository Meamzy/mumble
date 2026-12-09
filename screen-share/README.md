# Mumble Screen Share

Screen sharing is built into the Windows client. The matching Mumble server relays screen video and audio. Stock Mumble clients can still join for voice and chat.

- [Client and server downloads](../releases/README.md)
- [Client setup](release/CLIENT.md) and [server configuration](release/SERVER.md)
- [Build instructions](BUILD.md)
- [Deploy the Docker server](docker/README.md)
- [Relay limits and release checks](PRODUCTION.md)

The client integration is in `src/mumble` at the repository root, and the relay is in `src/murmur`. This directory holds the embedded client UI, tests, build scripts and packaging.
