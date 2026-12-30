#!/usr/bin/env bash
# Multitap: the admin console's server update, run for real (console-update-v1).
#
#   sudo MULTITAP_THROWAWAY_MACHINE=yes bash tools/oss/console-update-test.sh 1.2.29
#
# COMMAND=checkout puts this checkout's own `multitap` command
# (deploy/docker/multitap) in the place of the installed release's before the
# update: how an update goes with it can be seen before it is released.
# COMMAND=installed (the default) leaves the release's.
#
# PRESS=switch turns on the page's 서버 자동 업데이트 (server-auto-update-v1)
# instead of pressing 업데이트, and nobody opens the page or presses anything
# after that: the server has to take the newest release by itself, with its own
# waiting times (5 minutes without a connection; a release that has been out for
# 30 minutes). PRESS=button is the default.
#
# SERVER=checkout puts this checkout's server code into the installed release's
# image, under that release's number: what the server does itself (PRESS=switch)
# can be seen before it is released. SERVER=installed (the default) leaves the
# release's.
#
# For a machine that is thrown away afterwards (a CI runner, a fresh VM): it
# installs a server into /opt/multitap as the documented one-line install does
# and leaves it there. It refuses to start where a Multitap server is already
# installed.
#
# What it does, with nothing of the product replaced by a model:
# 1. installs the release named on the command line with that release's own
#    install.sh (real Docker, real systemd, the published image);
# 2. checks that the install set up the helper (the path unit, helper.json,
#    the server's own request folder);
# 3. completes the first setup through the admin API as the console does. The
#    console offers the server update only after Proxmox is connected, so a
#    stand-in answers the one Proxmox call a server without Hosts makes
#    (/access/permissions) over TLS with a pinned certificate. That stand-in is
#    the only thing here that is not the product. Then it saves one more
#    address on the console's Server access page (test, then save), so that
#    the server runs from a saved policy as a server in use does. Which
#    address: SAVED_ADDRESSES=another (the default), a second address of this
#    machine, Docker's bridge address; =loopback, http://127.0.0.1:<port>,
#    the address the container's own health check asks (the console through
#    an SSH tunnel); =none leaves the addresses as the install wrote them;
# 4. presses 업데이트 확인 and 업데이트 through the same two API calls the page
#    makes (/api/v1/admin/server-update/check and /apply);
# 5. follows the helper's state file until the update ends, and asks /healthz
#    all the while (every 10 ms): how long the server did not answer;
# 6. checks the end: the newest public release answers, the helper reports
#    `succeeded` for this request, the console shows it, the account, the
#    Proxmox connection, the saved addresses and the vault key are the ones
#    from before, a backup was made, compose.yaml and the multitap command are
#    the new release's, and the helper still waits for the next request.
#
# Needs: root, systemd, Docker with the compose plugin, bash, curl, openssl,
# and the internet (github.com, ghcr.io). The newest public release must be
# newer than the one named.
set -Eeuo pipefail

REPOSITORY=totblabs/Multitap
DIR=/opt/multitap
PROXMOX_PORT=${PROXMOX_PORT:-28006}
SAVED_ADDRESSES=${SAVED_ADDRESSES:-another}
COMMAND=${COMMAND:-installed}
PRESS=${PRESS:-button}
SERVER=${SERVER:-installed}
from=${1:-}

say() { printf '%s\n' "console-update: $*"; }
fail() { printf '%s\n' "console-update: FAIL: $*" >&2; exit 1; }

