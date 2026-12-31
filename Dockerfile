FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
    cmake g++ make libsqlite3-dev libmariadb-dev libssl-dev && rm -rf /var/lib/apt/lists/*
WORKDIR /core
COPY CMakeLists.txt ./
COPY src src
COPY sql sql
COPY configs/worldserver.conf configs/
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEVERWARD_MYSQL=ON -DBUILD_TESTING=OFF \
    && cmake --build build -j 4 && cmake --install build --prefix /stage

# Only the optional local checks target uses the ignored developer files.
FROM build AS tests
RUN apt-get update && apt-get install -y --no-install-recommends python3 && rm -rf /var/lib/apt/lists/*
COPY tests tests
COPY tools/client_lore.py tools/
RUN cmake -S . -B build -DBUILD_TESTING=ON -DEVERWARD_MYSQL_TESTS=ON \
    && cmake --build build -j 4
CMD ["ctest", "--test-dir", "build", "--output-on-failure"]

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends libsqlite3-0 libmariadb3 libstdc++6 libssl3t64 \
    && rm -rf /var/lib/apt/lists/* && mkdir -p /core/var && chown 10001:10001 /core/var
WORKDIR /core
COPY --from=build /stage/ /core/
USER 10001:10001
ENTRYPOINT ["/core/bin/worldserver"]
CMD ["--run"]
