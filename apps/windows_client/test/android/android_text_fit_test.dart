import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';

// Texts that have one line on a phone (owner, 2026-11-18: long texts that
// break into two lines). Each is measured in the app's own font against the
// narrowest space it is shown in at 360 dp, in Korean and in English; a
// text with a line break of its own is measured line by line. A text that
// grows past its space fails here instead of wrapping or being cut on a phone.
// The widths came from an audit of every Android screen the tests draw
// (flutter_test_config.dart, WRAP_AUDIT).
class _Fit {
  const _Fit(this.key, this.font, this.limit, {this.bold = false, this.sample});
  final String key;
  final double font, limit;
  final bool bold;

  /// What stands in for a placeholder.
  final String? sample;
}

void main() {
  const fits = <_Fit>[
    // The second line of a desktop card (status detail).
    _Fit('availableViaCheckedAgainWhen', 12.5, 264),
    _Fit('bringsWindowsScreenUsedRdp', 12.5, 264),
    _Fit('changesAutomaticallyWhenRestartFinishes', 12.5, 264),
    _Fit('changesAutomaticallyWhenStartupFinishes', 12.5, 264),
    _Fit('checkConnectionStatusHostDiagnostics', 12.5, 264),
    _Fit('checkingScreenRestoreFromLast', 12.5, 264),
    _Fit('checkingWindowsSignStateUpdates', 12.5, 264),
    _Fit('cleaningUpConnectionJustEnded', 12.5, 264),
    _Fit('connectThenUnlock', 12.5, 264),
    _Fit('couldntConfirmUpdateResultConnection', 12.5, 264),
    _Fit('couldntGetResponseFromAfter', 12.5, 264),
    _Fit('couldntGetResponseFromAfter2', 12.5, 264),
    _Fit('desktopRunningChangesAutomaticallyWhen', 12.5, 264),
    _Fit('filesSha256DoesntMatch', 12.5, 264),
    _Fit('getsVirtualDisplayReadyUnsaved', 12.5, 264),
    _Fit('hostPreparingConnectionUpdatesAs', 12.5, 264),
    _Fit('hostUpdatedWindowsRestartNeeded', 12.5, 264),
    _Fit('hostUpdateWaitingStartsWhen', 12.5, 264),
    _Fit('ifSigningAutomaticallyYouCan', 12.5, 264),
    _Fit('ifWindowsDoesNotRespond', 12.5, 264),
    _Fit('ifYouJustStartedWait', 12.5, 264),
    _Fit('noAnswerOverThreeMinutes', 12.5, 264),
    _Fit('notCheckedCheckedOnceEarlier', 12.5, 264),
    _Fit('notRespondingIfWindowsStarting', 12.5, 264),
    _Fit('powerRestartFailed', 12.5, 264),
    _Fit('powerShutdownFailed', 12.5, 264),
    _Fit('powerStartFailed', 12.5, 264),
    _Fit('powerStopFailed', 12.5, 264),
    _Fit('preparingVirtualDisplayUpdatesAs', 12.5, 264),
    _Fit('readyOnceScreenUsedRdp', 12.5, 264),
    _Fit('refreshCheckAgainIfKeeps2', 12.5, 264),
    _Fit('refreshMomentIfKeepsHappening', 12.5, 264),
    _Fit('remoteUpdateNotSupportedInstall2', 12.5, 264),
    _Fit('restartMayBringHostBack', 12.5, 264),
    _Fit('samePcDetail', 12.5, 264),
    _Fit('screenRestoreFromLastConnection', 12.5, 264),
    _Fit('signFromConsoleAfterRestart', 12.5, 264),
    _Fit('virtualDisplayCantPreparedRdp2', 12.5, 264),
    _Fit('windowsHasStartedChangesAs', 12.5, 264),
    _Fit('youCanCheckHostSettings', 12.5, 264),
    _Fit('youCanDisconnectConsoleConnect', 12.5, 264),
    _Fit('unlockConsole', 12.5, 264),
    _Fit('powerConsoleAskAdministrator', 12.5, 264),
    // The first line of a desktop card (status).
    _Fit('checkingStreamingReadiness', 13, 152, bold: true),
    _Fit('cleaningUpLastConnection', 13, 152, bold: true),
    _Fit('couldntCheckVirtualDisplayStatus2', 13, 152, bold: true),
    _Fit('couldntCheckWindowsScreen', 13, 152, bold: true),
    _Fit('hostDidntReconnectAfterUpdate', 13, 152, bold: true),
    _Fit('hostHasntComeBack', 13, 152, bold: true),
    _Fit('hostNotResponding', 13, 152, bold: true),
    _Fit('hostSettingUpScreen', 13, 152, bold: true),
    _Fit('notSignedWindows', 13, 152, bold: true),
    _Fit('preparingConnection', 13, 152, bold: true),
    _Fit('screenRestoreNotConfirmed', 13, 152, bold: true),
    _Fit('settingUpVirtualDisplay', 13, 152, bold: true),
    _Fit('signWindowsAdministratorAccount', 13, 152, bold: true),
    _Fit('takeOverWindowsScreenConnect', 13, 152, bold: true),
    _Fit('virtualDisplayDriverNeedsChecking', 13, 152, bold: true),
    _Fit('virtualDisplayIsntReady', 13, 152, bold: true),
    _Fit('virtualDisplayNeedsRepair', 13, 152, bold: true),
    _Fit('virtualDisplaySettingsNeedChecking2', 13, 152, bold: true),
    _Fit('waitingHostConnect2', 13, 152, bold: true),
    _Fit('windowsAccountNeedsChecking', 13, 152, bold: true),
    _Fit('windowsNeedsRestart', 13, 152, bold: true),
    _Fit('windowsScreenFromRdpOpen', 13, 152, bold: true),
    _Fit('windowsSeemsFrozen', 13, 152, bold: true),
    _Fit('windowsStarting2', 13, 152, bold: true),
    _Fit('androidCheckingDesktopAgain', 13, 152, bold: true),
    // Rows, captions, notices, titles: each where it is shown.
    _Fit('locksMouseInsideDesktop', 12, 149),
    _Fit('availableWhenMouseConnected', 12, 149),
    _Fit('useDevicesFoldersDesktop', 12, 190),
    _Fit('webclientServiceDesktopOffMissing', 12, 185, bold: true),
    _Fit('resolutionWindowsScaleSeparate', 12, 256, bold: true),
    _Fit('windowsScale', 12, 276, sample: '수동 100% 요청 · 실제 값 미확인'),
    _Fit('requestedActualValueUnknown', 12, 400),
    _Fit('actualValueUnknown', 12, 400),
    _Fit('actualValueUnknownNotSupported', 12, 200),
    _Fit('checkingSharp', 12, 256, bold: true, sample: 'Current 1052×2104'),
    _Fit('youCanPasteCopiedText', 12.5, 220),
    _Fit('stoppedSharingBecausePermissionOpen', 13, 296, sample: 'Documents'),
    _Fit('deviceCantReceiveSharperPicture', 13, 296, sample: 'Documents'),
    _Fit('setLargestScaleWindowsAllows', 13, 296, sample: '150'),
    _Fit('mouseLockedInsideDesktopPress', 13, 296, sample: 'Documents'),
    _Fit('someGamesSuchAsLeague', 13, 296, sample: 'Documents'),
    // pointer-hold-v1: Android did not give its pointer (said once).
    _Fit('androidMouseNotTaken', 13, 296),
    _Fit('hostReceivesKoreanTextAs', 13, 296, sample: 'Documents'),
    _Fit('couldntSendInputWhileScreen', 13, 296, sample: 'Documents'),
    _Fit('desktopHasNoSoundDevice2', 12, 256, sample: 'Documents'),
    // 절약's number, in 화질 and after '30 fps · ' in its dialog.
    _Fit('autoBitrateMaxMbps', 12.5, 210, bold: true, sample: '8'),
    _Fit('couldntApplySharpSoShows', 13, 296, sample: 'Documents'),
    // clipboard-redial-v1: the two notices over the picture.
    _Fit('reconnectingClipboard', 13, 296),
    _Fit('clipboardConnectedAgain', 13, 296),
    // A paste in the desktop of what this phone cannot paste (two lines).
    _Fit('contentCantMovedShareInstead', 13, 296),
    _Fit('contentCantMovedPasteText', 13, 296),
    // A session this view replaced had folders shared (two lines at most).
    _Fit('folderSharingEndedAddAgain', 13, 296),
    _Fit('folderNotReopened', 13, 296),
    _Fit('sharedFolderAway', 13, 296, sample: 'Documents'),
    _Fit('sharedFoldersAway', 13, 296, sample: '8'),
    _Fit('sharedFolderBack', 13, 296, sample: 'Documents'),
    _Fit('sharedFoldersBack', 13, 296, sample: '8'),
    // phone-share-v1: the line over the picture or the list (336 less its
    // icon, gaps, cross and what it does), and what is told (two lines).
    _Fit('sharedPictures', 13, 140, bold: true, sample: '1000'),
    _Fit('sharedFiles', 13, 140, bold: true, sample: '1000'),
    _Fit('sharedTapPlace', 13, 240, bold: true),
    _Fit('sharedOpenDesktop', 13, 240, bold: true, sample: '100 photos'),
    _Fit('sharedSendingPercent', 13, 240, bold: true, sample: '100'),
    _Fit('sharedTextCopied', 13, 296),
    _Fit('sharedNothing', 13, 296),
    _Fit('sharedTooMany', 13, 296),
    _Fit('sharedNoPicker', 13, 296),
    _Fit('sharedNoSpace', 13, 296),
    _Fit('sharedCantRead', 13, 296),
    _Fit('sendPhotosVideos', 14, 240, bold: true),
    // phone-save-v1: the same line with two things to do and the cross, and
    // what is told (two lines).
    _Fit('saveCopiedFiles', 14, 240, bold: true),
    _Fit('saveRunningPercent', 13, 240, bold: true, sample: '100'),
    _Fit('saveDoneFiles', 13, 118, bold: true, sample: '1000'),
    _Fit('savePartly', 13, 150, bold: true, sample: '99'),
    _Fit('saveNothingCopied', 13, 296),
    _Fit('saveNoSpace', 13, 296),
    _Fit('saveNeedsStorage', 13, 296),
    _Fit('saveInterrupted', 13, 296),
    _Fit('saveCopyGone', 13, 296),
    _Fit('saveNoApp', 13, 296),
    _Fit('saveFailed', 13, 296),
    _Fit('saveCantRead', 13, 296),
    _Fit('saveAfterSending', 13, 296),
    _Fit('dropAfterCopy', 13, 296),
    // A local PC that is still on after 종료 or 다시 시작: three lines behind
    // 자세히 (232 there, less that window's letter spacing).
    _Fit('localPcStillOn', 13, 222),
    _Fit('localPcHoldPowerButton', 13, 222),
    // This device refused a new picture size (two lines at most).
    _Fit('couldntPrepareNewScreenSize', 13, 296),
    _Fit('shareFolderDesktopAsDrive', 17, 240, bold: true, sample: 'Documents'),
    _Fit('signOutElsewhereSignHere', 17, 240, bold: true, sample: 'Documents'),
    // both-devices-v1: the line over the desktops and its button (308 less
    // the icon, the gaps and the button's own edges), its question (two
    // sentences, each on its own line) and what is told (two lines at most).
    _Fit('alsoOnPc', 13, 150),
    _Fit('signOutPc', 13, 89, bold: true),
    _Fit('askSignOutPc', 17, 240, bold: true),
    _Fit('pcScreensClose', 13.5, 286),
    _Fit('signedOutPc', 13, 296),
    _Fit('couldntSignOutPc', 13, 296),
    _Fit('disconnectConsoleConnect', 17, 240, bold: true, sample: 'Documents'),
    // A desktop whose Proxmox is not used now: a notice of two lines, and the
    // end of a stream whose Windows is signed out (two lines there as well).
    _Fit('desktopWithoutProxmox', 13, 296),
    _Fit('powerConsoleAskAdministrator', 13, 296),
    _Fit('signedOutConsoleAskAdministrator', 13, 296),
    // Whose connection a power action or 'Console 끊고 연결' ends: the one
    // line of a dialog above the two of what it does.
    _Fit('endsConnectionOf', 13.5, 286, sample: 'hong.gildong'),
    _Fit('endsAnotherUsersConnection', 13.5, 286),
    _Fit('endsOpenConnection', 13.5, 286),
    _Fit('endsOwnConnection', 13.5, 286),
    _Fit('endsConsoleOf', 13.5, 286, sample: 'hong.gildong'),
    _Fit('endsOpenConsole', 13.5, 286),
    _Fit('endsOwnConsole', 13.5, 286),
    // Above or below them: that nothing here could start the PC again.
    _Fit('offCannotStartFromApp', 13.5, 286),
    _Fit('lockedPcForceLosesWork', 13.5, 286),
    _Fit('noDesktopsMatch2', 16, 236, sample: 'no match'),
    _Fit('serverIsntRespondingTryAgain', 13, 188, bold: true),
    _Fit('serverCantCheckUpdatePermission', 12, 214, sample: 'Documents'),
    _Fit('currentVersionUnknown', 12, 137, sample: 'Documents'),
    _Fit('notUseUpdatesRightAway', 12, 214, sample: 'Documents'),
    _Fit('updatesWhenOtherUsersConnection', 12, 214, sample: 'Documents'),
    _Fit('statusServerGotFromHost', 12, 100, bold: true),
    _Fit('bringScreenIntoStreamingConnect', 12.5, 210, sample: 'Documents'),
    _Fit('passwordEncryptedKeptDevice', 12, 290, sample: 'Documents'),
    _Fit('stopIsntAvailableServerYet', 12, 187, sample: 'Documents'),
    // Why the power waits for the display (two lines under a greyed row), and
    // why a request for it was not taken (a notice of two lines).
    _Fit('consoleOpeningClosingPowerAvailable', 12, 187),
    _Fit('screenBeingSetUpPowerAvailable', 12, 187),
    _Fit('consoleOpeningClosingTryAgain', 13, 296),
    _Fit('screenBeingSetUpTryAgain', 13, 296),
    _Fit('plannedMaintenance', 12, 109, bold: true, sample: 'Documents'),
    _Fit('recommended2', 12, 58, bold: true),
    _Fit('couldntConfirmShortcutWasSent', 13, 228, bold: true),
    _Fit('onlyFoldersYouChooseShared', 12.5, 280, bold: true),
    _Fit('serverIsntRespondingMomentRetrying', 13, 300, bold: true),
    _Fit('changesAsSoonAsHost', 12.5, 225, bold: true),
    _Fit('statusCheckedAgainWhenFinishes', 12.5, 250, bold: true),
    _Fit('openDesktopConsoleCheckHost', 12.5, 250, bold: true),
    _Fit('checkServiceStatusLocalPcs', 12.5, 250, bold: true),
    _Fit('virtualDisplayNeedsCheckedHost', 12.5, 250, bold: true),
    _Fit('youCanRepairHostSettings', 12.5, 250, bold: true),
    _Fit('updateHostConnectLocked', 12.5, 250, bold: true),
    // 모니터링 (app-monitoring-v1) on a phone: the four names above their
    // numbers (two tiles a row: 160 less the edges and the mark), the notes
    // under a list (328 less the mark), the search's hint, an empty list's
    // line, and what is told when the server cannot be read.
    _Fit('usageSignedInNow', 12, 117, bold: true),
    _Fit('usageConnectedNow', 12, 117, bold: true),
    _Fit('usageSignInsToday', 12, 117, bold: true),
    _Fit('usageConnectionsToday', 12, 117, bold: true),
    _Fit('usageStaysNote', 12, 308),
    _Fit('usageAwayNote', 12, 308),
    _Fit('usageZoneNote', 12, 308, sample: 'Asia/Seoul'),
    _Fit('usageSearchHint', 14, 250),
    _Fit('usageNobodySignedIn', 13.5, 288),
    _Fit('usageNoEventsDay', 13.5, 288),
    _Fit('usageNoMatch', 13.5, 288),
    _Fit('usageNoRecordsPeriod', 13.5, 288),
    _Fit('usageTruncated', 12.5, 300),
    _Fit('usageHistoryCapped', 12.5, 300, sample: '10000'),
    _Fit('usageFailUnreachable', 12.5, 300),
    _Fit('usageFailNotAdmin', 12.5, 300),
    _Fit('usageFailUnsupported', 12.5, 300),
    _Fit('usageFailBusy', 12.5, 300),
    _Fit('usageFailSignedOut', 12.5, 300),
    _Fit('usageFailOther', 12.5, 300),
    // A day's count line and a period's total with numbers of real length.
    _Fit('usageCounts', 12.5, 250, bold: true, sample: '128'),
    _Fit('usageRankUser', 12.5, 280, sample: '1284'),
    _Fit('usageRankDesktop', 12.5, 280, sample: '1284'),
  ];

  test('Android texts fit the line they are shown on, in both languages', () async {
    for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
      final loader = FontLoader('Pretendard')
        ..addFont(
          Future.value(
            ByteData.sublistView(
              File('assets/fonts/Pretendard-$weight.otf').readAsBytesSync(),
            ),
          ),
        );
      await loader.load();
    }
    final over = <String>[];
    for (final lang in ['ko', 'en']) {
      final arb = jsonDecode(
        File('lib/l10n/app_$lang.arb').readAsStringSync(),
      ) as Map<String, dynamic>;
      for (final fit in fits) {
        final raw = arb[fit.key];
        expect(raw, isA<String>(), reason: '$lang ${fit.key}');
        // Of a plural its longest form.
        final plain = (raw as String).replaceFirstMapped(
          RegExp(r'^\{\w+, plural, .*other\{(.*)\}\}$'),
          (match) => match[1]!,
        );
        final text = plain.replaceAllMapped(
          RegExp(r'\{[a-zA-Z0-9_]+\}'),
          (_) => fit.sample ?? 'XXXXXX',
        );
        for (final line in text.split('\n')) {
          final painter = TextPainter(
            text: TextSpan(
              text: line,
              style: TextStyle(
                fontFamily: 'Pretendard',
                fontSize: fit.font,
                fontWeight: fit.bold ? FontWeight.w600 : FontWeight.w400,
              ),
            ),
            textDirection: TextDirection.ltr,
          )..layout();
          if (painter.width > fit.limit) {
            over.add(
              '$lang ${fit.key}: ${painter.width.round()} > ${fit.limit.round()} "$line"',
            );
          }
          painter.dispose();
        }
      }
    }
    expect(over, isEmpty, reason: over.join('\n'));
  });
}
