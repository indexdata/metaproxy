# Dockerfile for oss-scanner
FROM debian:bookworm
ENV DEBIAN_FRONTEND=noninteractive \
    CC=clang \
    CXX=clang++ \
    CFLAGS="-g -Wall -fno-omit-frame-pointer" \
    CXXFLAGS="-g -Wall -fno-omit-frame-pointer"
RUN apt-get update && apt-get install -y --no-install-recommends \
      ca-certificates build-essential clang git pkg-config \
      tcl bison libxslt1-dev libgnutls28-dev libreadline-dev \
      libwrap0-dev libicu-dev libstemmer-dev automake libtool \
      xsltproc docbook-xml docbook-xsl librsvg2-bin libxml2-utils trang \
      libboost-dev libboost-system-dev libboost-thread-dev \
      libboost-test-dev libboost-regex-dev \
    && rm -rf /var/lib/apt/lists/*

# Keep both dependencies' sources and builds for offline investigation.
RUN git clone --depth 1 --recurse-submodules https://github.com/indexdata/yaz.git /opt/yaz \
    && cd /opt/yaz && ./buildconf.sh \
    && ./configure --disable-shared --with-stemmer \
    && make -j4
RUN git clone --depth 1 --recurse-submodules https://github.com/indexdata/yazpp.git /opt/yazpp \
    && cd /opt/yazpp && ./buildconf.sh \
    && ./configure --with-yaz=/opt/yaz --disable-shared \
    && make -j4

COPY . /src
WORKDIR /src

RUN git submodule update --init --recursive \
    && ./buildconf.sh \
    && ./configure --with-yazpp=/opt/yazpp --disable-shared \
    && make -j4
RUN make check || echo "WARNING: make check reported failures"
