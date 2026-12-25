#!/usr/bin/env bash
# The server's whole test suite on Linux, with the certificates its TLS tests ask for.
#
# Some of the server's tests only run on Linux (Unix sockets, file ownership, the root-only steps of an update),
# and the tests of a server that serves HTTPS itself need a certificate and key made for the run. This makes
# those in two private folders under the temporary directory (a localhost certificate that is its own
# authority, a key that does not belong to it, and a certificate that has expired), runs `npm test` in
# server/ with them, and removes them. Nothing is installed and no trust store is touched.
#
# Run it in the base image of the release (.github/workflows/server-tests.yml), once as an ordinary account
# and once as root: some tests need one and some the other.
#   bash tools/oss/server-tests-linux.sh          everything (about 20 minutes)
#   bash tools/oss/server-tests-linux.sh 2/4      the second of four parts; all parts together are everything
set -euo pipefail
umask 077
part=${1:-}
[[ -z $part || $part =~ ^[1-9][0-9]*/[1-9][0-9]*$ ]] || { echo "server-tests: a part is written like 2/4" >&2; exit 2; }

here=$(cd "$(dirname "$0")" && pwd)
server=$(cd "$here/../../server" && pwd)
command -v openssl >/dev/null || { echo "server-tests: openssl is needed for the TLS tests" >&2; exit 2; }
command -v node >/dev/null || { echo "server-tests: node is needed" >&2; exit 2; }
[ -d "$server/node_modules" ] || { echo "server-tests: run npm ci in server/ first" >&2; exit 2; }

tmp=$(node -e 'process.stdout.write(require("node:fs").realpathSync(require("node:os").tmpdir()))')
plain="$tmp/multitap-tls-fixture-$(openssl rand -hex 16)"
security="$tmp/multitap-tls-security-fixture-$(openssl rand -hex 16)"
work=$(mktemp -d "$tmp/multitap-tls-work-XXXXXXXX")
cleanup() { rm -rf "$plain" "$security" "$work"; }
trap cleanup EXIT
mkdir "$plain" "$security"

# A localhost certificate that is its own authority, valid for two days.
own() {
  openssl req -x509 -newkey rsa:2048 -nodes -keyout "$1/key.pem" -out "$1/cert.pem" -days 2 -subj /CN=localhost \
    -addext 'subjectAltName=DNS:localhost' >/dev/null 2>&1
}
own "$plain"
own "$security"
openssl genrsa -out "$security/wrong-key.pem" 2048 >/dev/null 2>&1
# The same key's certificate with a validity that ended long ago.
cat > "$work/ca.cnf" <<EOF
[ca]
default_ca = one
[one]
new_certs_dir = $work
database = $work/index
serial = $work/serial
default_md = sha256
policy = any
unique_subject = no
[any]
commonName = supplied
[names]
subjectAltName = DNS:localhost
EOF
: > "$work/index"
echo 01 > "$work/serial"
openssl req -new -key "$security/key.pem" -subj /CN=localhost -out "$work/expired.csr" >/dev/null 2>&1
openssl ca -batch -config "$work/ca.cnf" -selfsign -keyfile "$security/key.pem" -in "$work/expired.csr" -out "$security/expired-cert.pem" \
  -startdate 20200101000000Z -enddate 20200102000000Z -extensions names -notext >/dev/null 2>&1
chmod 600 "$plain"/* "$security"/*
for file in "$plain/cert.pem" "$plain/key.pem" "$security/cert.pem" "$security/key.pem" "$security/wrong-key.pem" "$security/expired-cert.pem"; do
  [ -s "$file" ] || { echo "server-tests: could not make ${file##*/}" >&2; exit 2; }
done

cd "$server"
export MULTITAP_TEST_TLS_DIRECTORY="$plain" MULTITAP_TEST_TLS_SECURITY_DIRECTORY="$security"
if [ -z "$part" ]; then npm test; else
  # The command of package.json with the part added, so a part never runs other tests than the whole does.
  command=$(node -p 'require("./package.json").scripts.test')
  case "$command" in "node --test "*) ;; *) echo "server-tests: package.json's test command cannot be split" >&2; exit 2 ;; esac
  bash -c "node --test --test-shard=$part ${command#node --test }"
fi
