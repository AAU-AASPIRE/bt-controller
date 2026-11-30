FROM ubuntu:jammy AS third_party_builder

ENV DEBIAN_FRONTEND=noninteractive
ENV CMAKE_INSTALL_PREFIX=/opt/third_party_install

RUN apt-get update && apt-get install -y \
    build-essential \
    cmake \
    make \
    git \
    pkg-config \
    libssl-dev \
    libzmq3-dev \
    libsqlite3-dev \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /opt/build_tp

COPY ./third_party ./third_party

# Paho.mqtt.cpp
RUN mkdir paho_build && cd paho_build && \
    cmake ../third_party/paho.mqtt.cpp \
          -DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX} \
          -DCMAKE_BUILD_TYPE=Release \
          -DPAHO_WITH_MQTT_C=ON \
          -DPAHO_BUILD_STATIC=OFF \
          -DPAHO_BUILD_SHARED=ON \
          -DPAHO_WITH_SSL=ON \
          -DPAHO_BUILD_SAMPLES=OFF \
          -DPAHO_BUILD_EXAMPLES=OFF && \
    make -j$(nproc) && \
    make install && \
    cd .. && rm -rf paho_build

# BehaviorTree.CPP
RUN mkdir btcpp_build && cd btcpp_build && \
    cmake ../third_party/BehaviorTree.CPP \
          -DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX} \
          -DCMAKE_BUILD_TYPE=Debug \
          -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
          -DBTCPP_SHARED_LIBS=ON \
          -DBTCPP_BUILD_TOOLS=ON \
          -DBTCPP_EXAMPLES=OFF \
          -DBUILD_TESTING=OFF \
          -DBTCPP_GROOT_INTERFACE=ON \
          -DBTCPP_SQLITE_LOGGING=ON \
          -DENABLE_DEBUG=ON && \
    make -j$(nproc) && \
    make install && \
    cd .. && rm -rf btcpp_build

RUN mkdir json_build && cd json_build && \
    cmake ../third_party/json \
          -DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX} \
          -DCMAKE_BUILD_TYPE=Release \
          -DJSON_BuildTests=OFF && \
    make install && \
    cd .. && rm -rf json_build

RUN mkdir magic_enum_build && cd magic_enum_build && \
    cmake ../third_party/magic_enum \
          -DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX} \
          -DCMAKE_BUILD_TYPE=Release \
          -DMAGIC_ENUM_OPT_BUILD_EXAMPLES=OFF \
          -DMAGIC_ENUM_OPT_BUILD_TESTS=OFF && \
    make install && \
    cd .. && rm -rf magic_enum_build

RUN mkdir json_validator_build && cd json_validator_build && \
    cmake ../third_party/json-schema-validator \
          -DCMAKE_INSTALL_PREFIX=${CMAKE_INSTALL_PREFIX} \
          -DCMAKE_BUILD_TYPE=Release \
          -DJSON_VALIDATOR_BUILD_EXAMPLES=OFF \
          -DJSON_VALIDATOR_BUILD_TESTS=OFF && \
    make -j$(nproc) && \
    make install && \
    cd .. && rm -rf json_validator_build

FROM ubuntu:jammy AS app_builder

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y \
    build-essential \
    cmake \
    make \
    pkg-config \
    libyaml-cpp-dev \
    libfmt-dev \
    uuid-dev \
    libgtest-dev \
    libssl-dev \
    libzmq5 \
    libcurl4 \
    libcurl4-openssl-dev \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*
COPY --from=third_party_builder /opt/third_party_install /usr/local

RUN ldconfig

WORKDIR /src/bt-controller

COPY ./CMakeLists.txt ./CMakeLists.txt
COPY ./src ./src/
COPY ./include ./include/
# Header-only, included from the source tree (CMakeLists: third_party/cpp-httplib)
COPY ./third_party/cpp-httplib ./third_party/cpp-httplib/

RUN mkdir -p build
# The WORKDIR for cmake and make should be the build directory
WORKDIR /src/bt-controller/build

RUN --mount=type=cache,target=/src/bt-controller/build \
    cmake ..

# Create a directory where artifacts will be copied to become part of the layer
RUN mkdir -p /opt/app_artifacts

RUN --mount=type=cache,target=/src/bt-controller/build \
    sh -c "make VERBOSE=1 -j$(nproc) && cp /src/bt-controller/build/bt_controller /opt/app_artifacts/"

# The check: builds the controller with its tests and runs them (docker build --target test .)
FROM app_builder AS test

WORKDIR /src/bt-controller
COPY ./tests ./tests/
RUN cmake -S . -B build-tests -DBT_CONTROLLER_BUILD_TESTS=ON && \
    cmake --build build-tests -j$(nproc) && \
    ctest --test-dir build-tests --output-on-failure

FROM ubuntu:jammy

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y \
    libssl3 \
    libuuid1 \
    libyaml-cpp0.7 \
    libcurl4 \
    libfmt8 \
    libzmq5 \
    libsqlite3-0 \
    && apt-get clean \
    && rm -rf /var/lib/apt/lists/*

COPY --from=third_party_builder /opt/third_party_install/lib/libpaho-mqtt*.so* /usr/local/lib/
COPY --from=third_party_builder /opt/third_party_install/lib/libbehaviortree_cpp.so* /usr/local/lib/
COPY --from=third_party_builder /opt/third_party_install/lib/libjson-schema-validator.so* /usr/local/lib/
RUN ldconfig

# Copy the artifact from the location where it was placed in the layer; config/ beside build/, as in the repository
COPY --from=app_builder /opt/app_artifacts/bt_controller /app/build/bt_controller
COPY ./config /app/config

WORKDIR /app/build
# Command to run the application
CMD ["./bt_controller"]