#!/usr/bin/env bash
# Sourced, not executed: generation of everything a throwaway test broker and its clients need,
# from emulator/stand/stand.env. Shared by smoke.sh (broker in Docker) and ci/stand.py (broker
# started natively), so there is exactly one place that knows users, ACL and certificate layout.
#
# Needs bash, openssl and python3 on the host; no Docker and no mosquitto_passwd.
# shellcheck shell=bash

STAND_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# STAND_ENV points at another env file; ci/test_stand_provision.py and ci/accept_direct.py set it, to check the generators on a sample.
# shellcheck source=emulator/stand/stand.env
. "${STAND_ENV:-$STAND_DIR/stand.env}"

# stand_certs <dir>: <dir>/certs/{ca.crt,ca.key,server.crt,server.key}. The SAN lists every name a
# client uses to reach the broker: the compose service, localhost, and 10.0.2.2, which is how a
# QEMU guest or an Android emulator reaches the host. Without it hostname verification fails for
# whichever name the cert wasn't made for. -extfile/-extensions works on real OpenSSL and on
# LibreSSL (macOS's system openssl); -copy_extensions only exists on the former. -CAserial is
# explicit because LibreSSL derives the serial file name from the CA path by cutting at the FIRST
# dot, so under a home directory like /Users/first.last/ it tries to write /Users/first.srl.
stand_certs() {
  local dir="$1" work
  work="$(mktemp -d)"
  mkdir -p "$dir/certs"
  openssl req -x509 -newkey rsa:2048 -days 1 -nodes \
    -keyout "$dir/certs/ca.key" -out "$dir/certs/ca.crt" \
    -subj "/CN=mes-stand-test-ca" >/dev/null 2>&1
  openssl req -newkey rsa:2048 -nodes \
    -keyout "$dir/certs/server.key" -out "$work/server.csr" \
    -subj "/CN=broker" >/dev/null 2>&1
  printf '[v3_req]\nsubjectAltName = DNS:broker,DNS:localhost,IP:127.0.0.1,IP:::1,IP:10.0.2.2\n' >"$work/san.cnf"
  openssl x509 -req -in "$work/server.csr" -CA "$dir/certs/ca.crt" -CAkey "$dir/certs/ca.key" \
    -CAserial "$dir/certs/ca.srl" -CAcreateserial -out "$dir/certs/server.crt" -days 1 \
    -extfile "$work/san.cnf" -extensions v3_req >/dev/null 2>&1
  rm -rf "$work"
}

# stand_passwd <dir> <user> <password>...: <dir>/passwd in mosquitto's PBKDF2-SHA512 format
# ($7$<iterations>$<salt>$<hash>, base64), written by the host user. Not mosquitto_passwd from a
# container: that wrote a root-owned file the host could not chmod on a Linux runner.
stand_passwd() {
  local dir="$1"
  shift
  python3 - "$dir/passwd" "$@" <<'PY'
import base64, hashlib, os, sys

path, pairs = sys.argv[1], sys.argv[2:]
lines = []
for user, password in zip(pairs[::2], pairs[1::2]):
    salt = os.urandom(12)
    digest = hashlib.pbkdf2_hmac("sha512", password.encode(), salt, 101)
    lines.append("%s:$7$101$%s$%s" % (user, base64.b64encode(salt).decode(), base64.b64encode(digest).decode()))
open(path, "w").write("\n".join(lines) + "\n")
PY
}

# One exact topic per permission, shared by edge and the broker.
stand_topics() {
  [[ "$TOPIC_ROOT" =~ ^[A-Za-z0-9._-]+(/[A-Za-z0-9._-]+)*$ &&
     "$EDGE_DESTINATION" =~ ^[0-9A-F]{16}$ && "$EDGE_SERIAL" =~ ^[0-9A-F]{16}$ ]] || return 1
  # With an Android snapshot, grant the configured pair only while the device
  # owner belongs to the branch assigned by the stand administrator.
  if [[ -n "${STAND_HIERARCHY_FILE:-}" ]]; then
    local decision
    decision="$(python3 "$STAND_DIR/hierarchy_access.py" "$STAND_HIERARCHY_FILE" \
      "$TOPIC_ROOT" "${STAND_DEVICE_USER:?set the paired Android user ID}")" || return 1
    [[ "$decision" == allow ]] || return 0
  fi
  local kind
  for kind in telemetry command; do
    echo "$TOPIC_ROOT/$kind/to/$EDGE_DESTINATION/from/$EDGE_SERIAL"
  done
}

# One filter per prefix of TOPIC_ROOT for orders addressed to this edge: the commander of any level of the
# branch may send one. Same hierarchy decision as stand_topics: nothing is granted when it says deny.
# edge reads these (rpi-app command_subscriptions builds the same list), the app login writes them.
stand_downlinks() {
  local topics prefix="" part
  topics="$(stand_topics)" || return 1
  [[ -n "$topics" ]] || return 0
  local IFS=/
  for part in $TOPIC_ROOT; do
    prefix="${prefix:+$prefix/}$part"
    echo "$prefix/command/to/$EDGE_SERIAL/from/+"
  done
}

