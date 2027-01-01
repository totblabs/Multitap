# The fake `docker` of the deploy/docker/multitap tests (docker-command-fixture.mjs).
# State lives in $FAKE_ROOT: `state` (running|stopped), `volume/` (the data
# volume), `container-version` and `container.env` (the release and .env the
# container was last created with), `images` (the local release tags), `calls`,
# `copied` (the state of the server at each copy of the volume), `staged`
# (whose installers were put into it, beside which server), `backups-at-apply`
# (the copies there when a restore put its files in place), `writer` (there: a
# container that writes into the volume was left by a command that was cut off)
# and `beside` (what was done to the volume beside that one).
set -euo pipefail
F=$FAKE_ROOT
printf '%s\n' "$*" >> "$F/calls"
# FAKE_DOCKER_DOWN: the daemon does not answer. FAKE_DOCKER_RESTARTS=copy|apply|unpack|start: it ends once at that
# moment with what it runs, as in an update of Docker itself, and answers again after some calls (`away` counts them).
away=$(cat "$F/away" 2>/dev/null || echo 0)
if [ "$away" -gt 0 ]; then echo "$((away - 1))" > "$F/away"; fi
if [ -n "${FAKE_DOCKER_DOWN:-}" ] || [ "$away" -gt 0 ]; then echo 'Cannot connect to the Docker daemon' >&2; exit 1; fi
restarts_here() { if [ "${FAKE_DOCKER_RESTARTS:-}" = "$1" ] && [ ! -e "$F/restarted" ]; then : > "$F/restarted"; echo 5 > "$F/away"; exit 1; fi; }
# FAKE_CUT names the moment at which the command and everything it runs ends, as in a power cut:
# check (the staged files are looked at), copy, apply (the restored files are in place), start.
cut_here() { [ "${FAKE_CUT:-}" != "$1" ] || kill -s KILL 0; }
beside() { [ ! -e "$F/writer" ] || printf '%s\n' "$1" >> "$F/beside"; }
dotenv() { { sed -n "s/^$1=//p" "$MULTITAP_DIR/.env" | tail -n 1; } || true; }
# A path as this machine's node reads it (Git Bash hands node Windows paths).
native() { if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s\n' "$1"; fi; }
# An image from before the server access command (FAKE_NO_ACCESS_CLI names its release).
has_access_cli() { [ "${1:-$(dotenv MULTITAP_VERSION)}" != "${FAKE_NO_ACCESS_CLI:-none}" ]; } # [release]: the one in .env without it
case "$1" in
  --version) echo 'Docker version 27.0.0, build fake' ;;
  load) exit 0 ;;
  compose)
    shift
    case "$1" in
      # The plugin is there unless the test says Docker is not installed yet (install.sh then installs it).
      version) [ -z "${FAKE_NO_COMPOSE:-}" ] || [ -e "$F/compose-plugin" ] || exit 1 ;;
      pull) if [ -n "${FAKE_PULL_ERROR:-}" ]; then printf '%s
