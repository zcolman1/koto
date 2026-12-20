# Build environment for the r1player cross toolchain (crosstool-ng 1.26.0).
FROM debian:12

RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        autoconf automake bison bzip2 ca-certificates file flex g++ gawk gcc gettext git \
        help2man libncurses5-dev libtool libtool-bin make patch python3 python3-dev \
        rsync texinfo unzip wget xz-utils \
    && rm -rf /var/lib/apt/lists/*

RUN wget -q https://github.com/crosstool-ng/crosstool-ng/releases/download/crosstool-ng-1.26.0/crosstool-ng-1.26.0.tar.xz \
    && tar xf crosstool-ng-1.26.0.tar.xz \
    && cd crosstool-ng-1.26.0 && ./configure --prefix=/usr/local && make -j"$(nproc)" && make install \
    && cd / && rm -rf crosstool-ng-1.26.0*

ARG UID=1000
ARG GID=1000
RUN groupadd -g "$GID" builder && useradd -m -u "$UID" -g "$GID" builder && mkdir -p /work && chown builder:builder /work
USER builder
WORKDIR /work
