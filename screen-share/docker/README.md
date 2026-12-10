# Mumble Screen Share 0.9.13 Docker server

Verify the ZIP against its accompanying SHA-256 file and extract it into a new directory. Docker Engine and Docker Compose are required. The Dockerfile checks the server files during the build.

## New server

1. Copy `.env.example` to `.env` and set `ADVERTISE_IPV4` to an address players can reach. Use the public IPv4 when players connect across the Internet.
2. Set `VOICE_PORT` and `SCREEN_SHARE_PORT` to two free host ports in `.env`. Keep `port=64739` in `mumble-server.ini`. Set `serverpassword` there to restrict logins. Compose mounts the INI read-only at `/etc/mumble/mumble-server.ini`. Keep it readable by container UID 10001.
3. Run `docker compose up -d --build` and connect the client to the server address and `VOICE_PORT`.

The default voice port is 64739 over TCP and UDP. The default screen-share port is 64740 over UDP. Keep the external and internal screen-share port equal when forwarding through a router because the relay advertises this port. Set `BIND_IPV4` to restrict the host interfaces on which Docker publishes ports.

Set `MUMBLE_SCREEN_SHARE_MAX_EGRESS_KBPS` in `.env` to cap outgoing relay traffic. The range is 1000 to 320000 kilobits per second and the default is 80000. Each virtual server can carry four broadcasts on the media port. Each viewer uses an additional copy of the outgoing media. Mumble voice and signaling use separate budgets.

Have Internet participants verify the server's TLS certificate. The server operator can access relayed media.

## Upgrade and rollback

1. Back up the database and keep the previous kit files and image for rollback. The `mumble-data` volume holds the database under `/data`.
2. From the existing Compose project, update the kit's `server/`, `Dockerfile`, `.dockerignore` and `entrypoint.sh` from the extracted download. Carry the new image tag and read-only INI mount into the existing Compose configuration. Keep the project name, `.env`, `mumble-server.ini` and any Compose overrides.
3. Run `docker compose up -d --build --no-deps mumble` with the project's usual options. Verify that the existing channels and accounts are present and that a screen share plays back.

To roll back, restore the prior kit files, image tag and settings. Recreate Mumble from the retained image with `docker compose up -d --no-deps --no-build mumble` in the same project.