work='' pve='' asking=''
compose() { ( cd "$DIR" && docker compose "$@" ); }
# What a failed run needs to be understood, without the line that carries the setup code.
report() {
  local status=$?
  trap - EXIT
  if [ "$status" -ne 0 ] && [ -d "$DIR" ]; then
    {
      echo '---- state/update.json'; cat "$DIR/console/state/update.json" 2>/dev/null || echo '(none)'
      echo '---- last-update.log'; cat "$DIR/console/last-update.log" 2>/dev/null || echo '(none)'
      echo '---- request folder'; ls -la "$DIR/console/request" 2>/dev/null || echo '(none)'
      echo '---- multitap-console units'; systemctl --no-pager status multitap-console.path multitap-console.service 2>&1 | head -n 40 || true
      echo '---- containers'; docker ps -a --format '{{.Names}}  {{.Image}}  {{.Status}}' 2>/dev/null || true
      echo '---- server log (last lines)'; compose logs --no-color --tail 60 broker 2>/dev/null | grep -v -i 'setupCode\|setup_code' | cut -c1-300 || true
      echo '---- stand-in Proxmox'; { cat "$work/proxmox-requests.log" 2>/dev/null || docker logs multitap-test-proxmox 2>&1; } | tail -n 20 || true
    } >&2
  fi
  docker rm -f multitap-test-proxmox >/dev/null 2>&1 || true
  [ -z "$asking" ] || kill "$asking" 2>/dev/null || true
  [ -z "$work" ] || rm -rf "$work"
  [ -z "$pve" ] || rm -rf "$pve"
  exit "$status"
}

case "$from" in [0-9]*.[0-9]*.[0-9]*) ;; *) fail "name the release to install first, e.g. 1.2.29" ;; esac
case "$SAVED_ADDRESSES" in another|loopback|none) ;; *) fail "SAVED_ADDRESSES is another, loopback or none" ;; esac
case "$COMMAND" in installed|checkout) ;; *) fail "COMMAND is installed or checkout" ;; esac
case "$PRESS" in button|switch) ;; *) fail "PRESS is button or switch" ;; esac
case "$SERVER" in installed|checkout) ;; *) fail "SERVER is installed or checkout" ;; esac
[ "$(id -u)" = 0 ] || fail "run as root"
[ "${MULTITAP_THROWAWAY_MACHINE:-}" = yes ] || fail "this installs a server into $DIR and leaves it there; on a machine that is thrown away afterwards, set MULTITAP_THROWAWAY_MACHINE=yes"
[ -d /run/systemd/system ] || fail "systemd is not running here"
for tool in curl openssl docker; do command -v "$tool" >/dev/null || fail "$tool is required"; done
docker compose version >/dev/null 2>&1 || fail "the Docker compose plugin is required"
if [ -e "$DIR" ] || [ -e /usr/local/bin/multitap ] || [ -e /etc/systemd/system/multitap-console.path ]; then fail "a Multitap server is already installed on this machine"; fi
if docker ps -a --format '{{.Names}}' | grep -q multitap; then fail "a Multitap container already exists on this machine"; fi

trap report EXIT
trap 'echo "console-update: FAIL: a command failed at line $LINENO" >&2' ERR
work=$(mktemp -d "${TMPDIR:-/tmp}/multitap-console-update.XXXXXX")

