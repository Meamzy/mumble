FROM docker.io/library/debian@sha256:311f7a192fd9a92b165a86b32fa3aae9005b11849bfb1db2d4fd784559ee464f
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates libcap2 libprotobuf32 libqt5core5a \
        libqt5dbus5 libqt5network5 libqt5sql5-sqlite libqt5xml5 libssl3 \
    && rm -rf /var/lib/apt/lists/* \
    && install -d -o 10001 -g 10001 /data
COPY server/ /opt/mumble/
COPY entrypoint.sh /opt/mumble/entrypoint.sh
COPY mumble-server.ini /etc/mumble/mumble-server.ini
RUN cd /opt/mumble \
    && sha256sum -c SHA256SUMS \
    && chmod 755 mumble-server entrypoint.sh
USER 10001:10001
WORKDIR /data
EXPOSE 64739/tcp 64739/udp 64740/udp
ENTRYPOINT ["/opt/mumble/entrypoint.sh"]
