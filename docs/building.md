# Build from source

[한국어](#소스에서-빌드)

The server needs Node.js 24, or Docker for its image. Build the apps and the Host on Windows 10 or 11 x64 using Windows PowerShell 5.1. By default, build tools and downloaded files live in `.tools/`, which Git ignores.

The [Host build](#host) assembles a new MSI from the source tree, compiled programs and pinned dependencies. It requires a prepared toolchain and a clean Git checkout. No previous Host installer or installed copy is needed.

## Server

`npm ci` and `npm test` in `server/` (Node.js 24).

To build the Docker image from source instead of pulling it:

```sh
docker compose -f compose.yaml -f compose.build.yaml up -d --build
```

The published image carries the Windows client and Host installers and the Android APKs (three ABIs); they are copied to the data volume on first start and served at `/get/client`, `/get/host` and `/get/android`. The repository's `server/release-bundle/` is an empty bundle, so unpack a release's `multitap-release-bundle-<version>.tar.gz` there, or set `MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true` for an image without downloads. The details are in [docker-deployment.md](docker-deployment.md) (Korean, with an English summary at the end).

## Common setup on Windows

1. Visual Studio 2022 Build Tools (C++): download `https://aka.ms/vs/17/release/vs_buildtools.exe` to `.tools\downloads\vs_BuildTools.exe` and run `Install-WindowsBuildTools.cmd` (installs into `.tools\visualstudio-buildtools`).
2. Flutter: `powershell -File tools\setup-flutter.ps1` (installs Flutter 3.47.7 into `.tools\flutter`).
3. For the Windows client installer, put the NSIS 3.13 zip at `.tools\nsis-download\nsis-3.13.zip` and unpack it in the same folder, and put 7-Zip's `7z.exe` in `.tools\7zip\`. `tools/build-windows-installer.ps1` checks the NSIS hash and unpacks the finished installer again with 7-Zip to inspect it.

## Windows client

```powershell
powershell -File tools\fetch-usb-drivers.ps1 -UsbDk
Build-Client.cmd
powershell -File tools\build-windows-installer.ps1 -Product client -Version <x.y.z> -Payload apps\windows_client\build\windows\x64\runner\Release
```

The first line fetches the pinned UsbDk installer (Red Hat's signed MSI, checked by SHA-256) that every client carries for its USB driver installation. Once per build PC is enough; the build stops without it.

## Android client

Put JDK 21 and Android SDK 36 in the `.tools` paths named by `tools/android-workspace.ps1` and run `powershell -File tools\build-android.ps1 -Version <versionName from build.gradle.kts>`. The first time, `-CreatePreviewKey` creates your own signing key in `.local\android`. The Gradle wrapper (`apps/windows_client/android/gradlew`, the standard wrapper Flutter generates) is in the repository.

## Host

Run the [PowerShell example](#powershell-example) from the repository root in a fresh Windows PowerShell 5.1 session. Use a short local path. Keep the source files at `HEAD`, with no local changes or untracked files in the source directories. The source archive includes the Host, its installer scripts and the pinned third-party sources.

### Host prerequisites

- Complete Windows setup steps 1 and 2 above. Install the x64 Visual C++ tools, Windows SDK and x64 `Microsoft.VC143.CRT` redistributable files. Packaging requires Windows Script Host with VBScript (`cscript.exe`), Windows Installer, `makecab.exe` and `expand.exe`.
- Prepare `msvc-portable\env.ps1` to set up x64 MSVC and the SDK, and `flutter\env.ps1` to configure the Flutter SDK and its package cache. The setup scripts above do not create these environment scripts. Put both under the tool root, alongside `git\cmd\git.exe`, `cmake\cmake-3.31.8-windows-x86_64\bin\cmake.exe`, `ninja\1.13.2\ninja.exe` and `flutter\bin\flutter.bat`.
- Prepare the [clean x264 checkout and NASM 2.16.03](../apps/windows_host/third_party/x264/README.md) and `opus\1.6.1\opus-1.6.1.tar.gz` under the same root. [opus.cmake](../native/third_party/opus/opus.cmake) lists the archive URL and SHA-256. Keep the original libvirtualdisplay source archive in `libvirtualdisplay\downloads` after fetching it. The source ZIP builder checks its hash.
- The example sets `$tools` to `.tools`. For a separate tool tree, change `$tools` to its absolute path. The native, settings, source ZIP and EXE builds accept `-ToolRoot`. The display helper script still uses `.tools\visualstudio-buildtools` in this repository. If the VC runtime is elsewhere, pass `-RuntimeDirectory` pointing to `x64\Microsoft.VC143.CRT` to `build-portable-windows.ps1`.

The downloads use the pins in `drivers/virtual_display/upstream.json` and `apps/windows_host/third_party/*/upstream.json`. The MttVDD archive expands under `.artifacts\virtual-display\25.7.23\package\VirtualDisplayDriver`. The example stages its files from `$work\display\driver`. A separate MSVC/Ninja build of `drivers/virtual_display` can supply `MultitapDisplay.exe` via `-DisplayExe`. Keep the signed driver files unchanged. Under `$tools`, the Sunshine driver is in `libvirtualdisplay\libvirtualdisplay-1.6.5-windows-x64\driver`, usbip-win2 in `usb-drivers\usbip-win2-<release>` and the WinFsp MSI in `winfsp`.

### PowerShell example

The downloads, Flutter packages and WebView2 SDK may require network access. Each run uses a new folder under `.artifacts`. The final EXE is under `$work\installer\<version>-<time>\`. Keep `payload.sha256` beside `payload` so the MSI builder can check every staged file. The intermediate `product.msi` is input to `build.ps1`, which adds the removal action, startup shortcut and icons before embedding the finished MSI.

```powershell
& {
    $ErrorActionPreference = 'Stop'
    $repo = (Get-Location).Path
    $tools = (Resolve-Path -LiteralPath '.tools').Path
    $env:Path = "$tools\git\cmd;$tools\ninja\1.13.2;$env:Path"
    $project = Get-Content 'apps\windows_host\CMakeLists.txt' -Raw -Encoding UTF8
    if ($project -cnotmatch '(?m)^project\(MultitapHost VERSION (\d+\.\d+\.\d+)\s') {
        throw 'Missing Host version'
    }
    $version = $Matches[1]
    $relative = '.artifacts\host-' + [guid]::NewGuid().ToString('N').Substring(0, 8)
    $work = (New-Item -ItemType Directory -Path (Join-Path $repo $relative)).FullName
    $third = 'apps\windows_host\third_party'
    $usb = Get-Content "$third\usbip-win2\upstream.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    $fsp = Get-Content "$third\winfsp\upstream.json" -Raw -Encoding UTF8 | ConvertFrom-Json
    $usbDir = "$tools\usb-drivers\usbip-win2-$($usb.release)"

    & .\tools\build-virtual-display.ps1 -Product "$work\display"
    & .\tools\fetch-libvirtualdisplay.ps1 -Destination "$tools\libvirtualdisplay"
    $display = & .\tools\fetch-libvirtualdisplay.ps1 -Destination "$tools\libvirtualdisplay" -VerifyOnly
    & .\tools\fetch-usb-drivers.ps1 -Destination $usbDir
    & .\tools\fetch-winfsp.ps1 -Destination "$tools\winfsp"

    & .\tools\host-installer\build-native.ps1 -Source apps\windows_host `
        -Build "$relative\native" -ToolRoot $tools
    Push-Location 'apps\windows_client'
    try {
        . "$tools\flutter\env.ps1"
        & "$tools\flutter\bin\flutter.bat" pub get --enforce-lockfile
        if ($LASTEXITCODE) { throw 'Flutter pub get failed' }
    } finally { Pop-Location }
    & .\tools\build-portable-windows.ps1 -Variant HostSettings `
        -ArtifactRoot "$work\settings" -ToolRoot $tools
    $bundle = @(Get-ChildItem -LiteralPath "$work\settings\bundle-hostsettings" -Directory)
    if ($bundle.Count -ne 1) { throw 'Expected one Host settings bundle' }

    . .\tools\host-installer\host-layout.ps1
    $code = Get-HostProductCode -Version $version
    $zip = "$work\host-native-corresponding-source-$version.zip"
    & .\tools\release\host-corresponding-source.ps1 -Version $version -Out $zip -ToolRoot $tools
    & .\tools\host-installer\stage-payload.ps1 -Version $version -ProductCode $code `
        -NativeDirectory "$work\native\tree" -SettingsBundle ($bundle[0].FullName) `
        -DisplayExe "$work\display\MultitapDisplay.exe" -VirtualDisplayDriver "$work\display\driver" `
        -NativeDisplayDriver $display.Driver -UsbDriver $usbDir `
        -WinFspMsi "$tools\winfsp\$($fsp.msi.name)" -CorrespondingSource $zip -Out "$work\payload"
    & .\tools\host-installer\new-msi.ps1 -Version $version -Payload "$work\payload" -Out "$work\product.msi"
    & .\tools\host-installer\build.ps1 -Version $version -Msi "$work\product.msi" `
        -OutRoot "$relative\installer" -ToolRoot $tools
}
```

## Tests

How to run the tests of each part is in [CONTRIBUTING.md](../CONTRIBUTING.md#tests).

## Signing keys

Official releases are signed with this project's Ed25519 keys, and the clients and the Host check them against the public key pinned in the source (`native/windows_admin/release_signature.hpp`). To distribute your own builds, create your own keys (`tools/windows-release-signature.mjs`; for server updates `tools/create-server-update-key.mjs`) and replace the pinned public key. Never put a private key in the repository. The places a fork changes are listed in [releasing.md](releasing.md#once).

---

## 소스에서 빌드

[English](#build-from-source)

서버에는 Node.js 24가 필요하며 이미지는 Docker로 빌드합니다. 앱과 Host는 Windows 10·11 x64에서 Windows PowerShell 5.1로 빌드합니다. 도구와 외부 파일의 기본 위치는 Git이 무시하는 저장소 안의 `.tools/`입니다.

[Host 빌드](#host-1)는 저장소의 소스와 빌드한 프로그램, 고정 버전의 외부 파일로 새 MSI를 조립합니다. 빌드 도구를 준비하고 Git 작업 트리를 깨끗하게 유지하세요. 이전 Host 설치 파일이나 이미 설치한 Host는 필요하지 않습니다.

### 서버

`server/`에서 `npm ci`와 `npm test`(Node.js 24).

Docker 이미지를 받지 않고 소스에서 빌드하려면:

```sh
docker compose -f compose.yaml -f compose.build.yaml up -d --build
```

공개 이미지에는 Windows 클라이언트·Host 설치 파일과 Android APK(3개 ABI)가 들어 있고, 첫 시작 때 데이터 볼륨으로 복사되어 `/get/client`, `/get/host`, `/get/android`로 나갑니다. 저장소의 `server/release-bundle/`은 빈 번들이므로 릴리스의 `multitap-release-bundle-<버전>.tar.gz`를 풀어 두거나, 다운로드 없는 이미지를 만들려면 `MULTITAP_ALLOW_EMPTY_RELEASE_BUNDLE=true`를 넣습니다. 자세한 내용은 [docker-deployment.md](docker-deployment.md)에 있습니다.

### Windows 공통 준비

1. Visual Studio 2022 Build Tools(C++): `https://aka.ms/vs/17/release/vs_buildtools.exe`를 `.tools\downloads\vs_BuildTools.exe`로 받고 `Install-WindowsBuildTools.cmd`를 실행합니다(`.tools\visualstudio-buildtools`에 설치).
2. Flutter: `powershell -File tools\setup-flutter.ps1`(Flutter 3.47.7을 `.tools\flutter`에 설치).
3. Windows 클라이언트 설치 파일을 만들려면 NSIS 3.13 zip을 `.tools\nsis-download\nsis-3.13.zip`에 두고 같은 폴더에 풀어 둡니다. 7-Zip의 `7z.exe`도 `.tools\7zip\`에 둡니다. `tools/build-windows-installer.ps1`이 NSIS 해시를 확인하고, 만든 설치 파일을 7-Zip으로 다시 풀어 검사합니다.

### Windows 클라이언트

```powershell
powershell -File tools\fetch-usb-drivers.ps1 -UsbDk
Build-Client.cmd
powershell -File tools\build-windows-installer.ps1 -Product client -Version <x.y.z> -Payload apps\windows_client\build\windows\x64\runner\Release
```

첫 줄은 모든 클라이언트가 USB 드라이버 설치에 쓰는 고정된 UsbDk 설치 파일(Red Hat 서명 MSI, SHA-256 확인)을 받습니다. 빌드 PC마다 한 번이면 되고, 이 파일이 없으면 빌드가 멈춥니다.

### Android 클라이언트

JDK 21과 Android SDK 36을 `tools/android-workspace.ps1`이 가리키는 `.tools` 경로에 두고 `powershell -File tools\build-android.ps1 -Version <build.gradle.kts의 versionName>`을 실행합니다. 처음에는 `-CreatePreviewKey`를 붙이면 자신의 서명 키가 `.local\android`에 만들어집니다. Gradle 래퍼(`apps/windows_client/android/gradlew`, Flutter가 만드는 표준 래퍼)는 저장소에 들어 있습니다.

### Host

짧은 로컬 경로에 저장소를 받고, 새 Windows PowerShell 5.1 창에서 저장소 루트로 이동해 [공통 PowerShell 예제](#powershell-example)를 실행합니다. 대응 소스 ZIP에는 Host와 설치 도구, 고정 버전의 외부 소스가 들어갑니다. 해당 소스 폴더는 `HEAD`와 일치해야 하며 수정한 파일이나 Git이 추적하지 않는 새 파일이 있으면 빌드가 중단됩니다.

- 위 Windows 공통 준비의 1·2번을 진행합니다. x64 Visual C++ 도구, Windows SDK, x64 `Microsoft.VC143.CRT` 재배포 파일이 필요합니다. 설치 파일 조립에는 VBScript를 지원하는 Windows Script Host(`cscript.exe`), Windows Installer, `makecab.exe`, `expand.exe`를 사용합니다.
- 도구 루트에 x64 MSVC와 SDK용 `msvc-portable\env.ps1`, Flutter SDK와 패키지 캐시용 `flutter\env.ps1`을 직접 준비합니다. 위 공통 준비 스크립트는 이 두 파일을 만들지 않습니다. 같은 루트에 `git\cmd\git.exe`, `cmake\cmake-3.31.8-windows-x86_64\bin\cmake.exe`, `ninja\1.13.2\ninja.exe`, `flutter\bin\flutter.bat`도 필요합니다.
- 같은 루트에 [고정 커밋의 x264와 NASM 2.16.03](../apps/windows_host/third_party/x264/README.md), `opus\1.6.1\opus-1.6.1.tar.gz`를 준비합니다. Opus의 다운로드 주소와 SHA-256은 [opus.cmake](../native/third_party/opus/opus.cmake)에 있습니다. 대응 소스 ZIP을 만들 때 해시를 확인하므로 `libvirtualdisplay\downloads`에 받은 원본 소스 압축 파일도 보관합니다.
- 예제의 `$tools` 기본값은 `.tools`입니다. 다른 곳에 도구를 준비했다면 `$tools`에 절대 경로를 넣습니다. Host 네이티브 프로그램과 설정 앱, 대응 소스 ZIP, 최종 설치 EXE를 만드는 도구가 `-ToolRoot`를 받습니다. 디스플레이 도우미 스크립트는 저장소의 `.tools\visualstudio-buildtools`를 사용합니다. VC 런타임이 별도 위치에 있다면 `build-portable-windows.ps1`에 `-RuntimeDirectory`로 `x64\Microsoft.VC143.CRT` 폴더를 지정합니다.

드라이버 버전은 `drivers/virtual_display/upstream.json`과 `apps/windows_host/third_party/*/upstream.json`에 고정돼 있습니다. MttVDD 원본은 `.artifacts\virtual-display\25.7.23\package\VirtualDisplayDriver`에 풀리고 예제에서는 `$work\display\driver`로 복사한 파일을 씁니다. `drivers/virtual_display`에서 MSVC와 Ninja로 따로 빌드한 `MultitapDisplay.exe`도 `-DisplayExe`로 지정할 수 있습니다. 서명된 원본 드라이버 파일은 그대로 둡니다. `$tools` 아래에서 Sunshine 드라이버는 `libvirtualdisplay\libvirtualdisplay-1.6.5-windows-x64\driver`, usbip-win2는 `usb-drivers\usbip-win2-<release>`, WinFsp MSI는 `winfsp`에 있습니다.

드라이버와 Flutter 패키지, WebView2 SDK를 받을 때 인터넷 연결이 필요할 수 있습니다. 예제는 실행할 때마다 `.artifacts` 아래에 새 폴더를 만듭니다. `payload` 폴더 옆에 `payload.sha256`을 함께 두세요. MSI를 만들 때 각 파일의 해시를 대조합니다. `product.msi`는 중간 파일입니다. `build.ps1`이 제거 동작과 시작 프로그램 바로가기, 아이콘을 추가한 MSI를 `$work\installer\<버전>-<시각>\`의 최종 EXE에 넣습니다.

### 테스트

구성요소별 테스트 실행 방법은 [CONTRIBUTING.md](../CONTRIBUTING.md#테스트)에 있습니다.

### 서명 키

공식 릴리스는 이 프로젝트의 Ed25519 키로 서명하고, 클라이언트와 Host는 소스에 고정된 공개키(`native/windows_admin/release_signature.hpp`)로 확인합니다. 직접 빌드한 판을 배포하려면 자신의 키를 만들고(`tools/windows-release-signature.mjs`, 서버 업데이트용 `tools/create-server-update-key.mjs`) 고정 공개키를 바꿔야 합니다. 개인키는 저장소에 넣지 마세요. 포크에서 바꿀 곳은 [releasing.md](releasing.md#once)에 있습니다(영어).