' "$FAKE_PULL_ERROR" >&2; exit 1; fi ;;
      # FAKE_NO_STOP: the server cannot be stopped, and Compose left its container as it was.
      stop|down) [ -n "${FAKE_NO_STOP:-}" ] || echo stopped > "$F/state" ;;
      start|restart) restarts_here start; echo running > "$F/state"; cut_here start ;;
      # A container is created from the release and the settings of that moment. With --no-start only
      # one that differs from the container there is made, and nothing runs then (FAKE_NO_CREATE: it cannot be made).
      # FAKE_PORT_TAKEN names a release whose container Docker makes and cannot start.
      up)
        if [[ " $* " = *" --no-start "* ]]; then
          [ -z "${FAKE_NO_CREATE:-}" ] || { printf ' Container multitap-broker-1  Recreate\nError response from daemon: no space left on device\n' >&2; exit 1; }
          [ -z "${FAKE_NO_STOP:-}" ] || exit 0
          if [ "$(dotenv MULTITAP_VERSION)" != "$(cat "$F/container-version")" ]; then echo created > "$F/state"; fi
        elif [ "$(dotenv MULTITAP_VERSION)" = "${FAKE_PORT_TAKEN:-none}" ]; then echo created > "$F/state"
        else echo running > "$F/state"; fi
        dotenv MULTITAP_VERSION > "$F/container-version"; cp "$MULTITAP_DIR/.env" "$F/container.env"; cp "$MULTITAP_DIR/compose.yaml" "$F/container.compose.yaml"
        [[ " $* " = *" --no-start "* ]] || [ "$(cat "$F/state")" = running ] || { echo 'Error response from daemon: address already in use' >&2; exit 1; } ;;
      config) echo broker; [ -z "${FAKE_OTHER_SERVICE:-}" ] || echo "$FAKE_OTHER_SERVICE" ;;
      ps) if [ "$(cat "$F/state")" = running ] || [[ " $* " != *" --status running "* ]]; then echo cid; fi ;;
      logs) if [ -f "$F/logs" ]; then cat "$F/logs"; fi ;;
      # compose run --rm --no-deps -T --entrypoint node broker /app/src/access-cli.mjs <arguments>:
      # this checkout's access-cli on the volume folder, with the environment compose.yaml gives the service.
      run)
        while [ $# -gt 0 ] && [ "$1" != /app/src/access-cli.mjs ]; do shift; done
        [ $# -gt 0 ] || exit 1
        shift
        has_access_cli || { echo "Cannot find module '/app/src/access-cli.mjs'" >&2; exit 1; }
        MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' exec "$NODE" "$(native "$FAKE_APP/test/fake-access-cli.mjs")" "$(native "$F/volume")" "$(native "$MULTITAP_DIR/.env")" "$@" ;;
    esac ;;
  image)
    case "$2" in
      # docker image ls --format '{{.Tag}}' <repository>
      ls) if [ -f "$F/images" ]; then cat "$F/images"; fi ;;
      rm) tag=${3##*:}; grep -qxF "$tag" "$F/images" || exit 1; grep -vxF "$tag" "$F/images" > "$F/images.new" || true; mv "$F/images.new" "$F/images" ;;
      inspect) [ -z "${FAKE_NO_IMAGE:-}" ] ;;
      *) exit 0 ;;
    esac ;;
  # FAKE_PULL_FAIL: the registry cannot be reached.
  pull) [ -z "${FAKE_PULL_FAIL:-}" ] || exit 1 ;;
  info) printf '%s\n' "$F" ;;
  # docker container inspect <name>, docker rm -f <name>: only the container that writes into the volume has a name.
  container) [ -e "$F/writer" ] ;;
  rm) rm -f "$F/writer" ;;
  exec) [ "$*" = 'exec cid node update/server-access-health.mjs --container-health' ] && [ "${FAKE_CHECK:-}" = pass ] || exit 1 ;;
  # docker start <name>: the container by the name it keeps.
  start) [ "$2" = multitap-broker-1 ] && [ -z "${FAKE_NO_START:-}" ] && [ "$(cat "$F/container-version")" != "${FAKE_PORT_TAKEN:-none}" ] || exit 1; echo running > "$F/state" ;;
  # docker logs --tail <lines> <name>
  logs) [ "$(cat "$F/state")" = created ] || printf 'log of %s\n' "$(cat "$F/container-version")" ;;
  # docker inspect -f <format> <id>: state, health, restart count and the image's release label.
  # A server that cannot start keeps restarting: the restart count says so at once.
  inspect)
    case "$3" in
      '{{.Name}}') echo /multitap-broker-1; exit 0 ;;
      # The image's own health check, there when a test gives FAKE_CHECK (pass or fail) for what it answers now.
      *Config.Healthcheck*) [ -z "${FAKE_CHECK:-}" ] || printf '%s\n' CMD node update/server-access-health.mjs --container-health; exit 0 ;;
      '{{.State.Running}}') if [ "$(cat "$F/state")" = running ]; then echo true; else echo false; fi; exit 0 ;;
    esac
    release=$(cat "$F/container-version" 2>/dev/null || echo "$FAKE_VERSION")
    state=$(cat "$F/state"); [ "$state" != stopped ] || state=exited
    broken=no
    [ ! -e "$F/volume/poison" ] || broken=yes
    [ "$release" != "${FAKE_BROKEN_RELEASE:-none}" ] || broken=yes
    if [ -n "${FAKE_BROKEN_POLICY:-}" ] && grep -qF "$FAKE_BROKEN_POLICY" "$F/volume/access/policy.json" 2>/dev/null; then broken=yes; fi
    # FAKE_OPENS_TO=<release>:<number>: that release opens a database up to this version only (user_version, at byte 60 of the file).
    if [ -n "${FAKE_OPENS_TO:-}" ] && [ "$release" = "${FAKE_OPENS_TO%%:*}" ] && [ "$(od -An -tu1 -j63 -N1 "$F/volume/broker.sqlite" | tr -d ' ')" -gt "${FAKE_OPENS_TO##*:}" ]; then broken=yes; fi
    # FAKE_ENDS_AGAIN names a release that answers whenever it is asked and has started once more each time.
    again=0
    if [ "$release" = "${FAKE_ENDS_AGAIN:-none}" ]; then again=$(cat "$F/again" 2>/dev/null || echo 0); echo "$((again + 1))" > "$F/again"; fi
    if [ "$broken" = yes ]; then echo "$state starting 2 $release"; else echo "$state ${FAKE_HEALTH:-healthy} $again $release"; fi ;;
  run)
    shift
    mounts=() entry='' release=''
    while [ $# -gt 0 ]; do
      case "$1" in
        --rm|-i|--read-only) shift ;;
        --network|--user|--tmpfs|--cap-drop|--security-opt|--pids-limit|--cpu-shares|--memory|--name) shift 2 ;;
        -v) mounts+=("$2"); shift 2 ;;
        --entrypoint) entry=$2; shift 2 ;;
        *) release=${1##*:}; shift; break ;;
      esac
    done
    map() {
      local m spec host target
      for m in "${mounts[@]}"; do
        spec=${m%:ro}; target=${spec##*:}; host=${spec%:*}
        [ "$host" = multitap-broker-data ] && host=$F/volume
        case "$1" in "$target"|"$target"/*) printf '%s\n' "$host${1#"$target"}"; return ;; esac
      done
      case "$1" in /app/*) printf '%s\n' "$FAKE_APP${1#/app}"; return ;; esac
      printf '%s\n' "$1"
    }
    case "$entry" in
      # docker run --rm --network none --entrypoint true <image>: can this machine run a container at all
      true) if [ -n "${FAKE_RUN_ERROR:-}" ]; then printf '%s
' "$FAKE_RUN_ERROR" >&2; exit 125; fi ;;
      # tar czf /out/<file> [options] -C /data .  (save), or
      # tar xzf - -C /data [options]              (restore, as the server's account)
      tar)
        args=(); for a in "$@"; do case "$a" in /*) args+=("$(map "$a")") ;; *) args+=("$a") ;; esac; done
        if [[ " $* " = *" -czf "* ]]; then cat "$F/state" >> "$F/copied"; else beside unpack; fi
        # FAKE_NO_UNPACK: the disk takes no copy back. FAKE_NO_SAVE: it has no room for a copy.
        case "$1" in x*) restarts_here unpack; [ -z "${FAKE_NO_UNPACK:-}" ] || exit 1 ;; *) [ -z "${FAKE_NO_SAVE:-}" ] || exit 1 ;; esac
        tar "${args[@]}" ;;
      sh)
        # sh -c '<the copy before an update or a restore>' copy /out/<file> /data [restore]: run as it is, with the
        # server's state at the moment of the copy put on record.
        # FAKE_NO_COPY: the container cannot write there. FAKE_COPY_FAILS: it ends when it is told to copy.
        # FAKE_COPY_STANDS: it copies for ever; "late": and a few seconds more when nobody waits for its copy (`copy-ended`:
        # the server's state at its end). FAKE_COPY_LACKS: a file the copy does not get.
        # FAKE_SIGNAL: what the command gets while the server is stopped.
        if [ "${3:-}" = copy ]; then
          [ -z "${FAKE_NO_COPY:-}" ] || exit 1
          copy=$(map "$4")
          if [ -n "${FAKE_COPY_FAILS:-}${FAKE_COPY_STANDS:-}" ] || [ "${FAKE_DOCKER_RESTARTS:-}" = copy ]; then
            : > "$copy.ready"; while [ -e "$copy.ready" ]; do sleep 0.02; done
            restarts_here copy
            while [ -n "${FAKE_COPY_STANDS:-}" ] && [ -e "$copy.part" ]; do sleep 0.02; done
            if [ "${FAKE_COPY_STANDS:-}" = late ]; then
              end=$((SECONDS + 4)); while [ "$(cat "$F/state")" != running ] && [ "$SECONDS" -lt "$end" ]; do :; done
              cat "$F/state" > "$F/copy-ended"
            fi
            exit 1
          fi
          export F COMMAND=$PPID
          exec sh -c 'tar() { cat "$F/state" >> "$F/copied"; [ -z "${FAKE_SIGNAL:-}" ] || kill -s "$FAKE_SIGNAL" "$COMMAND"; [ "${FAKE_CUT:-}" != copy ] || kill -s KILL 0; command tar ${FAKE_COPY_LACKS:+"--exclude=./$FAKE_COPY_LACKS"} "$@"; }; '"$2" copy "$copy" "$(map "$5")" "${6:-}"
        fi
        # sh -c "find /data ... -delete && chown ...": empties the volume as the command says
        # (owners are not tested here).
        beside empty
        d=$(map /data); script=${2%% && chown*}; (cd "$d" && eval "${script//\/data/.}") ;;
      test) case "$2" in /app/src/access-cli.mjs) has_access_cli "$release" ;; *) [ -f "$(map "$2")" ] ;; esac ;;
      node)
        args=()
        for a in "$@"; do case "$a" in /*) args+=("$(map "$a")") ;; *) args+=("$a") ;; esac; done
        # node /app/src/download-bundle.mjs stage <bundle> <downloads>: there is no bundle here. FAKE_STAGE is the
        # reason the release gives for failing, "unknown" stands for a release that does not know the action.
        if [ "${2:-}" = stage ]; then
          printf '%s beside %s %s\n' "$release" "$(cat "$F/state")" "$(dotenv MULTITAP_VERSION)" >> "$F/staged"
          case "${FAKE_STAGE:-}" in '') echo '{"staged":0,"empty":true}'; exit 0 ;; unknown) echo 'Multitap release bundle: Expected validate <bundle>' >&2; exit 1 ;; *) echo "Multitap release bundle: $FAKE_STAGE" >&2; exit 4 ;; esac
        fi
        [ "${args[1]}" != console-check ] || cut_here check
        case "${args[1]}" in apply|console-apply) ;; *) exec "$NODE" "${args[@]}" ;; esac
        beside "${args[1]}"
        ls "$MULTITAP_DIR/backups" > "$F/backups-at-apply"
        # FAKE_FAIL_APPLY: it ends in the middle, with the vault key gone.
        if [ -n "${FAKE_FAIL_APPLY:-}${FAKE_DOCKER_RESTARTS:-}" ]; then : > "$F/volume/vault.key"; restarts_here apply; printf 'ok=0\ncode=restore_staging_changed\n'; exit 2; fi
        result=0; "$NODE" "${args[@]}" || result=$?
        # FAKE_BROKEN_RESTORE: no server answers with what was restored.
        [ -z "${FAKE_BROKEN_RESTORE:-}" ] || : > "$F/volume/poison"
        cut_here apply
        exit "$result" ;;
    esac ;;
esac