newest=$(curl -fsI -o /dev/null -w '%{redirect_url}' "https://github.com/$REPOSITORY/releases/latest" || true)
case "$newest" in */tag/v[0-9]*) newest=${newest##*/tag/v} ;; *) fail "cannot find the newest public release" ;; esac
[ "$from" != "$newest" ] && [ "$(printf '%s\n%s\n' "$from" "$newest" | sort -V | tail -n 1)" = "$newest" ] || fail "$from is not older than the newest public release ($newest)"
say "install $from, then update to $newest ($([ "$PRESS" = switch ] && echo 'the server by itself' || echo 'from the admin console'))"

# ---- 1. the documented install, of the old release ---------------------------
raw="https://raw.githubusercontent.com/$REPOSITORY"
# (GitHub's own 503 is no result of this test: asked again for up to a minute, and each time said by curl.)
curl -fsSL --retry 5 --retry-delay 5 --retry-max-time 60 "$raw/v$from/deploy/docker/install.sh" -o "$work/install.sh" || fail "install.sh of release $from did not download (curl's reason is above); nothing was tested"
started=$SECONDS
if ! MULTITAP_VERSION=$from MULTITAP_LAN_HTTP=1 MULTITAP_PUBLIC_HTTP=0 MULTITAP_LANG=en NO_COLOR=1 bash "$work/install.sh" >"$work/install.out" 2>&1 </dev/null; then
  grep -v -i 'setup code' "$work/install.out" | tail -n 40 >&2
  fail "install.sh of $from failed"
fi
say "installed in $((SECONDS - started)) s"

env_value() { { grep -E "^$1=" "$DIR/.env" | tail -n 1 | cut -d= -f2-; } || true; }
origin=$(env_value MULTITAP_HTTP_ORIGIN | cut -d, -f1)
[ -n "$origin" ] || fail "the install wrote no HTTP address"
address=${origin#http://}; address=${address%%:*}
health_version() { { curl -fsS -m 3 "$origin/healthz" 2>/dev/null | sed -n 's/.*"service":"multitap-broker","version":"\([0-9.]*\)".*/\1/p'; } || true; }
[ "$(env_value MULTITAP_VERSION)" = "$from" ] || fail "the settings do not name $from"
[ "$(health_version)" = "$from" ] || fail "$origin/healthz does not report $from"

# ---- 2. the helper the install set up ----------------------------------------
helper_ready() {
  [ "$(systemctl is-enabled multitap-console.path 2>/dev/null)" = enabled ] || { echo "multitap-console.path is not enabled"; return 1; }
  [ "$(systemctl is-active multitap-console.path 2>/dev/null)" = active ] || { echo "multitap-console.path is not active"; return 1; }
  grep -q '"protocol":"console-update-v1"' "$DIR/console/state/helper.json" 2>/dev/null || { echo "no helper.json"; return 1; }
  [ "$(stat -c '%u:%g %a' "$DIR/console/request")" = '1000:1000 700' ] || { echo "the request folder is $(stat -c '%u:%g %a' "$DIR/console/request" 2>&1), not the server's own"; return 1; }
  [ ! -e "$DIR/console/request/update.json" ] || { echo "a request is waiting"; return 1; }
}
why=$(helper_ready) || fail "after the install: $why"
compose exec -T broker sh -c 'test -w "$MULTITAP_CONSOLE_UPDATE_DIR/request" && test -r "$MULTITAP_CONSOLE_UPDATE_DIR/state/helper.json" && ! test -w "$MULTITAP_CONSOLE_UPDATE_DIR/state"' </dev/null || fail "inside the container: the request folder is not writable, or the state folder is not read-only"
say "the helper is set up (path unit active, helper.json, the server's request folder)"
image=$(env_value MULTITAP_IMAGE); image=${image:-ghcr.io/totblabs/multitap-broker}
if [ "$SERVER" = checkout ]; then
  docker build -q -t "$image:$from" -f - "$(dirname "$0")/../../server" >"$work/build.out" 2>&1 <<EOF || { tail -n 20 "$work/build.out" >&2; fail "could not build this checkout's server"; }
FROM $image:$from
COPY src/ ./src/
COPY update/ ./update/
COPY admin/ ./admin/
EOF
  compose up -d --no-deps broker >"$work/up.out" 2>&1 || { tail -n 20 "$work/up.out" >&2; fail "could not start this checkout's server"; }
  i=0; until [ "$(health_version)" = "$from" ]; do i=$((i + 1)); [ "$i" -le 30 ] || fail "this checkout's server does not answer"; sleep 1; done
  [ "$(docker inspect -f '{{.Image}}' "$(compose ps -q broker)")" = "$(docker image inspect -f '{{.Id}}' "$image:$from")" ] || fail "the server that runs is not this checkout's"
  say "the server is this checkout's code under the number $from"
fi

# ---- 3. first setup, as the console does it ----------------------------------
jar="$work/cookies"
csrf=''
# One value of the JSON on stdin by its dotted path, read by the Node in the server's container.
json() {
  compose exec -T broker node -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>{let v=JSON.parse(t);for(const k of process.argv[1].split("."))v=v?.[k];process.stdout.write(v===null||v===undefined?"":typeof v==="object"?JSON.stringify(v):String(v))})' "$1"
}
api() { # api <method> <path> [json body]: the answer's body
  if [ -n "${3:-}" ]; then
    curl -sS -m 30 -b "$jar" -c "$jar" -X "$1" -H "Origin: $origin" -H "X-CSRF-Token: $csrf" -H 'Content-Type: application/json' --data "$3" "$origin/api/v1/admin$2"
  else
    curl -sS -m 30 -b "$jar" -c "$jar" -X "$1" -H "Origin: $origin" -H "X-CSRF-Token: $csrf" "$origin/api/v1/admin$2"
  fi
}
sign_in() { # sign_in <json credentials>: the answer is kept in $work/session.json
  csrf=''
  api POST /login "$1" >"$work/session.json"
  csrf=$(json csrfToken <"$work/session.json")
  [ -n "$csrf" ] || fail "sign-in failed: $(cut -c1-200 "$work/session.json")"
}
vault_hash() { compose exec -T broker node -e 'process.stdout.write(require("crypto").createHash("sha256").update(require("fs").readFileSync("/var/lib/multitap/vault.key")).digest("hex"))' </dev/null; }

password="Test-$(openssl rand -hex 10)-pw"
credentials="{\"username\":\"update-admin\",\"password\":\"$password\"}"
code=$( { compose logs --no-color broker | grep -o '"setupCode":"[^"]*"' | tail -n 1 | cut -d'"' -f4; } || true)
[ -n "$code" ] || fail "no setup code in the server log"
sign_in '{"username":"admin","password":"admin"}'
api POST /setup "{\"username\":\"update-admin\",\"password\":\"$password\",\"passwordConfirmation\":\"$password\",\"setupCode\":\"$code\"}" | grep -q '"requiresLogin":true' || fail "the first setup did not complete"
sign_in "$credentials"
[ "$(json onboarding.stage <"$work/session.json")" = proxmox ] || fail "after the first setup the console does not ask for Proxmox"

# The stand-in for Proxmox: TLS with its own certificate, the token checked,
# one call answered. It runs on the Node of the installed image.
pve=$(mktemp -d "${TMPDIR:-/tmp}/multitap-test-proxmox.XXXXXX")
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$pve/key.pem" -out "$pve/cert.pem" -days 2 -subj '/CN=multitap-test-proxmox' >/dev/null 2>&1 || fail "could not make the stand-in's certificate"
token_id='multitap@pve!update-test'
secret=$(openssl rand -hex 18)
printf '%s' "PVEAPIToken=$token_id=$secret" >"$pve/authorization"
cat >"$pve/server.mjs" <<'EOF'
import { createServer } from 'node:https';
import { readFileSync } from 'node:fs';
const expected = readFileSync('/pve/authorization', 'utf8');
createServer({ key: readFileSync('/pve/key.pem'), cert: readFileSync('/pve/cert.pem') }, (req, res) => {
  const token = req.headers.authorization === expected;
  const known = req.method === 'GET' && req.url === '/api2/json/access/permissions?path=%2Fvms';
  const status = !token ? 401 : known ? 200 : 501;
  console.log(`${req.method} ${req.url} ${status}`);
  res.writeHead(status, { 'Content-Type': 'application/json' });
  res.end(status === 200 ? JSON.stringify({ data: { '/vms': { 'VM.Audit': 1, 'VM.Console': 1 } } }) : '{"data":null}');
}).listen(Number(process.argv[2]), '0.0.0.0', () => console.log('listening'));
EOF
# The image runs as the server account: it reads these throwaway files as anybody.
chmod 0755 "$pve"; chmod 0644 "$pve"/*
docker run -d --name multitap-test-proxmox --network host --read-only -v "$pve:/pve:ro" --entrypoint node "$image:$from" /pve/server.mjs "$PROXMOX_PORT" >/dev/null || fail "could not start the stand-in for Proxmox"
i=0; until docker logs multitap-test-proxmox 2>&1 | grep -q '^listening$'; do i=$((i + 1)); [ "$i" -le 30 ] || fail "the stand-in for Proxmox did not start"; sleep 1; done
fingerprint=$(openssl x509 -in "$pve/cert.pem" -noout -fingerprint -sha256 | cut -d= -f2)
pem=$(awk '{printf "%s\\n", $0}' "$pve/cert.pem")
api PUT /proxmox "{\"endpoint\":\"https://$address:$PROXMOX_PORT\",\"tokenId\":\"$token_id\",\"secret\":\"$secret\",\"ca\":\"$pem\",\"fingerprint\":\"$fingerprint\"}" >"$work/proxmox.json"
grep -q '"onboarding"' "$work/proxmox.json" || fail "the Proxmox connection was refused: $(cut -c1-200 "$work/proxmox.json")"
api POST /proxmox/sync '{}' >"$work/sync.json"
[ "$(json onboarding.complete <"$work/sync.json")" = true ] || fail "the Proxmox check did not complete the setup: $(cut -c1-200 "$work/sync.json")"
# Gone before the update: nothing but the product is on the machine while it runs.
docker logs multitap-test-proxmox >"$work/proxmox-requests.log" 2>&1 || true
docker rm -f multitap-test-proxmox >/dev/null
say "the stand-in was asked: $(grep -v '^listening$' "$work/proxmox-requests.log" | sort | uniq -c | sed 's/^ *//' | paste -sd ';' -)"
say "first setup done: account, Proxmox connection (stand-in), setup complete"

# One more address saved the way the page saves it: the connection test, then
# the save. The server writes the policy and starts its process again by itself.
extra=''
case "$SAVED_ADDRESSES" in
  loopback) extra="http://127.0.0.1:${origin##*:}" ;;
  another)
    bridge=$(docker network inspect bridge -f '{{(index .IPAM.Config 0).Gateway}}' 2>/dev/null || true)
    case "$bridge" in [0-9]*.[0-9]*.[0-9]*.[0-9]*) ;; *) fail "cannot find Docker's bridge address for a second address (SAVED_ADDRESSES=loopback or none do without it)" ;; esac
    [ "$bridge" != "$address" ] || fail "Docker's bridge address is the server's own address"
    extra="http://$bridge:${origin##*:}" ;;
