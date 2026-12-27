#!/usr/bin/env bash
# Multitap: the admin console's restore of an uploaded backup, run for real (console-restore-v1).
#
#   sudo MULTITAP_THROWAWAY_MACHINE=yes bash tools/oss/console-restore-test.sh
#
# For a machine that is thrown away afterwards (a CI runner, a fresh VM): it
# installs this checkout's server into /opt/multitap with this checkout's
# install.sh and leaves it there. It refuses to start where a Multitap server
# is already installed.
#
# What it does, with real Docker and real systemd:
# 1. builds the server's image from this checkout (with an empty download
#    bundle: the setup files are not what is tested), installs it with the
#    install command, and checks that the helper knows the restore;
# 2. completes the first setup as the console does, saves one more address in
#    Server access, adds an account, and makes and downloads a backup file. A
#    stand-in answers the one Proxmox call a server without Hosts makes, as in
#    console-update-test.sh; it is the only thing here that is not the product.
#    It answers only the token sealed in the data: a restored server that gets
#    an answer has the database and the vault key that belong together;
# 3. a new server: the data volume is removed, so the server starts empty, with
#    another vault key and without that address. The backup is restored from the
#    first setup, with the setup code and with its server access settings: the
#    server takes the address too and starts itself again with it;
# 4. an administrator restores it once more, without the access settings: the
#    account added since the backup is gone, nobody is signed in any more, the
#    addresses stay, and a small copy of the data from before is kept. /healthz
#    is asked all the while (every 10 ms): how long the server did not answer;
# 5. a restored server that does not stay up (its process is ended each time):
#    the data from before goes back;
# 6. the helper is killed once the copy stands and the server is stopped: its
#    path unit starts it again, and the data from before goes back. Then once
#    more while the restored server starts, with the path unit off until Docker
#    has started anew, as after a power cut;
# 7. nobody comes for the request (the path unit is off): the console says so,
#    the server goes on, and nothing is restored later on its own.
# After each of them the server answers, at the address saved since too, nothing
# is left half done, and the helper waits for the next request.
#
# Needs: root, systemd, Docker with the compose plugin, bash, curl, openssl, and
# the internet (Docker Hub and the npm registry, for the image).
set -Eeuo pipefail

repo=$(cd "$(dirname "$0")/../.." && pwd)
DIR=/opt/multitap
CONSOLE=$DIR/console
VOLUME=multitap-broker-data
IMAGE=ghcr.io/totblabs/multitap-broker
PROXMOX_PORT=${PROXMOX_PORT:-28006}

say() { printf '%s\n' "console-restore: $*"; }
fail() { printf '%s\n' "console-restore: FAIL: $*" >&2; exit 1; }

work='' pve='' asking=''
compose() { ( cd "$DIR" && docker compose "$@" ); }
# What a failed run needs to be understood, without the line that carries the setup code.
report() {
  local status=$? file
  trap - EXIT
  if [ "$status" -ne 0 ] && [ -d "$DIR" ]; then
    {
      for file in console/state/helper.json console/state/restore.json console/last-restore.log console/restoring console/half-restored restore-failed.log; do
        echo "---- $file"; grep -v -i 'setupCode\|setup_code' "$DIR/$file" 2>/dev/null | tail -n 60 | cut -c1-300 || echo '(none)'
      done
      echo '---- request folder, copies'; ls -la "$CONSOLE/request" "$DIR/backups" 2>/dev/null || echo '(none)'
      echo '---- multitap-console units'; systemctl --no-pager status multitap-console.path multitap-console.service 2>&1 | head -n 40 || true
      echo '---- containers'; docker ps -a --format '{{.Names}}  {{.Image}}  {{.Status}}' 2>/dev/null || true
      echo '---- server log (last lines)'; compose logs --no-color --tail 60 broker 2>/dev/null | grep -v -i 'setupCode\|setup_code' | cut -c1-300 || true
      echo '---- stand-in Proxmox'; docker logs multitap-test-proxmox 2>&1 | tail -n 20 || true
    } >&2
  fi
  docker rm -f multitap-test-proxmox >/dev/null 2>&1 || true
  [ -z "$asking" ] || kill "$asking" 2>/dev/null || true
  [ -z "$work" ] || rm -rf "$work"
  [ -z "$pve" ] || rm -rf "$pve"
  exit "$status"
}

