# Docker 배포 (브로커)

Multitap 브로커(관리자 페이지, 인증 중계, 다운로드 서버)를 Docker Compose로 운영하는 방법입니다. 이미지에는 Windows 클라이언트·Host 설치 EXE와 Android APK(3개 ABI)가 함께 들어 있습니다. 첫 시작 때 이 파일들이 데이터 볼륨으로 복사되고, 클라이언트·Host·휴대폰은 이 서버의 `/get/client`, `/get/host`, `/get/android`와 업데이트 목록에서 받습니다.

배포자의 도메인을 기본값으로 쓰지 않습니다. 각 설치는 자신의 주소를 씁니다: 도메인과 인증서가 있으면 HTTPS, 같은 네트워크에서만 쓰면 서버 IP로 HTTP, 또는 둘 다. 자체 업데이트 도구가 있는 Linux 직접 설치(systemd)는 이 문서와 별개이며 그대로 동작합니다.

## 준비물

- Linux 서버, Docker Engine, Docker Compose 플러그인(`docker compose`).
- HTTPS를 쓸 때만: 공개 도메인과 TLS 인증서. 보통 리버스 프록시(nginx, Caddy 등)에서 TLS를 끝냅니다.
- 포트: 브로커 TCP 18480, UDP 미디어 18481(방화벽과 공유기에서 열기).

| 입력 위치 | HTTPS 예시 | HTTP 예시 (같은 네트워크) |
| --- | --- | --- |
| 관리자 페이지의 **서버 접속 설정** | `https://vdi.example.com` | `http://192.168.0.10:18480` |
| Windows 앱·Android 앱의 서버 주소 | `https://vdi.example.com` | `HTTP`를 고르고 `192.168.0.10:18480` |
| 관리자 페이지 | `https://vdi.example.com` | `http://192.168.0.10:18480` |
| 리버스 프록시 업스트림 | `http://127.0.0.1:18480` (같은 서버) | 없음 |
| Proxmox 연결 설정의 Proxmox 주소 | 실제 Proxmox 관리 주소, 예: `https://pve.example.com:8006` | 같음 |

## 처음 시작

1. `compose.yaml`과 `.env.example`이 있는 폴더에서 설정 파일을 만들고, `.env`에 서버의 IP를 넣습니다.

   ```sh
   cp .env.example .env
   sed -i 's/^MULTITAP_SERVER_ADDRESS=.*/MULTITAP_SERVER_ADDRESS=192.168.0.10/' .env
   ```

2. 이미지를 받고 시작합니다.

   ```sh
   docker compose pull && docker compose up -d
   ```

3. 브라우저로 `http://192.168.0.10:18480` 을 엽니다. 첫 설정 화면이 바로 나옵니다.

   `admin` / `admin`으로 로그인하고, 화면이 묻는 1회용 설정 코드를 넣습니다. 코드와 열 주소는 서버 로그에 함께 나옵니다.

   ```sh
   docker compose logs broker | grep initial_setup
   ```

   컨테이너가 다시 시작될 때마다 새 코드가 나옵니다. 새 아이디와 비밀번호를 정하면 Proxmox 연결 화면으로 갑니다. 이 주소는 접속 주소를 정하기 전까지 처음 설정에만 쓰이고, 앱·Host 연결과 다운로드는 거절됩니다.

