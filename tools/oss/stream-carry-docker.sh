#!/usr/bin/env bash
# restart-resume-v1 on a real Docker Engine: does a stream go on while the
# server under it is updated, its container restarted, and the server restarted
# from the admin console? (.github/workflows/server-tests.yml)
#
#   sudo bash tools/oss/stream-carry-docker.sh
#
# Needs root, Docker with the compose plugin, iproute2, and server/node_modules
# (npm ci in server/). It builds the server's image from this checkout with an
# empty download bundle, starts it with the public compose.yaml in a project of
# its own, and runs stream-carry-docker.mjs in a network namespace beside the
# machine. The update is done twice: once in the plain order (stop the
# container, copy the data volume while it is stopped, create the container
# anew from another image), and once by this checkout's own `multitap update`
# (deploy/docker/multitap), which does everything it can before the server
# stops. At the end that command is asked for a version that answers and ends
# again, and has to take it back. It removes everything it made.
set -euo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
[ "$(id -u)" = 0 ] || { echo "stream-carry: run it as root" >&2; exit 2; }
id=$$
project="multitap-carry-$id"
volume="multitap-carry-data-$id"
image="multitap-broker-carry-$id"
space="mtcarry$id"
inside=10.199.0.1 outside=10.199.0.2 port=38480 udp_port=38481
work=$(mktemp -d /tmp/multitap-carry.XXXXXX)
version=$(sed -n 's/^  "version": "\([0-9][0-9.]*\)",$/\1/p' "$repo/server/package.json" | head -n 1)
next=99.0.0 # what `multitap update` is asked for: the same files under a release of its own
fleeting=99.0.1 # a release that answers, and ends again three seconds after each start
base=$(sed -n 's/^FROM \(node:[^ ]*\) AS bundle$/\1/p' "$repo/server/Dockerfile")
compose() { docker compose -f "$repo/compose.yaml" -p "$project" --env-file "$work/carry.env" "$@"; }
cleanup() {
  status=$?
  [ -f "$work/carry.env" ] && { [ "$status" = 0 ] || compose logs --no-color --tail=60 broker 2>/dev/null | grep -v initial_setup_code || true; compose down -v --remove-orphans >/dev/null 2>&1 || true; }
  ip netns del "$space" 2>/dev/null || true
  ip link del "mtc$id" 2>/dev/null || true
  docker volume rm "$volume" >/dev/null 2>&1 || true
  docker image rm "$image:a" "$image:b" "$image:$version" "$image:$next" "$image:$fleeting" >/dev/null 2>&1 || true
  rm -rf "$work"
}
trap cleanup EXIT

# The image, twice: the second is another image with the same files.
mkdir "$work/ctx" "$work/node"
tar -C "$repo/server" -cf - --exclude=./node_modules --exclude=./release-bundle --exclude=./test . | tar -C "$work/ctx" -xf -
chmod 0777 "$work"
docker run --rm -u 0 -v "$work:/work" -v "$repo/server/src:/app/src:ro" "$base" node --input-type=module -e '
  import { mkdir, writeFile } from "node:fs/promises"; import { createDownloadBundle } from "/app/src/download-bundle.mjs";
  await mkdir("/work/none"); await writeFile("/work/none.json", "[]"); await createDownloadBundle("/work/none.json", "/work/none", "/work/ctx/release-bundle", { allowEmpty: true });'
for name in a b; do docker build -q --build-arg "MULTITAP_VERSION=$version" --build-arg MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true --label "multitap.carry=$name" -t "$image:$name" "$work/ctx" >/dev/null; done
docker tag "$image:b" "$image:$version" # as the command knows it: a release is its image's tag
sed -i "s/^  \"version\": \"$version\",\$/  \"version\": \"$next\",/" "$work/ctx/package.json"
docker build -q --build-arg "MULTITAP_VERSION=$next" --build-arg MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true -t "$image:$next" "$work/ctx" >/dev/null
printf 'FROM %s\nLABEL org.opencontainers.image.version=%s\nCMD ["sh", "-c", "node src/index.mjs & sleep 3; kill $!; wait; exit 1"]\n' "$image:$next" "$fleeting" | docker build -q -t "$image:$fleeting" - >/dev/null
# The release's own Node, for the part that runs beside Docker.
made=$(docker create "$base"); docker cp "$made:/usr/local/bin/node" "$work/node/node" >/dev/null; docker rm "$made" >/dev/null

# A machine beside this one.
ip netns add "$space"
ip link add "mtc$id" type veth peer name eth0 netns "$space"
ip addr add "$inside/30" dev "mtc$id"; ip link set "mtc$id" up
ip -n "$space" addr add "$outside/30" dev eth0; ip -n "$space" link set eth0 up; ip -n "$space" link set lo up