[ "$(id -u)" = 0 ] || fail "run as root"
[ "${MULTITAP_THROWAWAY_MACHINE:-}" = yes ] || fail "this installs a server into $DIR and removes its data; on a machine that is thrown away afterwards, set MULTITAP_THROWAWAY_MACHINE=yes"
[ -d /run/systemd/system ] || fail "systemd is not running here"
for tool in curl openssl docker; do command -v "$tool" >/dev/null || fail "$tool is required"; done
docker compose version >/dev/null 2>&1 || fail "the Docker compose plugin is required"
if [ -e "$DIR" ] || [ -e /usr/local/bin/multitap ] || [ -e /etc/systemd/system/multitap-console.path ]; then fail "a Multitap server is already installed on this machine"; fi
if docker ps -a --format '{{.Names}}' | grep -q multitap || docker volume inspect "$VOLUME" >/dev/null 2>&1; then fail "a Multitap container or its data already exists on this machine"; fi

trap report EXIT
trap 'echo "console-restore: FAIL: a command failed at line $LINENO" >&2' ERR
work=$(mktemp -d "${TMPDIR:-/tmp}/multitap-console-restore.XXXXXX")

# ---- 1. this checkout's server, by the install command -----------------------
version=$(sed -n 's/^  "version": "\([0-9][0-9.]*\)",$/\1/p' "$repo/server/package.json" | head -n 1)
base=$(sed -n 's/^FROM \(node:[^ ]*\) AS bundle$/\1/p' "$repo/server/Dockerfile")
[ -n "$version" ] && [ -n "$base" ] || fail "server/package.json or server/Dockerfile does not name the version or the base image"
mkdir "$work/ctx" "$work/local"
tar -C "$repo/server" -cf - --exclude=./node_modules --exclude=./release-bundle --exclude=./test . | tar -C "$work/ctx" -xf -
docker run --rm -u 0 -v "$work:/work" -v "$repo/server/src:/app/src:ro" "$base" node --input-type=module -e '
  import { mkdir, writeFile } from "node:fs/promises"; import { createDownloadBundle } from "/app/src/download-bundle.mjs";
  await mkdir("/work/none"); await writeFile("/work/none.json", "[]"); await createDownloadBundle("/work/none.json", "/work/none", "/work/ctx/release-bundle", { allowEmpty: true });' >"$work/bundle.out" 2>&1 || { tail -n 20 "$work/bundle.out" >&2; fail "could not make the empty download bundle"; }
docker build -q --build-arg "MULTITAP_VERSION=$version" --build-arg MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true -t "$IMAGE:$version" "$work/ctx" >"$work/build.out" 2>&1 || { tail -n 20 "$work/build.out" >&2; fail "could not build this checkout's image"; }
# The image's own Node reads the answers, also while no server runs.
made=$(docker create "$base"); docker cp "$made:/usr/local/bin/node" "$work/node" >/dev/null; docker rm "$made" >/dev/null
cp "$repo/compose.yaml" "$repo/.env.example" "$repo/deploy/docker/multitap" "$work/local/"
if ! MULTITAP_LOCAL=$work/local MULTITAP_VERSION=$version MULTITAP_LAN_HTTP=1 MULTITAP_PUBLIC_HTTP=0 MULTITAP_LANG=en NO_COLOR=1 bash "$repo/deploy/docker/install.sh" >"$work/install.out" 2>&1 </dev/null; then
  grep -v -i 'setup code' "$work/install.out" | tail -n 40 >&2
  fail "install.sh failed"
