# Windows 앱 연결 확인

Windows 앱을 배포하기 전에 실행한다. 로그인만으로는 데스크톱 연결을 확인할 수 없다. 1.1.67은 로그인과 목록이 되는데 모든 데스크톱 연결이 실패한 채 공개됐다(2026-12-17).

broker.mjs는 이 저장소의 실제 서버 코드를 127.0.0.1:80에서 실행하고 모의 Host 하나를 연결한다. 메모리 데이터베이스와 시험 계정만 쓰고 45분 뒤 스스로 끝난다. relay_path_test.dart는 앱의 로그인, 연결, 중계 코드를 그대로 불러 Host의 stream.info를 받을 때까지 확인한다. 주소에 포트가 없어야 하므로 80번 포트가 비어 있어야 한다.

```powershell
$node = '.\.tools\node-v24.22.0-win-x64\node.exe'
$broker = Start-Process $node 'tools\client-relay-qa\broker.mjs' -WindowStyle Hidden -PassThru
Start-Sleep 3
Push-Location apps\windows_client
$env:MULTITAP_QA_SERVER = 'https://<서버 주소>'
& ..\..\.tools\flutter\bin\flutter.bat test --no-pub ..\..\tools\client-relay-qa\relay_path_test.dart
Pop-Location
Stop-Process -Id $broker.Id
```

시험이 중간에 끊겨 로그인이 남으면 다음 로그인이 거절된다. broker.mjs를 다시 시작한다. 실제 영상의 디코딩, 원격 창, 실회선은 확인하지 않는다.