# One topic per prefix of TOPIC_ROOT for a device configuration request (K-4, protocol/spec/config-v1.md) from the
# commander to this edge: edge reads <prefix>/config/to/<EDGE_SERIAL>/from/+ (rpi-app config_subscriptions), the app
# writes only the one with its own serial as sender, EDGE_DESTINATION: the broker refuses a request in another name.
stand_config_requests() {
  local topics prefix="" part
  topics="$(stand_topics)" || return 1
  [[ -n "$topics" ]] || return 0
  local IFS=/
  for part in $TOPIC_ROOT; do
    prefix="${prefix:+$prefix/}$part"
    echo "$prefix/config/to/$EDGE_SERIAL/from/$EDGE_DESTINATION"
  done
}

# The answer to a configuration request: edge writes it, the commander reads it.
stand_config_reply() {
  local topics
  topics="$(stand_topics)" || return 1
  [[ -n "$topics" ]] || return 0
  echo "$TOPIC_ROOT/config/to/$EDGE_DESTINATION/from/$EDGE_SERIAL"
}

# stand_broker_conf <dir> <path>: <dir>/acl and <dir>/mosquitto.conf. <path> is where the broker
# will see <dir>: /mosquitto/generated inside the container, <dir> itself for a native broker.
# STAND_BIND=<address> limits the listener to that address (make demo: 127.0.0.1); unset, the broker
# listens on every interface, which a container needs and a laptop does not.
# "stranger" is listed without any topic: once an acl_file is set, mosquitto denies everything not
# granted, and smoke.sh checks that this holds in both directions.
stand_broker_conf() {
  local dir="$1" path="$2"
  local topics topic downlinks config_requests config_reply
  topics="$(stand_topics)" || return 1
  downlinks="$(stand_downlinks)" || return 1
  config_requests="$(stand_config_requests)" || return 1
  config_reply="$(stand_config_reply)" || return 1
  cat >"$dir/acl" <<EOF
user $AUTH_USER
topic readwrite $SMOKE_ROOT/#

user $STRANGER_USER

user $EDGE_USER
topic read bench/temperature/request
topic write bench/temperature/reply
topic write bench/temperature/sample
topic write bench/temperature/sample-encrypted
EOF
  for topic in $topics; do echo "topic write $topic"; done >>"$dir/acl"
  for topic in $downlinks $config_requests; do echo "topic read $topic"; done >>"$dir/acl"
  for topic in $config_reply; do echo "topic write $topic"; done >>"$dir/acl"
  echo "user $APP_USER" >>"$dir/acl"
  printf '%s\n' "topic write bench/temperature/request" "topic read bench/temperature/reply" "topic read bench/temperature/sample" "topic read bench/temperature/sample-encrypted" >>"$dir/acl"
  for topic in $topics; do echo "topic read $topic"; done >>"$dir/acl"
  for topic in $downlinks $config_requests; do echo "topic write $topic"; done >>"$dir/acl"
  for topic in $config_reply; do echo "topic read $topic"; done >>"$dir/acl"
  cat >"$dir/mosquitto.conf" <<EOF
# Test-only broker: TLS + ACL, no persistence, no backend. Generated by emulator/stand/lib.sh.
listener $BROKER_PORT${STAND_BIND:+ $STAND_BIND}
cafile $path/certs/ca.crt
certfile $path/certs/server.crt
keyfile $path/certs/server.key

allow_anonymous false
password_file $path/passwd
acl_file $path/acl

persistence false
log_dest stdout
log_type error
log_type warning
log_type notice
log_type information
log_type subscribe
EOF
}

# stand_generate <dir> <path>: everything above plus the passwd file. World-readable on purpose:
# the mosquitto daemon drops to an unprivileged user while it is still parsing its config (after
# cafile/certfile/keyfile, before password_file and acl_file), so root-only files break it only
# partway through. Throwaway credentials, so nothing is lost.
stand_generate() {
  local dir="$1" path="$2"
  mkdir -p "$dir"
  stand_certs "$dir"
  stand_passwd "$dir" \
    "$AUTH_USER" "$AUTH_PASS" "$STRANGER_USER" "$STRANGER_PASS" \
    "$EDGE_USER" "$EDGE_PASS" "$APP_USER" "$APP_PASS"
  stand_broker_conf "$dir" "$path"
  chmod -R a+rX "$dir"
}