fi
origin=$({ grep -E '^MULTITAP_HTTP_ORIGIN=' "$DIR/.env" | tail -n 1 | cut -d= -f2- | cut -d, -f1; } || true)
[ -n "$origin" ] || fail "the install wrote no HTTP address"
address=${origin#http://}; address=${address%%:*}
health_version() { { curl -fsS -m 3 "$origin/healthz" 2>/dev/null | sed -n 's/.*"service":"multitap-broker","version":"\([0-9.]*\)".*/\1/p'; } || true; }
[ "$(health_version)" = "$version" ] || fail "$origin/healthz does not report $version"
helper_ready() {
  [ "$(systemctl is-enabled multitap-console.path 2>/dev/null)" = enabled ] || { echo "multitap-console.path is not enabled"; return 1; }
  [ "$(systemctl is-active multitap-console.path 2>/dev/null)" = active ] || { echo "multitap-console.path is not active"; return 1; }
  grep -q '"commands":\["update","restore"\]' "$CONSOLE/state/helper.json" 2>/dev/null || { echo "helper.json does not name the restore"; return 1; }
  [ "$(stat -c '%u:%g %a' "$CONSOLE/request")" = '1000:1000 700' ] || { echo "the request folder is $(stat -c '%u:%g %a' "$CONSOLE/request" 2>&1), not the server's own"; return 1; }
  [ -z "$(ls -A "$CONSOLE/request")" ] || { echo "a request is waiting"; return 1; }
}
why=$(helper_ready) || fail "after the install: $why"
say "installed $version from this checkout; the helper knows the restore"

# ---- 2. first setup, one more account, and a backup file ---------------------
jar="$work/cookies"
csrf=''
# One value of the JSON on stdin by its dotted path.
json() {
  "$work/node" -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>{let v=JSON.parse(t);for(const k of process.argv[1].split("."))v=v?.[k];process.stdout.write(v===null||v===undefined?"":typeof v==="object"?JSON.stringify(v):String(v))})' "$1"
}
api() { # api <method> <path> [json body, or @<file with it>]: the answer's body
  if [ -n "${3:-}" ]; then
    curl -sS -m 30 -b "$jar" -c "$jar" -X "$1" -H "Origin: $origin" -H "X-CSRF-Token: $csrf" -H 'Content-Type: application/json' --data "$3" "$origin/api/v1/admin$2"
  else
    curl -sS -m 30 -b "$jar" -c "$jar" -X "$1" -H "Origin: $origin" -H "X-CSRF-Token: $csrf" "$origin/api/v1/admin$2"
  fi
}
signed_in() { [ "$(curl -sS -m 10 -b "$jar" -o /dev/null -w '%{http_code}' "$origin/api/v1/admin/session" || true)" = 200 ]; }
sign_in() { # sign_in <json credentials>: the answer is kept in $work/session.json
  csrf=''
  api POST /login "$1" >"$work/session.json"
  csrf=$(json csrfToken <"$work/session.json")
  [ -n "$csrf" ] || fail "sign-in failed: $(cut -c1-200 "$work/session.json")"
}
setup_code() { { compose logs --no-color broker | grep -o '"setupCode":"[^"]*"' | tail -n 1 | cut -d'"' -f4; } || true; }
accounts() { api GET /users | "$work/node" -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>process.stdout.write(JSON.parse(t).users.map(u=>u.username).sort().join(" ")))'; }
add_account() { # add_account <name>
  api POST /users "{\"username\":\"$1\",\"password\":\"$password\",\"passwordConfirmation\":\"$password\",\"role\":\"user\"}" >"$work/answer.json"
  [ "$(json ok <"$work/answer.json")" = true ] || fail "the account $1 was refused: $(cut -c1-200 "$work/answer.json")"
}
# The vault key in the data volume, whether a server runs or not.
vault_hash() { docker run --rm --network none -v "$VOLUME:/data:ro" --entrypoint sha256sum "$base" /data/vault.key | cut -d' ' -f1; }

password="Test-$(openssl rand -hex 10)-pw"
passphrase="backup $(openssl rand -hex 10)"
credentials="{\"username\":\"restore-admin\",\"password\":\"$password\"}"
code=$(setup_code)
[ -n "$code" ] || fail "no setup code in the server log"
sign_in '{"username":"admin","password":"admin"}'
api POST /setup "{\"username\":\"restore-admin\",\"password\":\"$password\",\"passwordConfirmation\":\"$password\",\"setupCode\":\"$code\"}" | grep -q '"requiresLogin":true' || fail "the first setup did not complete"
sign_in "$credentials"

