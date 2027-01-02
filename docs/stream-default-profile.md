# New-connection stream defaults

New Windows and Android connections start with the **frame rate and the bitrate
on automatic** ([adaptive-bitrate.md](adaptive-bitrate.md)). Automatic frames
are the screen's own rate, as far as the Host can encode it: 60 fps, or up to
240 (PC) and 120 (Android) from a desktop with a graphics card. Only changed
pictures are encoded, so a still desktop costs little, and automatic bitrate
follows what the path carries up to the Host's ceiling (at most 100 Mbps).

| Where | Default | Code |
|---|---|---|
| Windows | `StreamOptions.recommended`: automatic frames, `bitrateMode: auto` | `apps/windows_client/lib/models/stream_options.dart` |
| Android | `AndroidStreamQuality.recommended`: automatic frames, `bitrate: automatic` | `apps/windows_client/lib/android/android_store.dart` |

- **Windows.** Every new connection starts from `StreamOptions.recommended`.
  A choice made in 스트리밍 설정 before connecting, or in the session's
  settings panel, applies to that connection and its reconnects.
- **Android.** The device remembers its quality choice (frame rate, bitrate,
  sound). A valid saved choice is kept as it is; a missing or invalid one uses
  the recommendation. Android offers 자동 or a fixed 4, 8, 12, 16 or 20 Mbps.
- **목표 프레임.** Both platforms offer 자동 and the rates up to what the screen
  shows (Android: 120, 90, 60, 30). One that this desktop or this screen cannot
  take is shown dimmed with the reason. A chosen rate is the most that is asked
  for; 자동 stores nothing and shows what it comes to ("최대 120").
- **Presets.** Both platforms show the same two modes (`StreamPreset`):
  작업 = automatic frames and bitrate (the default) and 절약 = 30 fps, automatic
  bitrate of at most 8 Mbps (`StreamOptions.bitrateCap`) for slow lines,
  mobile data and weak PCs. Any other combination reads as a custom choice.
  On Android the pair 30 fps and 8 Mbps is 절약 however it was chosen or
  saved; any other number there is a fixed rate.
- **Older Hosts and independent outputs.** `StreamOptions.negotiated()` turns
  automatic bitrate into a fixed 20 Mbps (절약: a fixed 8 Mbps) where the Host
  does not advertise `bitrate-adaptive-v1`, and for two independent outputs
  (tracks-v1) where it does not advertise `bitrate-adaptive-tracks-v1`. A
  manual bitrate is clamped to 4 Mbps–the Host's ceiling.
- **Wire defaults.** The plain `StreamOptions()` constructor stays fixed
  20 Mbps at 60 fps, and fixed options keep the original wire shape (no
  `bitrateMode` field). The broker and Host accept 30 or 60 fps there; a faster
  rate is asked for only where the Host says it can encode it at that size.
