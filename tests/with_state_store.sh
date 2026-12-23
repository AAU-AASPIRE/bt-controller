#!/bin/sh
# Run the controller's tests with a real state store: an Oxigraph (the state-store repository's image) on a network
# of its own, and the test stage's build beside it with STATE_STORE_URL set. Run from the repository's root.
set -eu
name=bt-controller-test-$$
docker network create "$name" >/dev/null
trap 'docker rm -f "$name-store" >/dev/null 2>&1; docker network rm "$name" >/dev/null 2>&1' EXIT
docker run -d --rm --name "$name-store" --network "$name" ghcr.io/oxigraph/oxigraph:0.5.13 \
    serve --location /data --bind 0.0.0.0:7878 >/dev/null
docker build -q --target test -t "$name" -f dockerfile . >/dev/null
# ctest counts a skipped test as passed: the tests that need the store (Oxigraph.*) run once more on their own,
# and a skip fails the run.
docker run --rm --network "$name" -e STATE_STORE_URL="http://$name-store:7878" "$name" sh -c '
    cd /src/bt-controller/build-tests && ctest --output-on-failure || exit 1
    for t in test_*; do
        [ -x "$t" ] || continue
        out=$(./$t --gtest_filter="Oxigraph.*") || { echo "$out"; exit 1; }
        if echo "$out" | grep -q SKIPPED; then echo "$t: skipped a store test"; exit 1; fi
        if echo "$out" | grep -q "PASSED  \] [1-9]"; then echo "$t: $(echo "$out" | grep "PASSED")"; fi
    done'
docker rmi "$name" >/dev/null