# The stand-in for Proxmox (console-update-test.sh): TLS with its own certificate, the token checked, one call
# answered. It is there until the end, and again after Docker has started anew.
pve=$(mktemp -d "${TMPDIR:-/tmp}/multitap-test-proxmox.XXXXXX")
openssl req -x509 -newkey rsa:2048 -nodes -keyout "$pve/key.pem" -out "$pve/cert.pem" -days 2 -subj '/CN=multitap-test-proxmox' >/dev/null 2>&1 || fail "could not make the stand-in's certificate"
token_id='multitap@pve!restore-test'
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
docker run -d --name multitap-test-proxmox --restart unless-stopped --network host --read-only -v "$pve:/pve:ro" --entrypoint node "$IMAGE:$version" /pve/server.mjs "$PROXMOX_PORT" >/dev/null || fail "could not start the stand-in for Proxmox"
i=0; until docker logs multitap-test-proxmox 2>&1 | grep -q '^listening$'; do i=$((i + 1)); [ "$i" -le 30 ] || fail "the stand-in for Proxmox did not start"; sleep 1; done
fingerprint=$(openssl x509 -in "$pve/cert.pem" -noout -fingerprint -sha256 | cut -d= -f2)
pem=$(awk '{printf "%s\\n", $0}' "$pve/cert.pem")
api PUT /proxmox "{\"endpoint\":\"https://$address:$PROXMOX_PORT\",\"tokenId\":\"$token_id\",\"secret\":\"$secret\",\"ca\":\"$pem\",\"fingerprint\":\"$fingerprint\"}" >"$work/proxmox.json"
grep -q '"onboarding"' "$work/proxmox.json" || fail "the Proxmox connection was refused: $(cut -c1-200 "$work/proxmox.json")"
api POST /proxmox/sync '{}' >"$work/sync.json"
[ "$(json onboarding.complete <"$work/sync.json")" = true ] || fail "the Proxmox check did not complete the setup: $(cut -c1-200 "$work/sync.json")"

# One more address, as the page saves it: the test of it, then the save. The server starts its process again by itself.
bridge=$(docker network inspect bridge -f '{{(index .IPAM.Config 0).Gateway}}' 2>/dev/null || true)
case "$bridge" in [0-9]*.[0-9]*.[0-9]*.[0-9]*) ;; *) fail "cannot find Docker's bridge address for a second address" ;; esac
extra="http://$bridge:${origin##*:}"
at_extra() { curl -sS -m 10 -o /dev/null -w '%{http_code}' "$extra/api/v1/downloads" 2>/dev/null || true; } # 403 where it is none of the server's addresses
# Until the server has started again with that address and is done with the change. Each address then has a sign-in of its own.
takes_extra() {
  local i=0 now=''
  until [ "$(at_extra)" = 200 ]; do i=$((i + 1)); [ "$i" -le 90 ] || fail "$extra did not become an address of this server ($(at_extra))"; sleep 1; done
  sign_in "$credentials"
  while :; do
    now=$( { api GET /server-access | json state; } 2>/dev/null || true)
    [ "$now" != applied ] || return 0
    i=$((i + 1)); [ "$i" -le 90 ] || fail "the change of the addresses did not end (${now:-no answer})"
    sleep 1
  done
}
[ "$(at_extra)" = 403 ] || fail "$extra answers before it is one of the addresses"
api GET /server-access | "$work/node" -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>{const s=JSON.parse(t),c=s.applied;c.http={...c.http,extraOrigins:[...(c.http.extraOrigins??[]),process.argv[1]]};process.stdout.write(JSON.stringify({config:c,baseRevision:s.revision}))})' "$extra" >"$work/access.json"
api POST /server-access/test "@$work/access.json" >"$work/answer.json"
test_id=$(json testId <"$work/answer.json")
[ -n "$test_id" ] || fail "the server access test was refused: $(cut -c1-300 "$work/answer.json")"
"$work/node" -e 'let t="";process.stdin.on("data",d=>t+=d).on("end",()=>process.stdout.write(JSON.stringify({...JSON.parse(t),testId:process.argv[1],confirm:true})))' "$test_id" <"$work/access.json" >"$work/save.json"
api POST /server-access/save "@$work/save.json" >"$work/answer.json"
[ "$(json accepted <"$work/answer.json")" = true ] || fail "the server access save was refused: $(cut -c1-300 "$work/answer.json")"
takes_extra

add_account with-backup
in_backup='restore-admin with-backup'
[ "$(accounts)" = "$in_backup" ] || fail "the accounts are $(accounts)"
vault_backup=$(vault_hash)
api POST /backup/export "{\"password\":\"$password\",\"passphrase\":\"$passphrase\",\"passphraseConfirmation\":\"$passphrase\"}" >"$work/export.json"
download=$(json download.id <"$work/export.json")
[ -n "$download" ] || fail "the backup was refused: $(cut -c1-200 "$work/export.json")"
curl -fsS -m 60 -b "$jar" "$origin/api/v1/admin/backup/export/$download" -o "$work/backup.mtbk" || fail "the backup file did not download"
[ "$(stat -c %s "$work/backup.mtbk")" = "$(json download.size <"$work/export.json")" ] || fail "the backup file is not whole"
say "first setup done (Proxmox: stand-in), one more address and account, and a backup file of $(stat -c %s "$work/backup.mtbk") bytes"

