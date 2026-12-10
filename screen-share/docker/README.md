# Mumble Screen Share 0.9.12 Docker server

Extract this ZIP into one folder. It contains the server binary and everything needed to build the Linux amd64 runtime image. The Dockerfile verifies the build files before starting the server. Docker Engine and Docker Compose are required.

1. Copy .env.example to .env and set ADVERTISE_IPV4 to the server's IPv4 address that players can reach. Use the public IPv4 when players connect across the Internet.
2. Set VOICE_PORT and SCREEN_SHARE_PORT to two free host ports in .env. Keep port=64739 in mumble-server.ini. To restrict logins, set serverpassword in that file. Keep the file readable by container UID 10001.
3. Run docker compose up -d --build. Connect the Windows Mumble client to the server address and VOICE_PORT.

Allow VOICE_PORT over TCP and UDP and SCREEN_SHARE_PORT over UDP. If forwarding through a router, use the same external and internal screen-share port. Compose applies SCREEN_SHARE_PORT to both sides of the UDP mapping because the relay advertises this port in its WebRTC answer. You can set BIND_IPV4 to restrict where Docker publishes the ports.

Set MUMBLE_SCREEN_SHARE_MAX_EGRESS_KBPS in .env to cap outgoing relay traffic. The supported range is 1000 to 320000 kilobits per second, with a default of 80000. The same port carries up to four broadcasts per virtual server. Each viewer uses an additional copy of the outgoing media. Mumble voice and signaling use separate budgets.

The named volume mumble-data holds the database. docker compose down stops the stack and keeps that volume. For Internet use, have participants verify the server's TLS certificate. The server operator can access relayed media.
