# 할당된 VM의 Host 일괄 업데이트

Windows 클라이언트와 Android 앱에서 로그인한 계정에 할당된 VM(과 로컬 PC)의 Host를 이 서버의 최신 Host로 한꺼번에 업데이트한다. 관리자 역할은 필요 없다. 관리자 콘솔의 "모든 Host 업데이트"와 이전 버전 설치는 이 기능과 별개다.

## 여는 곳

업데이트할 수 있는 Host가 한 대라도 있을 때만 여는 곳이 보인다.

- Windows: 헤더의 파란 **Host 업데이트 N대** 버튼(`open-host-updates`, `lib/ui/workspace_header.dart`). 좁은 창에서는 아이콘만.
- Android: 헤더의 업데이트 버튼(점 표시) → 업데이트 창의 **Host 업데이트 N대 가능** 아래 **Host 일괄 업데이트**(`open-bulk-host-update`, `lib/android/android_update_panel.dart`). 헤더에 버튼을 하나 더 둘 자리가 없어 Host 목록이 있는 창에 둔다. 연결은 `lib/android/android_app.dart`의 `_openHostBulk`.

두 앱이 같은 대화상자와 컨트롤러를 쓴다. 코드: `lib/ui/bulk_host_update_dialog.dart`(`showBulkHostUpdateDialog`), `lib/data/bulk_host_updates.dart`(`BulkHostUpdateController`).

## 동작

- 대화상자는 이 서버의 공개 카탈로그에서 최신 Host를 읽고, 현재 버전 → 설치할 버전, 변경 내역, 대상 목록을 보여 준다. 사용자가 대상을 고르고 확인해야 시작한다. **모두 선택**은 업데이트할 수 있는 대상을 전부, **접속 안 한 N대만**은 그 가운데 아무도 연결하지 않은 대상만 고른다(사용 중인 대상과 아닌 대상이 함께 있을 때만 보인다).
- 대상은 할당되어 있고, 서버가 업데이트를 제안하며, 제안 버전이 그 최신 버전이고 현재 버전보다 높은 Host뿐이다. 오프라인·미지원·업데이트 중인 Host는 고를 수 없다.
- 한 번 시작한 묶음의 버전은 고정된다. 서버가 `host_release_unavailable`을 돌려주거나 카탈로그가 바뀌면 남은 요청을 멈추고 다시 확인하라고 안내한다. 새 버전으로 조용히 바꿔 요청하지 않는다.
- 각 VM은 `POST /api/v1/desktops/:id/host-update` `{version, disconnectSessions}`로 요청한다. 클라이언트의 표시는 권한 근거가 아니다. 서버가 요청마다 로그인, 할당, 최신 릴리스(더 낮은 버전 불가), Host 상태를 다시 확인한다.
- 연결 중인 VM: 바로 업데이트하도록 요청한다(`disconnectSessions:true`). 서버는 화면이 나오고 있는 연결을 Host가 설치를 시작할 때까지 그대로 두고, 아직 화면이 나오지 않은 연결은 먼저 끊는다. 일반 계정은 자신의 연결만 끊을 수 있으므로, 다른 사용자가 연결 중이면 서버가 `desktop_busy`(`other_user`)로 거절하고, 클라이언트는 그 VM을 "연결이 끝나면 업데이트"(`disconnectSessions:false`)로 다시 요청한다. 관리자 계정의 요청은 모든 연결을 끊는다. Windows는 재시작하지 않는다.

## 요청 간격과 재시도

- 요청은 한 번에 하나씩, 단조 시계 기준 최소 3.1초 간격으로 보낸다. 서버의 계정별 제한(60초에 20회)을 넘지 않기 위해서다.
- 정확히 429 `too_many_host_update_attempts`는 서버가 요청을 처리하기 전에 거절한 것이므로 60초 기다린 뒤 최대 2번까지 다시 보낸다. 그동안은 "접수되지 않음"으로 표시한다.
- 그 밖의 네트워크 오류나 응답 유실은 같은 VM에 자동으로 다시 요청하지 않는다. 응답을 기다리는 POST가 있는 동안 다른 POST를 겹쳐 보내지 않는다.
- 개별 VM의 명확한 거절은 다음 VM으로 넘어가고, 401/403은 남은 목록을 멈춘다.
- 대기 중에는 언제든 중지할 수 있다. 중지와 닫기는 아직 보내지 않은 요청만 멈추며, 이미 접수됐거나 응답을 기다리는 요청을 취소됐다고 표시하지 않는다.

## 진행 표시

서버 접수, 연결 종료 대기, 다운로드, 검증, 설치, Host 재연결, 서버가 확인한 완료, Windows 재시작 필요, 결과 확인 필요, 실패를 VM마다 따로 표시한다. 버전 문자열이 같다는 이유만으로 완료로 추측하지 않는다. `result_unreported`는 설치 결과 확인 필요, `display_attention`은 설치 후 가상 화면 확인 필요로 표시한다.

접수된 작업이 있는 동안 할당 목록을 약 3초마다 다시 읽는다(브로커 푸시도 반영). 조회는 겹치지 않고 읽기만 한다. 토큰은 메모리에서만 쓰고 파일·로그·화면에 남기지 않는다.

## 테스트

`apps/windows_client/test/`의 `bulk_host_updates_test.dart`, `bulk_host_update_dialog_test.dart`, `bulk_host_update_wiring_test.dart`, `host_update_test.dart`, Android는 `test/android/android_bulk_host_update_test.dart`와 `android_ui_layout_test.dart`(화면 크기·글자 크기별 배치). 가짜 단조 시계로 많은 VM에서의 제한 준수, 429 재시도와 중지, 기본 거부, 최신 버전 고정, 중복·불확실한 응답, 늦은 응답과 완료 순서, 카탈로그 변경을 확인한다.