esac
status_of() { curl -sS -m 10 -o /dev/null -w '%{http_code}' "$@" || true; }
access() { api GET /server-access; }
wait_access() { # wait_access <state>: a saved policy gives each address its own sign-in, so it signs in again when there is no answer
  local i=0 state=''
  while :; do
    state=$( { access | json state; } 2>/dev/null || true)
    [ "$state" != "$1" ] || return 0
    [ -n "$state" ] || csrf=$( { api POST /login "$credentials" | json csrfToken; } 2>/dev/null || true)
    i=$((i + 1)); [ "$i" -le 60 ] || fail "server access did not reach \"$1\" (last: ${state:-no answer})"
    sleep 2
  done
}
# The exit code of the container's first own health check that started after
# a moment (epoch seconds), waited for: Docker runs one every 30 s.
health_after() {
  local cid i=0 code=''
  cid=$(compose ps -q broker)
  while :; do
    code=$(docker inspect -f '{{range .State.Health.Log}}{{.Start.Unix}} {{.ExitCode}};{{end}}' "$cid" 2>/dev/null | tr ';' '\n' | awk -v t="$1" '$1 > t { print $2; exit }' || true)
    [ -z "$code" ] || { printf '%s' "$code"; return 0; }
    i=$((i + 1)); [ "$i" -le 45 ] || { printf 'none'; return 0; }
    sleep 2
  done
}
if [ -n "$extra" ]; then
  [ "$(status_of "$extra/api/v1/downloads")" = 403 ] || fail "$extra answers before it is listed"
  body=$(access | compose exec -T broker node -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>{const s=JSON.parse(t),c=s.applied;c.http={...c.http,extraOrigins:[...(c.http.extraOrigins??[]),process.argv[1]]};process.stdout.write(JSON.stringify({config:c,baseRevision:s.revision}))})' "$extra")
  test_id=$(api POST /server-access/test "$body" | json testId)
  [ -n "$test_id" ] || fail "the server access test was refused"
  body=$(printf '%s' "$body" | compose exec -T broker node -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>process.stdout.write(JSON.stringify({...JSON.parse(t),testId:process.argv[1],confirm:true})))' "$test_id")
  api POST /server-access/save "$body" | grep -q '"accepted":true' || fail "the server access save was refused"
  wait_access applied
  [ "$(status_of "$extra/api/v1/downloads")" = 200 ] || fail "the saved address $extra does not answer"
  i=0; until [ "$(health_version)" = "$from" ]; do i=$((i + 1)); [ "$i" -le 30 ] || fail "the server does not answer after the save"; sleep 1; done
  say "one more address saved in Server access ($SAVED_ADDRESSES: $extra): the server runs from its saved policy"
  # Not a reason to stop here: whether the update still works from that state is what is being asked.
  code=$(health_after "$(date +%s)")
  if [ "$code" = 0 ]; then say "the container's own health check passes with the saved addresses"
  else say "NOTE: with these saved addresses the container's own health check of $from fails (exit $code) although the server answers"; fi
