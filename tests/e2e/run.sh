#!/bin/sh
# The controller's image end to end: Oxigraph as the state store, a fake AAS repository with a process AAS and a
# module that queues (tests/e2e/fake_aas.py), and a driver that starts a batch of 4 units with 2 instances and checks
# what the controller, the store and the module say (drive.py); then a recovery on a line of the lab's models
# (fake_line.py, recover.py). Run from the repository's root.
set -eu
name=bt-e2e-$$
here=$(cd "$(dirname "$0")" && pwd)
docker network create "$name" >/dev/null
cleanup() {
    status=$?
    if [ "$status" -ne 0 ]; then echo "--- controller log"; docker logs "$name-controller" 2>&1 | tail -40; fi
    docker rm -f "$name-controller" "$name-store" "$name-aas" "$name-line" >/dev/null 2>&1 || true
    docker network rm "$name" >/dev/null 2>&1 || true
    exit "$status"
}
trap cleanup EXIT
docker build -q -t bt-controller:e2e -f dockerfile . >/dev/null
docker run -d --name "$name-store" --network "$name" ghcr.io/oxigraph/oxigraph:0.5.13 \
    serve --location /data --bind 0.0.0.0:7878 >/dev/null
docker run -d --name "$name-aas" --network "$name" -v "$here:/e2e:ro" python:3.12-alpine \
    python /e2e/fake_aas.py >/dev/null
controller() {
    docker run -d --name "$name-controller" --network "$name" \
        -e AAS_SERVER="$name-aas" -e AAS_PORT=8081 -e AAS_REGISTRY="$name-aas" -e AAS_REGISTRY_PORT=8081 \
        -e STATE_STORE_URL="http://$name-store:7878" -e BT_METRICS_DIR=/tmp/metrics bt-controller:e2e >/dev/null
}
drive() {
    docker run --rm --network "$name" -v "$here:/e2e:ro" python:3.12-alpine \
        python /e2e/drive.py "$1" "http://$name-controller:8090" "http://$name-aas:8081" "http://$name-store:7878"
}
controller
drive batch
echo "--- run metrics"
docker exec "$name-controller" sh -c 'cat /tmp/metrics/*/bt_controller.json' | head -c 600; echo
echo "--- a call without an answer: its unit waits until a person confirms it"
drive unanswered
echo "--- a crash: the controller killed with units under way, a fresh one started"
drive start
docker kill "$name-controller" >/dev/null
docker rm "$name-controller" >/dev/null
controller
drive in-question
docker rm -f "$name-controller" >/dev/null
echo "--- an abort with units under way: each is a deviation"
controller
drive aborted
docker rm -f "$name-controller" "$name-aas" >/dev/null
echo "--- a recovery: what the failed task of an aborted order still holds is let go first"
docker run -d --name "$name-line" --network "$name" --network-alias "$name-aas" -v "$here/..:/tests:ro" python:3.12-alpine \
    python /tests/e2e/fake_line.py "http://$name-store:7878" /tests/fixtures/recovery_envs.json >/dev/null
controller
docker run --rm --network "$name" -v "$here:/e2e:ro" python:3.12-alpine \
    python /e2e/recover.py "http://$name-controller:8090" "http://$name-aas:8081" "http://$name-store:7878"