# stand_edge_conf <file> <host> <cafile>: the key=value file rpi-app/broker_config.cpp parses.
# <cafile> is where edge will find ca.crt: <dir>/certs/ca.crt on the host, /etc/edge/ca.crt in the image.
# serial= turns on the downlink (edge subscribes to the filters of stand_downlinks) and the configuration channel (K-4: admin=
# is the commander, EDGE_DESTINATION; state=<path> only when STAND_EDGE_STATE is set: where edge keeps the applied version). key= is written only when
# STAND_EDGE_KEY=<keyId>:<profile>:<hex> is set: with a key edge seals what it publishes and takes only sealed
# orders, so the plain e2e scenarios must not set it. Neither line is written when the hierarchy denies access.
# STAND_EDGE_PATHS: words name:host:port separated by spaces, one path= line each (written only with the topics).
# STAND_EDGE_DIRECT: addr:port for direct=, always written when set; edge refuses it without a key.
stand_edge_conf() {
  local topics topic key="${STAND_EDGE_KEY:-}"
  topics="$(stand_topics)" || return 1
  [[ -z "$key" || "$key" =~ ^[0-9]+:(AES-128-GCM|AES-256-GCM|ChaCha20-Poly1305):[0-9A-Fa-f]+$ ]] || return 1
  cat >"$1" <<EOF
host=$2
port=$BROKER_PORT
user=$EDGE_USER
password=$EDGE_PASS
cafile=$3
topic_root=$TOPIC_ROOT
client_id=edge
EOF
  for topic in $topics; do echo "publish_topic=$topic"; done >>"$1"
  [[ -n "$topics" ]] || return 0
  echo "serial=$EDGE_SERIAL" >>"$1"
  echo "admin=$EDGE_DESTINATION" >>"$1"
  [[ -z "${STAND_EDGE_STATE:-}" ]] || echo "state=$STAND_EDGE_STATE" >>"$1"
  local path; for path in ${STAND_EDGE_PATHS:-}; do echo "path=$path"; done >>"$1"
  [[ -z "${STAND_EDGE_DIRECT:-}" ]] || echo "direct=$STAND_EDGE_DIRECT" >>"$1"
  [[ -z "$key" ]] || echo "key=$key" >>"$1"
}

# stand_app_conf <file> <host>: broker.properties for the Android app (its StandBrokerConfig).
# ca.crt is pushed next to it. <host> is how the emulator reaches the broker: 10.0.2.2.
stand_app_conf() {
  cat >"$1" <<EOF
host=$2
port=$BROKER_PORT
user=$APP_USER
password=$APP_PASS
EOF
}

# stand_provision_conf <file> <host>: provision.properties for the app's debug-only StandProvisioner, pushed next
# to broker.properties. The app enrols itself from it through the same EnrollmentManager as the code screen.
# What it says, all from stand.env:
#   networkId / root   first segment of TOPIC_ROOT ("mesh-a"), what the app calls the network; hierarchyPath is the rest
#   role=commander     the phone that reads the whole branch's telemetry; override with STAND_APP_ROLE
#   serial             EDGE_DESTINATION in decimal: the recipient of the stand's telemetry frames is the commander's device
#   userId             STAND_APP_USER_ID, default 1000: not the 1001 that tests/e2e frames carry, that is the soldier
#   keyId/algorithm/keyHex   a fresh AES-256 key per run (override: STAND_NETWORK_KEY_HEX); the stand's frames are
#                      plain 54-byte ones, so nothing decrypts with it yet, but enrolment needs a key
#   binding=lenient    the app database is wiped per scenario and holds no device -> user binding for EDGE_SERIAL
#                      (user 1001), and the stand has no way to seed one, so strict binding would drop every
#                      frame. Drop this line once the stand registers the device.
stand_provision_conf() {
  [[ "$TOPIC_ROOT" =~ ^[A-Za-z0-9._-]+(/[A-Za-z0-9._-]+)*$ && "$EDGE_DESTINATION" =~ ^[0-9A-F]{16}$ ]] || return 1
  local network="${TOPIC_ROOT%%/*}" hierarchy="" serial user role key
  if [[ "$TOPIC_ROOT" == */* ]]; then
    hierarchy="${TOPIC_ROOT#*/}"
  fi
  serial="$(python3 -c 'import sys; print(int(sys.argv[1], 16))' "$EDGE_DESTINATION")"
  user="${STAND_APP_USER_ID:-1000}"
  role="${STAND_APP_ROLE:-commander}"
  key="${STAND_NETWORK_KEY_HEX:-$(python3 -c 'import secrets; print(secrets.token_hex(32))')}"
  [[ "$user" =~ ^[1-9][0-9]*$ && "$role" =~ ^(commander|fighter)$ && "$key" =~ ^[0-9a-fA-F]{64}$ ]] || return 1
  cat >"$1" <<EOF
role=$role
networkId=$network
userId=$user
serial=$serial
root=$network
hierarchyPath=$hierarchy
keyId=1
algorithm=AES_256_GCM
keyHex=$key
brokerHost=$2
brokerPort=$BROKER_PORT
binding=lenient
EOF
}