fi
vault_before=$(vault_hash)
if [ "$COMMAND" = checkout ]; then
  install -m 0755 "$(dirname "$0")/../../deploy/docker/multitap" /usr/local/bin/multitap
  say "the update is done by this checkout's multitap command, not by the one of $from"
fi

update_value() { { api GET /server-info | json "update.$1"; } 2>/dev/null || true; }
ms() { date +%s%3N; }
if [ "$PRESS" = switch ]; then
# ---- 4. 서버 자동 업데이트 on, and nothing else ---------------------------------
[ ! -e "$DIR/console/state/update.json" ] || fail "there was an update on this machine before"
api PUT /server-update/auto '{"enabled":true}' >"$work/auto.json"
[ "$(json enabled <"$work/auto.json" 2>/dev/null || true)" = true ] || fail "the switch was refused: $(cut -c1-200 "$work/auto.json")"
say "서버 자동 업데이트 is on (it says: $(json state <"$work/auto.json") $(json version <"$work/auto.json")); nobody presses anything from here"
switched=$(ms); operation=''
while :; do
  operation=$(sed -n 's/.*"operationId":"\([0-9a-f-]*\)".*/\1/p' "$DIR/console/state/update.json" 2>/dev/null || true)
  [ -z "$operation" ] || break
  [ $(( $(ms) - switched )) -lt 1200000 ] || fail "the server asked for no update within 20 minutes (the page says: $(update_value auto))"
  sleep 0.2