# ---- how a restore is asked for, followed and looked at -------------------------
operation='' state=''
# As the page does it: the file in pieces, the check, the confirmation. With a code: from the first setup.
start_restore() { # start_restore [<setup code>] [<also its server access settings: true>]
  local access=${2:-false} code=${1:+",\"setupCode\":\"$1\""} proof=",\"password\":\"$password\"" size id step n=0 offset=0 received
  [ -z "$code" ] || proof=$code
  size=$(stat -c %s "$work/backup.mtbk")
  [ "$(api GET /backup | json restore.supported)" = true ] || fail "the console does not offer the restore: $(api GET /backup | cut -c1-300)"
  api POST /backup/restore/upload "{\"size\":$size$code}" >"$work/answer.json"
  id=$(json uploadId <"$work/answer.json"); step=$(json chunkBytes <"$work/answer.json")
  [ -n "$id" ] || fail "the upload was refused: $(cut -c1-200 "$work/answer.json")"
  while [ "$offset" -lt "$size" ]; do
    { printf '{"offset":%s,"data":"' "$offset"; dd if="$work/backup.mtbk" bs="$step" skip="$n" count=1 status=none | base64 -w0; printf '"}'; } >"$work/piece.json"
    api PUT "/backup/restore/upload/$id" "@$work/piece.json" >"$work/answer.json"
    received=$(json received <"$work/answer.json")
    [ "${received:-0}" -gt "$offset" ] || fail "a piece of the file was refused: $(cut -c1-200 "$work/answer.json")"
    offset=$received n=$((n + 1))
  done
  api POST /backup/restore/inspect "{\"uploadId\":\"$id\",\"passphrase\":\"$passphrase\"$code}" >"$work/answer.json"
  [ "$(json preview.counts.accounts <"$work/answer.json")" = 2 ] || fail "the file was not read as it was made: $(cut -c1-300 "$work/answer.json")"
  api POST /backup/restore/apply "{\"uploadId\":\"$id\",\"confirm\":true,\"restoreAccess\":$access$proof}" >"$work/answer.json"
  operation=$(json operationId <"$work/answer.json")
  [ -n "$operation" ] || fail "the restore was refused: $(cut -c1-200 "$work/answer.json")"
}
ms() { date +%s%3N; }
said() { # said <state|errorCode>: what the helper says about this restore
  local line
  line=$(cat "$CONSOLE/state/restore.json" 2>/dev/null || true)
  case "$line" in *"\"operationId\":\"$operation\""*) printf '%s' "$line" | sed -n "s/.*\"$1\":\"\([a-z_]*\)\".*/\1/p" ;; esac
}
# Until the restore ends, or until the helper says <step>. What it came to is in `state`.
follow() { # follow [<step>]
  local t0 now last=''
  t0=$(ms)
  while :; do
    now=$(( $(ms) - t0 )); state=$(said state)
    if [ -n "$state" ] && [ "$state" != "$last" ]; then say "  +$((now / 1000)).$(( (now % 1000) / 100 )) s  $state"; last=$state; fi
    case "$state" in succeeded|failed|rolled_back|recovery_required|"${1:-none}") return 0 ;; esac
    [ "$now" -lt 300000 ] || fail "the restore did not end within 5 minutes (last: ${last:-the helper never took the request})"
    sleep 0.05
  done
}
copies() { ls "$DIR/backups" | grep -c -- '-before-restore\.tar\.gz$' || true; }
# How it ended, and what holds after every restore, however it ended.
ended() { # ended <state> [<reason>]
  local i=0 left why
  [ "$state:$(said errorCode)" = "$1:${2:-}" ] || fail "the restore ended as $state ($(said errorCode)), not as $1 (${2:-})"
  # The end is said before the copy is made small.
  while [ "$(systemctl is-active multitap-console.service 2>/dev/null || true)" = activating ]; do i=$((i + 1)); [ "$i" -le 120 ] || fail "the helper still works 2 minutes after the end"; sleep 1; done
  left=$( { ls -d "$CONSOLE/restoring" "$CONSOLE/half-restored" "$CONSOLE/taken" 2>/dev/null; ls "$DIR/backups" | grep -- '-before-restore' | grep -v '\.tar\.gz$'; docker ps -a --filter "name=$VOLUME-restore" --format 'container {{.Names}}'; } || true)
  [ -z "$left" ] || fail "left behind: $left"
  why=$(helper_ready) || fail "after the restore: $why"
  [ "$(health_version)" = "$version" ] || fail "the server does not answer after the restore"
  [ "$(at_extra)" = 200 ] || fail "after the restore $extra is no address of this server ($(at_extra))"
}
# The data is the backup's: its administrator signs in, its Proxmox secret opens with its vault key, and the console says
# what became of its access settings.
restored() { # restored <kept|requested>
  local i=0
  sign_in "$credentials"
  [ "$(accounts)" = "$in_backup" ] || fail "after the restore the accounts are $(accounts)"
  [ "$(vault_hash)" = "$vault_backup" ] || fail "the vault key is not the backup's"
  while :; do
    api GET /backup >"$work/answer.json"
    [ "$(json last.proxmox.state <"$work/answer.json")" != ok ] || break
    i=$((i + 1)); [ "$i" -le 30 ] || fail "the restored server does not reach Proxmox: $(json last <"$work/answer.json" | cut -c1-300)"
    sleep 1
  done
  [ "$(json last.operationId <"$work/answer.json"):$(json last.access.state <"$work/answer.json")" = "$operation:$1" ] || fail "the console does not show this restore: $(json last <"$work/answer.json" | cut -c1-300)"
}
# The data is the one from before: the same sign-in is still good, and the page that asked is told what happened.
unchanged() { # unchanged <state> <reason>
  signed_in || fail "the sign-in from before is gone although the data went back"
  [ "$(accounts)" = "$before" ] || fail "the accounts are $(accounts), not $before"
  api GET /backup >"$work/answer.json"
  [ "$(json restore.operationId <"$work/answer.json"):$(json restore.state <"$work/answer.json"):$(json restore.errorCode <"$work/answer.json")" = "$operation:$1:$2" ] || fail "the console is told $(json restore <"$work/answer.json" | cut -c1-300)"
}

