#!/usr/bin/env bash
set -ex
. $(dirname ${BASH_SOURCE[0]})/_init
process_args "$@"

VERSION=0.9.15
URL="https://github.com/LibVNC/libvncserver/archive/refs/tags/LibVNCServer-$VERSION.tar.gz"
SHA256SUM=62352c7795e231dfce044beb96156065a05a05c974e5de9e023d688d8ff675d7

PROJECT_DIR="libvncserver-$VERSION"
FILENAME="$PROJECT_DIR.tar.gz"

cd "$SOURCES_DIR"

if [[ -d "$PROJECT_DIR" ]]
then
    echo "$PWD/$PROJECT_DIR" found
else
    get_file "$URL" "$FILENAME" "$SHA256SUM"
    tar xf "$FILENAME"
    mv "libvncserver-LibVNCServer-$VERSION" "$PROJECT_DIR"
fi

mkdir -p "$BUILD_DIR/$PROJECT_DIR"
cd "$BUILD_DIR/$PROJECT_DIR"

if [[ -d "$DIRNAME" ]]
then
    echo "'$PWD/$DIRNAME' already exists, not reconfigured"
    cd "$DIRNAME"
else
    mkdir "$DIRNAME"
    cd "$DIRNAME"

    conf=(
        -DCMAKE_INSTALL_PREFIX="$INSTALL_DIR/$DIRNAME"
        -DCMAKE_INSTALL_LIBDIR=lib
        -DCMAKE_BUILD_TYPE=Release
        # libvncserver requests compatibility with CMake < 3.5, which has been
        # removed from CMake 4
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5
        # Always build libvncserver statically
        -DBUILD_SHARED_LIBS=OFF
        # scrcpy only calls libvncserver from a single thread
        -DWITH_THREADS=OFF
        -DWITH_JPEG=OFF
        -DWITH_PNG=OFF
        -DWITH_LZO=OFF
        -DWITH_GNUTLS=OFF
        -DWITH_OPENSSL=OFF
        -DWITH_GCRYPT=OFF
        -DWITH_SASL=OFF
        -DWITH_WEBSOCKETS=OFF
        -DWITH_TIGHTVNC_FILETRANSFER=OFF
        -DWITH_SDL=OFF
        -DWITH_GTK=OFF
        -DWITH_LIBSSHTUNNEL=OFF
        -DWITH_SYSTEMD=OFF
        -DWITH_FFMPEG=OFF
        -DWITH_XCB=OFF
        -DWITH_QT=OFF
        -DWITH_EXAMPLES=OFF
        -DWITH_TESTS=OFF
    )

    if [[ "$BUILD_TYPE" == cross ]]
    then
        conf+=(
            -DCMAKE_SYSTEM_NAME=Windows
            -DCMAKE_C_COMPILER="$HOST_TRIPLET-gcc"
            -DCMAKE_RC_COMPILER="$HOST_TRIPLET-windres"
            -DCMAKE_FIND_ROOT_PATH="/usr/$HOST_TRIPLET"
            # Reference zlib by name, so that it is written as "-lz" in the .pc file
            -DZLIB_LIBRARY=z
            -DZLIB_INCLUDE_DIR="/usr/$HOST_TRIPLET/include"
            -DCMAKE_FIND_ROOT_PATH_MODE_PROGRAM=NEVER
            -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY
            -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY
        )
    fi

    cmake "$SOURCES_DIR/$PROJECT_DIR" "${conf[@]}"
fi

cmake --build . -j"$NPROC"
cmake --install .