done
say "the server asked for the update by itself $(( ($(ms) - switched) / 1000 )) s after the switch was turned on (request $operation)"
else
# ---- 4. 업데이트 확인, then 업데이트 --------------------------------------------
api POST /server-update/check '{}' | grep -q '"accepted":true' || fail "the update check was refused"
i=0; state=''
while :; do
  state=$(update_value state)
  [ "$state" = available ] && break
  i=$((i + 1)); [ "$i" -le 30 ] || fail "the console does not offer an update (state: ${state:-none}, error: $(update_value errorCode))"
  sleep 2
done
api GET /server-info >"$work/info.json"
[ "$(json update.latest.version <"$work/info.json")" = "$newest" ] || fail "the console offers $(json update.latest.version <"$work/info.json"), not $newest"
[ "$(json update.applySupported <"$work/info.json")" = true ] || fail "the console shows the command instead of the button (applySupported is not true)"
[ "$(json update.channel <"$work/info.json")" = docker-console-update ] || fail "the update channel is $(json update.channel <"$work/info.json")"
release_id=$(json update.releaseId <"$work/info.json")
api POST /server-update/apply "{\"releaseId\":\"$release_id\",\"fromVersion\":\"$from\",\"confirm\":true}" >"$work/apply.json"
operation=$(json operationId <"$work/apply.json")
[ -n "$operation" ] || fail "the update was refused: $(cut -c1-200 "$work/apply.json")"
say "the console offered $newest and took the update (request $operation)"
fi