write_env() {
  cat > "$work/carry.env" <<EOF
MULTITAP_IMAGE=$image
MULTITAP_VERSION=$1
MULTITAP_SERVER_ADDRESS=$inside
MULTITAP_HTTP_ORIGIN=http://$inside:$port
MULTITAP_ALLOW_INSECURE_HTTP=1
MULTITAP_PUBLISH_PORT=$port
MULTITAP_UDP_PUBLISH_PORT=$udp_port
MULTITAP_DATA_VOLUME=$volume
MULTITAP_DOCKER_UPDATE_FEED=off
MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true
EOF
}
write_env a
compose create broker >/dev/null 2>&1
seed=$(docker run --rm -u 1000:1000 --network none -v "$volume:/var/lib/multitap" -v "$repo/tools/oss/stream-carry-docker.mjs:/app/carry.mjs:ro" --entrypoint node "$image:a" /app/carry.mjs seed)
compose up -d >/dev/null 2>&1

# What the test asks for while the stream runs.
cat > "$work/step.sh" <<EOF
set -euo pipefail
compose() { docker compose -f "$repo/compose.yaml" -p "$project" --env-file "$work/carry.env" "\$@"; }
# This checkout's command on an install folder of its own. What it sets on a machine beside the server
# (the kernel's limits, the console helper's units) goes to folders of this test as well.
command_here() {
  COMPOSE_PROJECT_NAME=$project MULTITAP_LOCAL=1 MULTITAP_DIR=$work/install MULTITAP_KERNEL_DIR=$work/kernel MULTITAP_SYSCTL_DIR=$work/kernel MULTITAP_UNIT_DIR=$work/units \
    MULTITAP_LANG=en NO_COLOR=1 bash "$repo/deploy/docker/multitap" "\$@"
}
case "\$1" in
  update)
    old=\$(compose ps -q broker)
    docker container stop --time 15 "\$old" >/dev/null
    mkdir -p "$work/backup"; chmod 0777 "$work/backup"
    docker run --rm --network none --read-only -u 1000:1000 -v "$volume:/data:ro" -v "$work/backup:/backup" --entrypoint cp "$image:a" /data/broker.sqlite /backup/
    sed -i 's/^MULTITAP_VERSION=a\$/MULTITAP_VERSION=b/' "$work/carry.env"
    compose up --detach --no-deps --no-build --pull never --force-recreate broker >/dev/null 2>&1
    [ "\$(compose ps -q broker)" != "\$old" ] || { echo "the container is the old one"; exit 1; } ;;
  command)
    mkdir -p "$work/install" "$work/kernel" "$work/units"; chmod 0750 "$work/install"
    cp "$repo/compose.yaml" "$work/install/compose.yaml"; sed 's/^MULTITAP_VERSION=.*/MULTITAP_VERSION=$version/' "$work/carry.env" > "$work/install/.env"
    command_here update $next > "$work/command.out" 2>&1 || { cat "$work/command.out"; exit 1; }
    grep -q "Updated to $next" "$work/command.out" && ls "$work/install/backups/"*-before-update.tar.gz >/dev/null || { cat "$work/command.out"; exit 1; }
    sed -i 's/^MULTITAP_VERSION=.*/MULTITAP_VERSION=$next/' "$work/carry.env" ;;
  restart) compose restart broker >/dev/null 2>&1 ;;
  fleeting)
    began=\$SECONDS
    if command_here update $fleeting > "$work/fleeting.out" 2>&1; then cat "$work/fleeting.out"; echo "a version that ends again passed for an update"; exit 1; fi
    grep -q "$fleeting started and then ended again. Went back to $next and the server is running again" "$work/fleeting.out" || { cat "$work/fleeting.out"; exit 1; }
    [ "\$(docker inspect -f '{{.State.Running}} {{index .Config.Labels "org.opencontainers.image.version"}}' "\$(compose ps -q broker)")" = "true $next" ] || { cat "$work/fleeting.out"; echo "$next does not run"; exit 1; }
    grep -q . "$work/install/update-failed.log" || { echo "nothing is kept of what $fleeting said"; exit 1; }
    echo "stream-carry: a version that ended again was taken back; the command took \$((SECONDS - began)) s" ;;
esac
EOF
docker version --format 'stream-carry: Docker {{.Server.Version}}'
CARRY_SEED=$seed ip netns exec "$space" "$work/node/node" "$repo/tools/oss/stream-carry-docker.mjs" run "$inside:$port" "$udp_port" "$work/step.sh"
compose logs --no-color broker | grep -o '"event":"streams_[a-z_]*","streams":[0-9]*' | sed 's/^/stream-carry: /'
bash "$work/step.sh" fleeting