# ---- 3. a new server, from the first setup ------------------------------------
compose down >/dev/null 2>&1
docker volume rm "$VOLUME" >/dev/null
multitap start >"$work/start.out" 2>&1 || { cat "$work/start.out" >&2; fail "the empty server did not start"; }
[ "$(vault_hash)" != "$vault_backup" ] || fail "the empty server has the vault key of the one before"
[ "$(at_extra)" = 403 ] || fail "the empty server knows the address of the one before ($(at_extra))"
sign_in '{"username":"admin","password":"admin"}'
code=$(setup_code)
[ -n "$code" ] || fail "no setup code in the log of the empty server"
say "a new server, and the backup restored from its first setup:"
start_restore "$code" true
follow
# With its data in place it takes the backup's addresses by itself, once the helper is done.
takes_extra; ended succeeded; restored requested
say "the accounts, the vault key, the Proxmox connection and the addresses are the backup's"

# ---- 4. an administrator's restore -------------------------------------------
add_account after-backup
kept=$(copies)
say "restored once more by its administrator, with one account added since:"
# A connection request lost while Docker sets the network up is given up after 0.2 s, not after TCP's second. The loop is
# ended in the middle of a step: that is no failure to report.
( trap - ERR; while :; do at=$(ms); if curl -fsS --connect-timeout 0.2 -m 1 -o /dev/null "$origin/healthz" 2>/dev/null; then echo "$at yes"; else echo "$at no"; fi; sleep 0.01; done ) > "$work/answers" &
asking=$!
start_restore
follow
sleep 1; kill "$asking" 2>/dev/null || true; wait "$asking" 2>/dev/null || true; asking=''
ended succeeded
! signed_in || fail "a sign-in from before the restore is still good"
restored kept
# From each first question without an answer to the next one with one.
down_ms=$(awk '$2 == "no" { if (!from) from = $1; next } from { sum += $1 - from; from = 0 } END { printf "%d", sum }' "$work/answers")
[ "$(copies)" = $((kept + 1)) ] || fail "there are $(copies) copies of the data from before, not $((kept + 1))"
copy=$(ls -t "$DIR"/backups/*-before-restore.tar.gz | head -n 1)
[ "$(stat -c '%u %a' "$copy")" = '0 600' ] || fail "the copy is not root's only: $(stat -c '%U %a' "$copy")"
tar tzf "$copy" >"$work/copy.list" || fail "the copy cannot be read"
for name in ./broker.sqlite ./vault.key; do grep -qxF "$name" "$work/copy.list" || fail "the copy has no $name"; done
[ "$(stat -c '%u %a' "$CONSOLE/last-restore.log")" = '0 600' ] || fail "last-restore.log is not root's only"
say "the account added since is gone, a copy of the data from before is kept, and the server did not answer for $down_ms ms"

# ---- 5. a restored server that does not stay up ---------------------------------
add_account added-since
before="added-since $in_backup"
say "a restored server whose process is ended each time it runs:"
start_restore
follow health_check
[ "$state" = health_check ] || fail "it ended as $state before the restored server was looked at"
server=$(compose ps -aq broker) killed='' times=0
while [ "$(said state)" = health_check ]; do
  pid=$(docker inspect -f '{{.State.Pid}}' "$server" 2>/dev/null || true)
  if [ "${pid:-0}" != 0 ] && [ "$pid" != "$killed" ] && [ "$(said state)" = health_check ]; then kill -s KILL "$pid" 2>/dev/null || true; killed=$pid times=$((times + 1)); fi
  sleep 0.1
done
follow; ended rolled_back restore_health_failed; unchanged rolled_back restore_health_failed
[ "$(stat -c '%u %a' "$DIR/restore-failed.log")" = '0 600' ] || fail "restore-failed.log is not there, or not root's only"
say "ended $times times; the data from before is back"

# ---- 6. cut off in the middle ------------------------------------------------
say "the helper killed once the copy stands, with the server stopped:"
start_restore
i=0; until ls "$DIR"/backups/*-before-restore.tar >/dev/null 2>&1; do i=$((i + 1)); [ "$i" -le 6000 ] || fail "no copy within 2 minutes"; sleep 0.02; done
systemctl kill --signal=KILL multitap-console.service
follow; ended rolled_back restore_interrupted; unchanged rolled_back restore_interrupted
say "its path unit started it again; the data from before is back"

say "the helper killed while the restored server starts, then Docker started anew, and only then the helper:"
start_restore
follow health_check
[ "$state" = health_check ] || fail "it ended as $state before it could be cut off"
systemctl stop multitap-console.path
systemctl kill --signal=KILL multitap-console.service
[ -e "$CONSOLE/restoring" ] || fail "nothing names the restore that was cut off"
systemctl restart docker
[ "$(said state)" = health_check ] || fail "the restore went on without the helper ($(said state))"
systemctl start multitap-console.path
follow; ended rolled_back restore_interrupted; unchanged rolled_back restore_interrupted
say "the data from before is back"

# ---- 7. nobody comes for the request -----------------------------------------
say "with the helper's path unit off:"
kept=$(copies)
systemctl stop multitap-console.path
start_restore
i=0
while :; do
  api GET /backup >"$work/answer.json"
  now=$(json restore.state <"$work/answer.json")
  case "$now" in failed) break ;; waiting_idle|applying) ;; *) fail "the console says $now: $(json restore <"$work/answer.json" | cut -c1-300)" ;; esac
  i=$((i + 1)); [ "$i" -le 90 ] || fail "after $i s the console still says $now"
  sleep 1
done
unchanged failed restore_helper_unavailable
systemctl start multitap-console.path
sleep 3
[ -z "$(said state)" ] && [ "$(copies)" = "$kept" ] || fail "the helper did a restore that had been called off"
why=$(helper_ready) || fail "after a request nobody came for: $why"
# Nothing holds the server any more: a sign-in and a change go through.
sign_in "$credentials"
add_account at-the-end
say "the console said so after about $i s, and nothing was restored later"

NO_COLOR=1 multitap status >"$work/status.out" 2>&1 || { cat "$work/status.out" >&2; fail "multitap status failed at the end"; }
grep -q "$version is running and answering" "$work/status.out" || { cat "$work/status.out" >&2; fail "multitap status does not see the server answering"; }
say "what the last restore printed on the machine:"
sed 's/^/    /' "$CONSOLE/last-restore.log" | cut -c1-200
say "PASS: $version restored from the first setup and by an administrator (no answer for $down_ms ms); a restored server that did not stay up, two restores cut off and one nobody came for left the data from before and a server that runs"
