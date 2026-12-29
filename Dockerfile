FROM debian:trixie-slim AS tests
RUN apt-get update && apt-get install -y --no-install-recommends \
    cmake g++ make libsqlite3-dev libmariadb-dev libssl-dev python3 && rm -rf /var/lib/apt/lists/*
WORKDIR /core
COPY CMakeLists.txt ./
COPY src src
COPY sql sql
COPY tests tests
COPY configs/worldserver.conf configs/
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEVERWARD_MYSQL=ON -DEVERWARD_MYSQL_TESTS=ON \
    && cmake --build build -j 4 && cmake --install build --prefix /stage
COPY tools/client_lore.py tools/
CMD ["ctest", "--test-dir", "build", "--output-on-failure"]

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends libsqlite3-0 libmariadb3 libstdc++6 libssl3t64 \
    && rm -rf /var/lib/apt/lists/* && mkdir -p /core/var && chown 10001:10001 /core/var
WORKDIR /core
COPY --from=tests /stage/ /core/
USER 10001:10001
ENTRYPOINT ["/core/bin/worldserver"]
CMD ["--run"]