# ---- 5. the helper at work ---------------------------------------------------
# A connection request lost while Docker sets the network up is given up after 0.2 s, not after TCP's second.
( while :; do at=$(ms); if curl -fsS --connect-timeout 0.2 -m 1 -o /dev/null "$origin/healthz" 2>/dev/null; then echo "$at yes"; else echo "$at no"; fi; sleep 0.01; done ) > "$work/answers" &
asking=$!
t0=$(ms); last=''; end=''
while :; do
  now=$(( $(ms) - t0 ))
  line=$(cat "$DIR/console/state/update.json" 2>/dev/null || true)
  state=''
  case "$line" in *"\"operationId\":\"$operation\""*) state=$(printf '%s' "$line" | sed -n 's/.*"state":"\([a-z_]*\)".*/\1/p') ;; esac
  if [ -n "$state" ] && [ "$state" != "$last" ]; then say "  +$((now / 1000)).$(( (now % 1000) / 100 )) s  $state"; last=$state; fi
  case "$state" in succeeded|failed|rolled_back|recovery_required) end=$state; break ;; esac
  [ "$now" -lt 900000 ] || fail "the update did not end within 15 minutes (last state: ${last:-none; the helper never took the request})"
  sleep 0.5
done
took=$(( $(ms) - t0 ))
sleep 1; kill "$asking" 2>/dev/null || true; wait "$asking" 2>/dev/null || true; asking=''
# From each first question without an answer to the next one with one.
down_ms=$(awk '$2 == "no" { if (!from) from = $1; next } from { sum += $1 - from; from = 0 } END { printf "%d", sum }' "$work/answers")
[ "$end" = succeeded ] || fail "the update ended as $end ($(sed -n 's/.*"errorCode":"\([a-z_]*\)".*/\1/p' "$DIR/console/state/update.json"))"
say "the helper reports succeeded after $((took / 1000)) s; the server did not answer for $down_ms ms of them"

# ---- 6. the end --------------------------------------------------------------
[ "$(health_version)" = "$newest" ] || fail "$origin/healthz does not report $newest"
[ "$(env_value MULTITAP_VERSION)" = "$newest" ] || fail "the settings do not name $newest"
running=$(docker inspect -f '{{.Config.Image}}' "$(compose ps -q broker)")
[ "$running" = "$image:$newest" ] || fail "the running container is $running"
grep -q "\"toVersion\":\"$newest\"" "$DIR/console/state/update.json" || fail "the helper's state does not name $newest"
[ "$(vault_hash)" = "$vault_before" ] || fail "the vault key changed"
[ "$(status_of "$origin/api/v1/downloads")" = 200 ] || fail "the main address does not answer after the update"
if [ -n "$extra" ]; then
  [ "$(status_of "$extra/api/v1/downloads")" = 200 ] || fail "the address saved in the console does not answer after the update"
  # Beside a saved policy no line of .env names an address any more (deploy/docker/multitap, "server access").
  [ -z "$(env_value MULTITAP_HTTP_ORIGIN)$(env_value MULTITAP_PUBLIC_ORIGIN)" ] || fail "the update left address lines in .env beside the saved policy"
else
  [ "$(env_value MULTITAP_HTTP_ORIGIN | cut -d, -f1)" = "$origin" ] || fail "the update changed the address line in .env although nothing was saved"
fi
sign_in "$credentials"
[ "$(json onboarding.complete <"$work/session.json")" = true ] || fail "the account signs in, but the setup is not complete any more"
api GET /server-info >"$work/info-after.json"
[ "$(json version <"$work/info-after.json")" = "$newest" ] || fail "the console reports version $(json version <"$work/info-after.json")"
[ "$(json update.state <"$work/info-after.json")" = succeeded ] || fail "the console shows the update as $(json update.state <"$work/info-after.json"), not succeeded"
if [ "$PRESS" = switch ]; then
  recorded() { api GET /inventory | compose exec -T broker node -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>process.stdout.write(String(JSON.parse(t).audit.filter(e=>e.event===process.argv[1]&&e.actor==="server"&&e.subject===process.argv[2]).length)))' "$1" "$2"; }
  [ "$(recorded server_auto_update_requested "$from>$newest")" = 1 ] || fail "the records do not show that the server asked for $newest itself"
  if [ -n "$(json update.auto <"$work/info-after.json")" ]; then
    [ "$(json update.auto.enabled <"$work/info-after.json")" = true ] || fail "the switch is off after the update"
    i=0; until [ "$(recorded server_auto_updated "$from>$newest")" = 1 ]; do i=$((i + 1)); [ "$i" -le 60 ] || fail "$newest did not record that the update went through (the page says: $(update_value auto))"; sleep 5; done
    say "$newest recorded that the update went through; the switch is still on ($(update_value auto.state))"
  else say "NOTE: $newest has no such switch yet, so nothing reads there how the request ended"; fi