4. 접속 주소를 정합니다. 관리자 페이지의 **설정 → 서버 접속 설정**에 HTTPS 주소나 HTTP 주소를 넣고 **연결 테스트**, **변경 저장**을 누릅니다.

   서버가 정책을 데이터 볼륨(`access/`)에 저장하고 스스로 적용합니다. 접속 중인 연결을 끊고 같은 컨테이너에서 다시 시작한 뒤, 새 주소로 자기 자신에게 닿는지 확인합니다. 닿지 못하면 이전 설정으로 돌아갑니다([서버 접속 주소 관리](server-access-v1.md#docker-compose-설치-스스로-관리)).

   - HTTPS만: `https://vdi.example.com`. 프록시가 같은 서버에 있으면 아래 5번을 함께 저장합니다. 바깥에서 직접 오는 연결을 막으려면 `.env`의 `MULTITAP_PUBLISH_PORT=127.0.0.1:18480`으로 바꾸고 `docker compose up -d`를 실행합니다.
   - HTTP만: [HTTP로 쓰기](#http로-쓰기-인증서-없이).
   - 둘 다: 두 주소를 모두 넣습니다. 같은 계정과 데스크톱을 씁니다.

   주소, 기본 서버 주소, 신뢰할 프록시 IP, 공인 IP 따라가기는 이 화면에서만 정합니다. `.env`에 남는 것은 컨테이너가 스스로 알 수 없는 값입니다: 서버 IP(`MULTITAP_SERVER_ADDRESS`)와 Docker가 게시하는 포트(`MULTITAP_PUBLISH_PORT`, `MULTITAP_UDP_PUBLISH_PORT`).

5. (HTTPS 프록시) 프록시를 신뢰하게 합니다. 같은 서버의 프록시가 보낸 요청은 컨테이너에서 `127.0.0.1`이 아니라 Docker 네트워크 게이트웨이 주소로 보입니다. 이 주소를 믿지 않으면 프록시를 거친 요청이 `403 http_disabled`로 거절됩니다.

   서버 접속 설정의 **신뢰할 프록시 IP**에서 **프록시가 이 서버에 있어요**를 누르면 그 게이트웨이 주소가 목록에 들어갑니다. HTTPS 주소와 함께 저장합니다.

   프록시가 다른 서버에 있으면 그 서버의 주소를 넣습니다. `docker compose down`으로 네트워크를 지웠다면 게이트웨이가 바뀔 수 있으니 다시 확인합니다.

6. 상태를 확인합니다.

   ```sh
   docker compose ps
   curl -fsS https://vdi.example.com/healthz      # 또는 http://192.168.0.10:18480/healthz
   ```

처음부터 주소를 알면 1번에서 `.env`의 `MULTITAP_PUBLIC_ORIGIN`이나 `MULTITAP_HTTP_ORIGIN`(`MULTITAP_ALLOW_INSECURE_HTTP=1`과 함께)에 넣어 시작할 수 있습니다. 이때도 브라우저로 그 주소를 열면 첫 설정 화면이 나옵니다. 이 줄들은 아무것도 저장하지 않은 서버의 시작값입니다. 서버 접속 설정에서 한 번 저장하면 읽지 않습니다.

관리자 페이지에 들어갈 수 없게 되면 서버의 명령으로 같은 정책을 읽고 씁니다. `deploy/docker/install.sh`로 설치한 서버는 `sudo multitap address`가 이 일을 합니다.

```sh
docker compose run --rm --no-deps -T --entrypoint node broker /app/src/access-cli.mjs show
docker compose run --rm --no-deps -T --entrypoint node broker /app/src/access-cli.mjs set http://192.168.0.10:18480
docker compose restart broker
```

관리자 페이지 모니터링의 날짜는 `.env`의 `TZ`(IANA 이름, 예: `Asia/Seoul`)를 따르고, 비워 두면 UTC입니다. `deploy/docker/install.sh`로 설치하면 `.env`를 새로 만들 때 서버의 시간대를 넣습니다.

## HTTP로 쓰기 (인증서 없이)

> **HTTP는 암호화하지 않습니다.** 로그인 비밀번호, 원격 화면, 키 입력이 그대로 네트워크에 흐릅니다. 믿을 수 있는 내부망에서 쓰세요. 공유기 포트 전달로 밖에서 HTTP로 접속하는 것도 동작하지만 그 내용이 인터넷을 그대로 지나갑니다. 밖에서 쓸 때는 HTTPS를 권합니다.

서버 접속 설정의 HTTP 주소에 `http://192.168.0.10:18480`을 넣고 저장합니다.

- HTTPS 주소와 함께 둘 수 있습니다. 같은 컨테이너 포트가 프록시의 HTTPS와 내부망의 HTTP를 함께 받습니다. `compose.direct-https.yaml`(브로커 자체 TLS)에서는 함께 쓸 수 없습니다.
- 서버 IP로 만든 주소의 포트는 게시 포트와 같아야 합니다. 게시는 `.env`의 `MULTITAP_PUBLISH_PORT=0.0.0.0:18480`(모든 IPv4 주소)으로 합니다. `18480`만 쓰면 IPv6 연결이 Docker를 거쳐 게이트웨이 주소로 들어와, 신뢰한 프록시처럼 보일 수 있습니다. 서버 방화벽이 있으면 TCP 18480을 엽니다.
- 주소는 4개까지 넣을 수 있습니다. 적은 주소로만 접속되고, 다른 주소는 `origin_not_allowed`로 막힙니다.
- 밖에서 공인 IP로 들어오게 하려면 공유기에서 TCP 18480을 이 서버로 전달하고, HTTP 주소의 **공인 IP 따라가기**를 켭니다. 서버가 공인 IP를 HTTP 주소로 등록하고 10분마다 확인해 바뀌면 따라갑니다. 다른 HTTP 주소가 하나 있어야 켤 수 있습니다.
- Windows 앱: 서버 설정 → `HTTP` → 주소 `192.168.0.10:18480` → 연결 테스트 → 확인 창의 **이 주소에 HTTP 사용** → 저장. 동의는 그 주소·포트에만 적용됩니다.
- 서버 로그에 `cleartext_http_enabled` 경고가 시작할 때마다 남습니다.

### 리버스 프록시 예 (nginx)

```nginx
map $http_upgrade $connection_upgrade { default upgrade; '' close; }
server {
  listen 443 ssl;
  server_name vdi.example.com;
  ssl_certificate     /etc/ssl/vdi.example.com/fullchain.pem;
  ssl_certificate_key /etc/ssl/vdi.example.com/privkey.pem;
  client_max_body_size 64m;
  location / {
    proxy_pass http://127.0.0.1:18480;
    proxy_http_version 1.1;
    proxy_set_header Host $host;
    proxy_set_header X-Forwarded-Proto https;
    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;
    proxy_set_header Upgrade $http_upgrade;
    proxy_set_header Connection $connection_upgrade;
    proxy_buffering off;
    proxy_read_timeout 1h;
  }
}
```

원격 화면과 Host 연결은 WebSocket을 쓰므로 `Upgrade`/`Connection` 전달과 긴 읽기 시간이 필요합니다.

프록시 없이 브로커가 직접 TLS를 쓰려면 `.env`에 `COMPOSE_FILE=compose.direct-https.yaml`, `MULTITAP_VERSION`, `MULTITAP_TLS_DIRECTORY`(cert.pem, key.pem; `1000:1000`이 읽을 수 있고 다른 사용자가 쓸 수 없게)를 넣습니다. 인증서는 운영자가 준비합니다. 두 파일을 새 인증서로 바꾸면 10분 안에 다시 시작하지 않고 쓰기 시작합니다. 컨테이너 헬스체크가 공인 CA로 인증서를 확인하므로 자체 서명 인증서는 `unhealthy`로 표시됩니다.

## UDP 미디어

브로커는 직접 설치와 같은 UDP 18481에서 미디어 중계를 시작하고, Compose가 이 포트를 서버에 게시합니다. 앱과 Host는 각자 자기가 접속한 서버 주소의 호스트와 게시된 UDP 포트로 보냅니다. Compose가 그 포트를 컨테이너에 알려 줍니다(`MULTITAP_UDP_PUBLISHED_PORT`). 따로 적을 주소는 없습니다. 화면과 소리를 이 경로로 보낼지는 서버 접속 설정의 **UDP 화면 전송**에서 켜고 끕니다. 새로 설치한 서버는 켜져 있고, `.env`에 `MULTITAP_UDP_MEDIA`가 있으면 그 값이 정합니다.

1. 서버 방화벽에서 UDP 18481을 엽니다.
2. 밖에서 접속한다면 공유기에서 이 서버로 UDP 18481을 전달합니다(TCP 443과 별도).

UDP가 닿지 않으면 연결은 WebSocket(HTTPS 또는 HTTP)으로 그대로 동작합니다. 다음 경우에는 UDP를 쓰지 않습니다.

- **UDP 화면 전송**을 꺼 두었을 때
- UDP 포트가 루프백(`127.0.0.1`)에만 게시돼 있을 때
- 접속 주소가 IPv6 숫자 주소일 때
- HTTPS 주소가 UDP를 전달하지 않는 다른 서버의 프록시나 터널을 가리킬 때
- 아래 두 목록 중 하나만 설정했을 때

Linux는 UDP 버퍼를 보통 0.4 MB까지만 내줍니다. 그러면 게임처럼 빠르게 바뀌는 화면이 순간순간 끊길 수 있고, 서버 접속 설정에 "UDP 버퍼가 작아요"가 보입니다. 설치 명령으로 설치한 서버는 `multitap` 명령이 한도를 올립니다. Compose를 직접 운영하면 서버에서(Proxmox CT 안의 서버는 노드 셸에서) 다음을 실행한 뒤 `docker compose restart broker`를 실행합니다.

```sh
sysctl -w net.core.rmem_max=8388608 net.core.wmem_max=8388608
printf 'net.core.rmem_max = 8388608\nnet.core.wmem_max = 8388608\n' > /etc/sysctl.d/90-multitap-udp.conf
```

UDP를 받을 주소가 접속 주소와 다르면 `.env`에 따로 적고 `docker compose up -d`를 실행합니다. 두 목록과 `MULTITAP_UDP_MEDIA=on`을 모두 적습니다.

```sh
MULTITAP_UDP_HOST_RELAYS=udp.example.com:18481
MULTITAP_UDP_CLIENT_RELAYS=udp.example.com:18481
MULTITAP_UDP_MEDIA=on
```

목록 없이 `MULTITAP_UDP_MEDIA=off`를 넣으면 UDP 경로는 확인만 하고 화면은 WebSocket으로 보냅니다. 바깥 포트를 바꾸려면 `MULTITAP_UDP_PUBLISH_PORT`를 바꿉니다. Host가 같은 내부망에 있으면 관리자 페이지의 **서버 접속 설정** 화면에서 **같은 내부망의 Host**에 서버의 내부 IPv4 주소를 넣고 저장합니다. Host는 공유기를 돌지 않고 그 주소로 오고, 닿지 않으면 외부 접속 주소로 갑니다. `.env`에 `MULTITAP_HOST_ROUTE`가 있으면 그 값이 정하고, 화면에서는 바꿀 수 없습니다. HTTPS를 다른 기계(nginx 같은 프록시)가 받으면 아래 칸에 그 기계의 내부 주소도 넣습니다. Host의 연결 채널은 그 기계로, UDP 화면과 소리는 서버 주소로 갑니다(`.env`에서는 `MULTITAP_HOST_CHANNEL_ROUTE`).

지금 상태는 서버 접속 설정의 **UDP 화면 전송**에 나옵니다. 미디어는 브로커의 중계를 거칩니다. 브로커는 STUN 서버에 접속하지 않습니다.

## 서버가 스스로 연결하는 곳

| 연결하는 곳 | 언제, 왜 | 끄는 방법 |
| --- | --- | --- |
| `github.com`(프로젝트의 릴리스) | 관리자 페이지가 열려 있는 동안 최대 10분에 한 번, 서버 자동 업데이트를 켜 두면 30분에 한 번, 서명된 새 버전 정보 확인 | `.env`에 `MULTITAP_DOCKER_UPDATE_FEED=off` |
| `https://1.1.1.1/cdn-cgi/trace` | 공인 IP 따라가기가 켜져 있을 때만 10분마다, 서버의 공인 IPv4 확인 | 서버 접속 설정에서 공인 IP 따라가기 끄기 |
| 연결한 Proxmox | 데스크톱 목록, 전원, Console | 둘 이상이면 관리자 페이지 **Proxmox 연결**의 **쓰지 않음**. 하나면 Proxmox에서 Multitap 연동 사용자를 지우면 끊김 |
| 저장한 자기 주소 | 서버 접속 설정을 저장한 직후, 새 주소로 자기 자신에게 닿는지 확인 | (저장할 때만) |

`install.sh`, `multitap update`, 관리자 페이지의 서버 업데이트(도우미)는 실행할 때 `github.com`·`raw.githubusercontent.com`(버전 확인, `compose.yaml`과 `multitap`), `ghcr.io`(이미지), `download.docker.com`(Docker가 없을 때)에서 받습니다. `install.sh`는 밖에서 접속하는 주소를 묻기 위해 공인 IP를 한 번 확인합니다.

## 업데이트

관리자 페이지 **업데이트** 화면이 실행 중인 버전과 새 버전 여부를 보여줍니다.

설치 명령(`install.sh`)으로 만든 서버는 그 화면의 **업데이트** 버튼으로 올립니다(console-update-v1). 일은 설치 명령이 함께 깐 도우미가 서버 컴퓨터에서 `multitap update`와 똑같이 합니다.
- 브로커는 Docker나 root에 닿지 않습니다. `/opt/multitap/console/request`(브로커 계정의 폴더)에 요청 파일 하나를 남기고, `/opt/multitap/console/state`(root 폴더, 읽기 전용으로 마운트)에서 결과를 읽습니다.
- systemd 경로 단위 `multitap-console.path`가 요청을 보고 `multitap console-run`(`multitap-console.service`)을 한 번 실행합니다.
- 도우미는 요청을 만든 버전이 지금 실행 중이고, 요청한 버전이 그보다 새 버전이면서 GitHub가 말하는 공개 최신 버전일 때만 올립니다. 다른 버전, 예전 버전, 다른 명령은 하지 않습니다. 진행 단계와 끝난 결과(성공, 되돌림, 실패 이유)는 관리자 페이지에 나오고, 출력 전체는 `/opt/multitap/console/last-update.log`(root만)에 남습니다.
- **서버 자동 업데이트** 스위치(처음에는 꺼짐, server-auto-update-v1)를 켜 두면 브로커가 같은 요청을 스스로 남깁니다. 언제 하는지는 [가이드 8장](guide/08-업데이트.md#서버-자동-업데이트)에 있습니다.
- 도우미는 `multitap update`·`status`·`start`·`restart`가 설치하거나 고칩니다. 화면에 버튼 대신 명령이 보이는 서버는 `sudo multitap update`를 한 번 실행하면 그다음부터 버튼으로 됩니다.

업데이트의 순서:
1. 서버가 실행되는 동안 새 이미지와 `compose.yaml`을 받고, 새 버전의 설치 파일을 데이터 볼륨에 넣고, 백업할 자리가 있는지 확인하고, 새 컨테이너를 만들 준비를 합니다. 여기서 실패하면 지금 서버는 그대로입니다.
2. 서버를 멈추고 데이터를 `/opt/multitap/backups/multitap-data-<버전>-<날짜>-<시각>-before-update.tar.gz`로 복사한 뒤 새 컨테이너를 시작합니다. 서버가 없는 시간은 보통 1초쯤이고, 데이터가 크거나 디스크가 느리면 더 걸립니다. 보던 화면은 멈췄다가 이어집니다.
3. 새 버전이 응답하지 않거나, 응답한 뒤 몇 초 안에 다시 멈추거나, 백업을 못 하면 앞 버전의 설정으로 돌아가 다시 실행합니다. 복사가 10분 안에 끝나지 않아도 같습니다(`MULTITAP_COPY_LIMIT=<초>`로 늘림). 되돌린 새 버전이 남긴 기록의 마지막 부분은 `/opt/multitap/update-failed.log`(root만)에 있습니다.

서버가 멈춘 동안 터미널이 닫히거나 Ctrl+C를 눌러도 새 버전을 시작할 때까지 계속합니다. 업데이트, `multitap backup`, `restore`, `address <주소>`는 한 번에 하나만 하고, 다른 하나가 진행 중이면 끝나기를 기다립니다(20분까지).

Compose를 직접 운영하면 화면에 변경 내역과 실행할 명령이 나옵니다. 브로커가 직접 이미지를 받거나 재시작하지는 않습니다.

```sh
sed -i '/^MULTITAP_VERSION=/d' .env && echo 'MULTITAP_VERSION=1.1.1' >> .env
docker compose pull && docker compose up -d
```

- 새 버전 정보는 프로젝트 GitHub Releases의 `server-updates-docker.json`에서 읽습니다. 피드 주소: `https://github.com/totblabs/Multitap/releases/latest/download/server-updates-docker.json`. 서버 업데이트용 Ed25519 키로 서명돼 있고, 브로커는 고정된 공개 키로 서명을 확인한 뒤에만 표시합니다. 서명이 맞지 않으면 "릴리스 서명이 맞지 않아 무시했어요"가 나옵니다.
- 관리자 페이지가 열려 있는 동안 최대 10분에 한 번(서버 자동 업데이트를 켜 두면 페이지가 닫혀 있어도 30분에 한 번) 확인하고, **업데이트 확인** 버튼은 바로 확인합니다. 바깥으로 나가는 확인을 끄려면 `MULTITAP_DOCKER_UPDATE_FEED=off`, 같은 서명 파일의 다른 https 주소를 쓰려면 그 주소를 넣습니다.
- 데이터 볼륨(`multitap-broker-data`)에 계정, 배정, `vault.key`, 다운로드가 있습니다. 이미지를 바꿔도 그대로 남습니다. `docker compose down -v`나 볼륨 삭제는 하지 않습니다.
- 새 이미지는 시작할 때 자신의 설치 파일 중 볼륨에 없는 것만 더합니다. 이전 설치 파일은 제품마다 최신 버전 10개까지 두고, 더 오래된 것은 지웁니다. 변경 내용은 모두 남습니다([규칙](#시작할-때-볼륨에-더하는-규칙)). 한 번 확인한 파일은 `downloads/.verified-installers.json`에 적어 두고, 크기나 시각이 바뀌지 않았으면 다시 읽지 않습니다.
- 업데이트에는 빈 디스크 공간이 보통 1 GB 남짓 필요합니다(update-space-v1): 새 이미지(받은 것과 푼 것, 설치 파일의 두 배와 약 400 MB), 볼륨에 넣는 설치 파일, 업데이트 전 복사본(설치 파일을 뺀 데이터의 두 배). 남은 공간이 그보다 적으면 관리자 페이지 홈의 **지금 할 일**과 `multitap status`가 설치 파일이 쓰는 크기와 함께 알려 줍니다.
- 이미지는 GitHub Release마다 Actions가 linux/amd64로 만들어 `ghcr.io/totblabs/multitap-broker:<버전>`과 `:latest`로 올립니다. 릴리스 순서는 [docs/releasing.md](releasing.md)에 있습니다.
- `docker compose pull`은 레지스트리의 태그를 받습니다. 태그 자체는 서명 대상이 아닙니다.

## 복원

설치 명령(`install.sh`)으로 만든 서버는 관리자 페이지 **설정 → 백업·복원**에서 올린 백업 파일(`.mtbk`)을 그 화면에서 복원합니다(console-restore-v1). 첫 관리자 계정 화면의 **백업에서 복원**도 같습니다. 일은 업데이트와 같은 도우미가 합니다.
- 브로커가 파일을 풀고 검사해 데이터베이스와 `vault.key`를 데이터 볼륨의 작업 폴더에 준비합니다. 진행 중인 작업(Host 업데이트, 전원 작업 등)을 2분까지 기다린 뒤 연결을 끝내고 `/opt/multitap/console/request`에 요청 파일 하나를 남깁니다. 요청에는 작업 번호, 버전, 두 파일의 크기와 SHA-256만 있고 경로·주소·비밀은 없습니다.
- 도우미는 서버가 실행되는 동안 두 파일이 요청과 같은지 봅니다. 그다음 서버를 멈추고 데이터를 `/opt/multitap/backups/multitap-data-<버전>-<날짜>-<시각>-before-restore.tar`로 복사합니다. 되돌릴 수 있는 복사본이 디스크에 있을 때만 두 파일을 바꾸고 서버를 시작합니다. 접속 설정(`access/`)과 다운로드는 그대로 둡니다. 끝나면 복사본을 `.tar.gz`로 줄이고, 이 복사본은 자동으로 지우지 않습니다.
- 복사하지 못하면 아무것도 바꾸지 않습니다. 두 파일을 넣지 못했거나 복원한 서버가 응답하지 않으면 복사본을 되돌리고 서버를 켭니다. 결과와 까닭은 관리자 페이지에 나옵니다. 출력 전체는 `/opt/multitap/console/last-restore.log`, 응답하지 않은 서버의 기록은 `/opt/multitap/restore-failed.log`에 있습니다(둘 다 root만).
- 중간에 끊기면(정전 등) `/opt/multitap/console/restoring`이 남습니다. systemd 경로 단위가 그것을 보고 도우미를 다시 시작하고, 도우미는 새 일을 하기 전에 복원 전 데이터로 되돌리고 서버를 켭니다.
- 복사본도 되돌리지 못했으면 서버를 켜지 않고 `/opt/multitap/console/half-restored`를 남깁니다. `multitap status`가 되돌릴 명령을 알려 주고, 그 전에는 `multitap start` 같은 명령이 반쯤 바뀐 데이터로 서버를 켜지 않습니다.
- Compose를 직접 운영하는 설치에는 도우미가 없습니다. 화면에 버튼 대신 명령이 보이는 서버는 `sudo multitap status`를 한 번 실행하면 그다음부터 화면에서 됩니다.

관리자 페이지를 열 수 없거나 `multitap backup` 복사본을 되돌릴 때는 서버에서 `sudo multitap restore <파일>`을 실행합니다.

## 소스에서 빌드

```sh
docker compose -f compose.yaml -f compose.build.yaml up -d --build
```

`.env`에 `COMPOSE_FILE=compose.yaml:compose.build.yaml`을 넣으면 `-f` 없이 같은 동작을 합니다. 이미지 버전은 `server/package.json`입니다.

빌드에는 `server/release-bundle/`에 검증된 다운로드 번들이 있어야 합니다. 없거나 맞지 않으면 빌드가 실패합니다.

- 다운로드 없는 개발용 이미지: 공개 저장소의 `server/release-bundle/`은 설치 파일이 없는 빈 번들입니다. `.env`에 `MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true`를 넣고 빌드합니다. 이 설정이 없으면 빌드가 실패합니다. 기존 볼륨의 다운로드는 지워지지 않습니다.
- 공개 이미지와 같은 번들: 릴리스에 첨부된 번들 압축 파일(`multitap-release-bundle-<버전>.tar.gz`)을 `server/release-bundle/`에 풉니다.

  ```sh
  rm -rf server/release-bundle && mkdir server/release-bundle && tar -xzf multitap-release-bundle-<버전>.tar.gz -C server/release-bundle
  ```

- 빈 번들을 새로 만들 때(Node 없이):

  ```sh
  mv server/release-bundle server/release-bundle.previous
  mkdir -p /tmp/multitap-empty && echo '[]' > /tmp/multitap-empty/releases.json
  docker run --rm -u "$(id -u):$(id -g)" -v "$PWD/server:/w" -v /tmp/multitap-empty:/in:ro -w /w \
    node:24-bookworm-slim node src/download-bundle.mjs create /in/releases.json /in release-bundle --allow-empty
  ```

## 다운로드 번들 만들기 (배포 준비자)

검증된 파일을 한 폴더에 모아서 만듭니다. 공개 릴리스는 같은 도구를 GitHub Actions가 실행합니다([docs/releasing.md](releasing.md)).

- Windows: `Multitap-<버전>-windows-x64.exe`, `Multitap-Host-<버전>-windows-x64.exe`와 빌드 영수증 `.exe.json`.
- Android: `Multitap-<버전>-android-<abi>.apk` 3개(arm64-v8a, armeabi-v7a, x86_64)와 `tools/verify-android-release.ps1`이 쓴 `.verification.json`.
- 목록 `multitap-release-input.json`.

목록 JSON 예시(크기·SHA-256은 실제 값):

```json
[
  { "product": "client", "version": "1.1.0", "filename": "Multitap-1.1.0-windows-x64.exe", "size": 1, "sha256": "…", "signature": "…", "changelog": "…" },
  { "product": "host", "version": "1.1.0", "filename": "Multitap-Host-1.1.0-windows-x64.exe", "size": 1, "sha256": "…", "signature": "…" },
  { "product": "android-client", "version": "1.1.0", "abi": "arm64-v8a", "format": "apk", "filename": "Multitap-1.1.0-android-arm64-v8a.apk", "size": 1, "sha256": "…" },
  { "product": "android-client", "version": "1.1.0", "abi": "armeabi-v7a", "format": "apk", "filename": "Multitap-1.1.0-android-armeabi-v7a.apk", "size": 1, "sha256": "…" },
  { "product": "android-client", "version": "1.1.0", "abi": "x86_64", "format": "apk", "filename": "Multitap-1.1.0-android-x86_64.apk", "size": 1, "sha256": "…" }
]
```

기존 `server/release-bundle/`을 다른 이름으로 옮긴 뒤 실행합니다. 도구는 기존 번들을 덮어쓰지 않습니다.

```sh
node tools/release/github-release-bundle.mjs bundle <모은 폴더> server/release-bundle
```

도구가 확인하는 것:

- Windows EXE: 크기와 SHA-256, 빌드 영수증의 내장 파일 목록, 그리고 소스에 고정된 공개키로 릴리스 서명을 검사합니다. 직접 빌드한 설치 파일은 자신의 키로 서명하고 고정 공개키를 바꿔야 통과합니다.
- APK: 크기와 SHA-256, 검증 영수증의 서명·내용 검사 결과와 서명자.
- 번들: 클라이언트, Host, Android 세 ABI가 모두 있어야 하고 APK 서명자는 하나여야 합니다. 출력 폴더는 새 폴더만 받으며 기존 번들을 덮어쓰지 않습니다.

번들에는 설치 파일, 고정 필드만 남긴 영수증(`.receipt.json`), `releases.json`, `bundle.json`만 들어갑니다. 이미지 빌드(`RUN … validate`)와 컨테이너 시작(`seed`)이 모든 파일의 크기, SHA-256, 영수증을 다시 확인합니다. 번들을 손으로 고치면 빌드가 실패합니다. 이 검사는 무결성과 빌드 출처 확인이며 코드 서명 인증서가 아닙니다.

### 시작할 때 볼륨에 더하는 규칙

- 볼륨의 `downloads/`에 없는 릴리스만 더하고, 남는 파일과 목록 항목은 바꾸지 않습니다. 같은 이름에 다른 내용이 있으면 계정 준비 전에 시작을 멈춥니다.
- 목록에는 제품마다(Android는 ABI마다) 최신 버전 10개와 지금 이미지의 릴리스가 남습니다. 더 오래된 설치 파일과 볼륨에 없는 파일은 목록에서 빠지고(로그의 `droppedReleases`), 그 버전의 변경 내용은 남습니다.
- 목록에서 빠진 파일은 `downloads/.leaving-installers.json`에 적어 두고, 서버가 응답하기 시작한 뒤 하나씩 지웁니다(로그의 `old_installers_removed`). 지우기 전에 크기와 SHA-256을 확인하고, 적어 둔 파일이 아니면 그대로 둡니다(`left`). 서버가 넣지 않은 파일은 건드리지 않습니다.
- 공용 `downloads/.publish.lock`으로 다른 배포 도구와 겹치지 않게 합니다. 시작 중 컨테이너가 멈춰 남은 자기 잠금과 임시 파일은 다음 시작이 정리합니다(로그의 `recoveredLeftovers`).
- 다른 도구가 남긴 잠금은 지우지 않고 "Another release publication holds downloads/.publish.lock" 오류로 멈춥니다. 실행 중인 배포 도구가 없다면 지우고 다시 시작합니다.

  ```sh
  docker compose stop broker
  docker compose run --rm --no-deps --entrypoint rm broker /var/lib/multitap/downloads/.publish.lock
  docker compose up -d
  ```

## 데이터·권한

- 컨테이너는 UID/GID `1000:1000`으로 실행하고, 루트 파일시스템은 읽기 전용, Linux capability는 모두 제거, `no-new-privileges`를 씁니다. 쓰기 위치는 데이터 볼륨과 작은 `/tmp`뿐입니다.
- 데이터 볼륨에는 SQLite DB와 WAL, `vault.key`, 초기 계정 안내 파일, `downloads/`, 서버 접속 설정(`access/`)이 있습니다. Proxmox 토큰은 DB 안에서 `vault.key`로 암호화되므로 **DB와 `vault.key`를 함께 백업**합니다.
- 한 데이터 볼륨을 두 브로커 컨테이너가 동시에 쓰지 않습니다. 같은 서버에 두 번째 설치를 만들려면 다른 폴더에서 `MULTITAP_DATA_VOLUME`과 포트를 바꿉니다.
- bind mount를 쓰려면 새 전용 디렉터리를 `1000:1000`, 0700으로 준비합니다. 컨테이너가 소유권을 바꾸지 않습니다.
- 헬스체크는 컨테이너 안에서 브로커의 `/healthz`를 물어 서비스 이름, 상태, 인증 방식, 이미지 버전, 쓰고 있는 접속 설정의 일치를 봅니다. 접속 주소가 무엇이든 동작합니다. Proxmox 연결이나 원격 화면 검증은 아닙니다. `multitap` 명령은 서버가 떴는지를 이 결과와 이미지의 버전 라벨로 확인합니다.
- 컨테이너의 메모리 한도는 512 MB입니다. 동시에 접속하는 사람이 많아 모자라면 `.env`에 `MULTITAP_MEMORY_LIMIT=1g`처럼 적고 `docker compose up -d`를 실행합니다.
- 기반 이미지는 `node:24-bookworm-slim@sha256:57701ab7…0202`(Docker Hub 공식, Node.js 24.24.0)로 고정합니다.

## 기존 systemd 설치를 옮길 때

새 볼륨으로 시작하면 새 설치가 됩니다. 기존 계정을 유지하려면 DB와 `vault.key`를 함께 옮깁니다. 실행 중인 SQLite 파일을 그대로 복사하지 말고, 브로커를 멈춘 뒤 데이터 디렉터리 전체를 복사하거나 SQLite backup API를 씁니다. 순서는 백업 → 기존 브로커 중지 → 볼륨 복원과 `1000:1000` 권한 확인 → 컨테이너 시작 → 로그인·Proxmox·배정 확인입니다. 같은 포트의 기존 브로커와 컨테이너를 동시에 실행하지 않습니다. 원본은 확인이 끝날 때까지 둡니다.

## English summary

- **Install:** `cp .env.example .env`, set `MULTITAP_SERVER_ADDRESS=<server IP>`, run `docker compose pull && docker compose up -d`, then open `http://<server IP>:18480` in a browser: the root address leads to the first setup. Until an address is set, that origin serves only the setup pages (no client, Host or download access).
- **First administrator:** sign in with `admin`/`admin`; the setup screen asks for a one-time code that only the server log shows, next to the URL to open: `docker compose logs broker | grep initial_setup` (a new code on every restart).
- **Time zone:** the days of the console's monitoring follow `TZ` in `.env` (an IANA name such as `Europe/Berlin`; empty = UTC). `deploy/docker/install.sh` writes the machine's time zone there when it creates `.env`.
- **Addresses:** set them in the console's Server access page (addresses, the primary address, the trusted proxy IPs, public IP following). The server keeps the policy in its data volume (`access/`), applies a save itself (it ends connections, starts again in the same container, checks that it reaches itself at the new main addresses and goes back to the previous policy if it cannot). The `.env` lines `MULTITAP_PUBLIC_ORIGIN`, `MULTITAP_HTTP_ORIGIN`, `MULTITAP_ALLOW_INSECURE_HTTP` and `MULTITAP_TRUSTED_PROXIES` only start a server that has saved nothing yet. `.env` keeps what the container cannot know: `MULTITAP_SERVER_ADDRESS` and the published ports (`MULTITAP_PUBLISH_PORT`; HTTPS through a proxy on the same machine only: `127.0.0.1:18480`). For a reverse proxy on the same machine, click "The proxy is on this server" under Trusted proxy IPs; otherwise proxied requests get `403 http_disabled`. When the console cannot be reached: `docker compose run --rm --no-deps -T --entrypoint node broker /app/src/access-cli.mjs show | set <url>...`, then `docker compose restart broker` (`sudo multitap address` on an install made by `install.sh`). Details: [server-access-v1.md](server-access-v1.md).
- **HTTP (no certificate):** enter `http://<server IP>:18480` as the HTTP address in Server access; the published port must be `MULTITAP_PUBLISH_PORT=0.0.0.0:18480` (IPv4 only: with a bare `18480`, Docker's IPv6 proxy hop arrives from the network gateway and can pose as the trusted HTTPS proxy). Works alone or beside the HTTPS address on the same listener (not with `compose.direct-https.yaml`). **No encryption:** passwords, screens and keystrokes travel in clear. Use it on a trusted network. Forwarding it from the internet works too (turn on "Follow the public IP" to keep the public IP registered), but then all of it crosses the internet in clear: HTTPS is the recommendation from outside. In the Windows client choose `HTTP`, enter `<server IP>:18480`, run the connection test and accept the per-address HTTP prompt.
- **Reverse proxy:** forward HTTPS to `http://127.0.0.1:18480` with `Host`, `X-Forwarded-Proto: https` and WebSocket upgrade headers (nginx example above).
- **UDP media:** the relay listens on UDP 18481 (as on the native install) and Compose publishes it and tells the server the published port. Apps and Hosts send to the host of the address they connected on, at that port, so opening and forwarding UDP 18481 in the firewall and router is all it takes on a new install, where the switch under Server access is on (`MULTITAP_UDP_MEDIA` in `.env` decides instead where it is set). UDP stays off (sessions stay on WebSocket) when that switch is off, when the UDP port is published on loopback only, when the address is an IPv6 literal, when the HTTPS name is a proxy or tunnel on another machine that does not forward UDP, or when only one relay list is set. `MULTITAP_UDP_HOST_RELAYS`, `MULTITAP_UDP_CLIENT_RELAYS` (both) with `MULTITAP_UDP_MEDIA=on` name another UDP address. Linux usually grants a UDP buffer of 0.4 MB, and a fast-changing screen can then stutter: raise `net.core.rmem_max` and `net.core.wmem_max` to 8388608 on the server (in the node's shell for a Proxmox CT) and run `docker compose restart broker`; on an install made by `install.sh` the `multitap` command does it. The server contacts no STUN server.
- **Updates:** the admin console checks the project's signed `server-updates-docker.json` (GitHub Releases, Ed25519, pinned key) A server set up with `install.sh` is updated with the console's **Update** button: the broker leaves one request file in `/opt/multitap/console/request` and a systemd path unit on the machine runs `multitap console-run`, which does exactly `multitap update` and only to the newest public release, newer than the running one (console-update-v1). Everything that can be done beside the running server (image, `compose.yaml`, setup files, the new container) is done first; the server is then away for about a second while the data at rest is copied to `/opt/multitap/backups` and the new container starts. If the copy fails, or the new release does not answer or ends again within a few seconds, the previous release runs again, and the last lines the new one logged are in `/opt/multitap/update-failed.log` (root only). A closed terminal or Ctrl+C while the server is stopped does not end the update before the new release was started, and a second update waits for the one under way. A Compose install of one's own gets the exact commands; the broker never pulls or restarts by itself. `MULTITAP_DOCKER_UPDATE_FEED=off` disables the outbound check. Feed: `https://github.com/totblabs/Multitap/releases/latest/download/server-updates-docker.json`. Images: built by GitHub Actions for linux/amd64 on every GitHub Release and pushed as `ghcr.io/totblabs/multitap-broker:<version>` and `:latest` ([docs/releasing.md](releasing.md)). Data, `vault.key` and downloads live in the `multitap-broker-data` volume; never use `down -v`.
- **Restore:** a server set up with `install.sh` restores an uploaded backup file (`.mtbk`) right in the admin console, under Settings > Backup and restore and in the first setup (console-restore-v1). The broker unlocks and checks the file, stages the database and `vault.key` on its data volume, ends the connections and leaves one request file, as for an update; the request holds an operation number, the release and the sizes and hashes of the two files, no path, address or secret. The same helper compares the files while the server still runs, stops it, copies the data to `/opt/multitap/backups/…-before-restore.tar`, and replaces the two files only once that copy is on the disk and can go back. If the files do not go in or the restored server does not answer, the copy goes back and the server runs again. A restore that was cut off, by a power cut for example, leaves `/opt/multitap/console/restoring`, and the path unit starts the helper again to put the data from before back. If even that fails, the server stays off, `multitap status` names the command that brings the data back, and no `multitap` command starts a server with half of its data. The addresses (`access/`) and downloads stay. Output: `/opt/multitap/console/last-restore.log` and, from a restored server that did not answer, `/opt/multitap/restore-failed.log` (root only). A page that shows a command instead of the button needs `sudo multitap status` once. `sudo multitap restore <file>` is for `multitap backup` copies and for when the console cannot be opened.
- **Build from source:** `docker compose -f compose.yaml -f compose.build.yaml up -d --build`, with a prepared bundle in `server/release-bundle/` (the release's `multitap-release-bundle-<version>.tar.gz`: `rm -rf server/release-bundle && mkdir server/release-bundle && tar -xzf multitap-release-bundle-<version>.tar.gz -C server/release-bundle`), or an empty development bundle and `MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true`.
- **Outbound connections:** the signed release feed on GitHub (at most hourly while the console is open; `MULTITAP_DOCKER_UPDATE_FEED=off`), `https://1.1.1.1/cdn-cgi/trace` every 10 minutes only while public IP following is on, the Proxmox you connected, and its own new addresses right after a save.
- **Memory:** the container is limited to 512 MB; `MULTITAP_MEMORY_LIMIT=1g` in `.env` raises it.
- **CI smoke test:** `tools/oss/docker-smoke.sh` builds two images, runs them through `compose.yaml` on a private project and volume, and checks the first setup by IP from the root URL, the LAN HTTP address beside an HTTPS one (the client's HTTP health profile), health, the catalog (client, Host, Android), `/get/*` links, that an image update keeps every earlier file, and the server access settings: a save through the admin API that the server applies in the same container, a save it puts back because the new address cannot answer, and the same policy through `access-cli.mjs`.