fi
ls "$DIR"/backups/multitap-data-"$from"-*-before-update.tar.gz >/dev/null 2>&1 || fail "the update left no backup of $from"
for file in compose.yaml deploy/docker/multitap; do
  curl -fsSL "$raw/v$newest/$file" -o "$work/new-file" || fail "cannot read $file of $newest"
  if [ "$file" = compose.yaml ]; then here=$DIR/compose.yaml; else here=/usr/local/bin/multitap; fi
  cmp -s "$work/new-file" "$here" || fail "$here is not the one of $newest"
done
[ "$(stat -c '%a' "$DIR/console/last-update.log")" = 600 ] || fail "last-update.log is not root's only"
why=$(helper_ready) || fail "after the update: $why"
code=$(health_after "$(date +%s)")
[ "$code" = 0 ] || fail "the container's own health check of $newest fails (exit $code) although the server answers"
# 업데이트 확인 once more puts the result away; nothing newer is offered.
api POST /server-update/check '{}' | grep -q '"accepted":true' || fail "the update check after the update was refused"
i=0
while :; do
  state=$(update_value state)
  [ "$state" = current ] && break
  i=$((i + 1)); [ "$i" -le 30 ] || fail "after the update the console shows ${state:-nothing}, not that the server is current"
  sleep 2
done
NO_COLOR=1 multitap status >"$work/status.out" 2>&1 || { cat "$work/status.out" >&2; fail "multitap status failed after the update"; }
grep -q "$newest is running and answering" "$work/status.out" || { cat "$work/status.out" >&2; fail "multitap status does not see $newest answering"; }
grep -q "$origin (primary)" "$work/status.out" || { cat "$work/status.out" >&2; fail "multitap status does not show $origin as the primary address"; }
if [ -n "$extra" ]; then grep -q "$extra" "$work/status.out" || { cat "$work/status.out" >&2; fail "multitap status does not show the address saved in the console"; }; fi
# This checkout's server keeps what the apps and the Hosts report in a file of its own (records.sqlite), and this
# checkout's command leaves that file where it is: after the update it is still in the data volume, and the copy made
# while no server ran does not hold it (deploy/docker/multitap copy_ready, put_volume).
if [ "$SERVER" = checkout ] && [ "$COMMAND" = checkout ]; then
  compose exec -T broker test -s /var/lib/multitap/records.sqlite </dev/null || fail "the records file is not in the data volume after the update"
  copy=$(ls -t "$DIR"/backups/multitap-data-*-before-update.tar* 2>/dev/null | head -n 1)
  [ -n "$copy" ] || fail "the update left no copy of the data"
  tar -tf "$copy" >"$work/copy.list" 2>/dev/null || fail "the copy of the data cannot be read: $copy"
  grep -qxF ./broker.sqlite "$work/copy.list" || fail "the copy of the data holds no broker.sqlite"
  if grep -q '^\./records\.sqlite' "$work/copy.list"; then fail "the copy made while no server ran holds the records file"; fi
  say "the records file is still in the data volume and not in the copy of the update ($(wc -l <"$work/copy.list") names, $(wc -c <"$copy") bytes)"
fi
say "what the update printed on the machine:"
sed 's/^/    /' "$DIR/console/last-update.log" | cut -c1-200
saved='addresses from the install'; [ -z "$extra" ] || saved="saved addresses: $SAVED_ADDRESSES"
how='from the admin console'; [ "$PRESS" = button ] || how='by itself'
say "PASS: $from -> $newest $how in $((took / 1000)) s, no answer for $down_ms ms ($saved, $COMMAND command, $SERVER server)"
