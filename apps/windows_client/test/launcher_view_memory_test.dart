import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/launcher_memory.dart';
import 'package:multitap_client/data/session_guide_memory.dart';
import 'package:multitap_client/models/session_display_mode.dart';

void main() {
  group('session-mode-v1', () {
    const windowed = SessionDisplayMode.windowed;
    const fullscreen = SessionDisplayMode.fullscreen;
    const allMonitors = SessionDisplayMode.allMonitors;

    test('A desktop opens the way its window was left', () {
      const fresh = LauncherPreferences();
      expect(fresh.modeFor('pve-149'), windowed);
      // Opened in full screen from the menu: the next ordinary connection too.
      final opened = fresh.opened('pve-149', fullscreen);
      expect(opened.lastDesktop, 'pve-149');
      expect(opened.modeFor('pve-149'), fullscreen);
      expect(opened.modeFor('pve-170'), windowed);
      // Its user took the window out of full screen, and put it back.
      final restored = opened.left('pve-149', windowed);
      expect(restored.modeFor('pve-149'), windowed);
      expect(restored.modes, isEmpty);
      expect(restored.lastDesktop, 'pve-149');
      final again = restored.left('pve-149', fullscreen);
      expect(again.modeFor('pve-149'), fullscreen);
      // A window of another desktop changes only its own.
      final both = again.left('pve-170', fullscreen).left('pve-149', windowed);
      expect(both.modeFor('pve-170'), fullscreen);
      expect(both.modeFor('pve-149'), windowed);
      expect(both.lastDesktop, 'pve-149');
      // Opened in a window from the menu: a window the next time.
      expect(
        both.opened('pve-170', windowed).modeFor('pve-170'),
        windowed,
      );
    });

    test('Nothing to remember gives the same preferences back', () {
      final left = const LauncherPreferences().left('pve-149', fullscreen);
      expect(identical(left.left('pve-149', fullscreen), left), isTrue);
      expect(identical(left.left('pve-170', windowed), left), isTrue);
      expect(identical(left.left('pve-170', allMonitors), left), isTrue);
      expect(identical(left.left('pve-149', allMonitors), left), isTrue);
      expect(identical(left.left('pve-149', windowed), left), isFalse);
    });

    test('모든 모니터 is never what the ordinary connection opens', () {
      // It needs two monitors here and a Host that streams two outputs.
      const saved = LauncherPreferences(modes: {'pve-149': allMonitors});
      expect(saved.modeFor('pve-149'), windowed);
      expect(saved.opened('pve-170', windowed).modes, isEmpty);
      // Using it says nothing about a window or full screen: what was
      // remembered of the two stays.
      const fresh = LauncherPreferences();
      expect(fresh.opened('pve-149', allMonitors).modeFor('pve-149'), windowed);
      expect(fresh.opened('pve-149', allMonitors).lastDesktop, 'pve-149');
      expect(fresh.left('pve-149', allMonitors).modeFor('pve-149'), windowed);
      final full = fresh.opened('pve-149', fullscreen);
      expect(full.opened('pve-149', allMonitors).modeFor('pve-149'), fullscreen);
      expect(full.left('pve-149', allMonitors).modeFor('pve-149'), fullscreen);
    });

    test('Beyond the limit the desktop left longest ago is forgotten', () {
      var prefs = const LauncherPreferences();
      for (var i = 0; i < LauncherPreferences.mostModes; i++) {
        prefs = prefs.left('pve-${1000 + i}', fullscreen);
      }
      expect(prefs.modes, hasLength(LauncherPreferences.mostModes));
      // Left in full screen once more: it is the newest again.
      prefs = prefs.left('pve-1000', windowed).left('pve-1000', fullscreen);
      prefs = prefs.left('pve-9000', fullscreen);
      expect(prefs.modes, hasLength(LauncherPreferences.mostModes));
      expect(prefs.modeFor('pve-1001'), windowed);
      expect(prefs.modeFor('pve-1000'), fullscreen);
      expect(prefs.modeFor('pve-9000'), fullscreen);
    });

    test('The view and the filters keep what was remembered', () {
      final prefs = const LauncherPreferences()
          .left('pve-149', fullscreen)
          .withView(LauncherView.cards, smallCards: true)
          .withOrganize('tester', const OrganizePreference(sort: 'name'));
      expect(prefs.modeFor('pve-149'), fullscreen);
      expect(prefs.smallCards, isTrue);
      expect(
        prefs.left('pve-149', windowed).organizeFor('tester').sort,
        'name',
      );
      expect(prefs.left('pve-149', windowed).smallCards, isTrue);
    });
  });

  // A machine that changed its kind is listed under a new id
  // (lib/models/desktop_id.dart).
  group('a desktop with a new id', () {
    const windowed = SessionDisplayMode.windowed;
    const fullscreen = SessionDisplayMode.fullscreen;
    const pc = 'pc-00000000-0000-4000-8000-000000000001';

    test('opens in full screen as it was left under the old one, once', () {
      final before = const LauncherPreferences(lastDesktop: pc, smallCards: true)
          .left(pc, fullscreen);
      final after = before.takingOver({'pve-101': pc});
      expect(after.modes, {pc: fullscreen, 'pve-101': fullscreen});
      expect(after.carried, {'pve-101'});
      expect((after.lastDesktop, after.smallCards), (pc, true));
      expect(identical(after.takingOver({'pve-101': pc}), after), isTrue);
      // Left in a window after that: a window, whatever the old one says.
      final own = after.left('pve-101', windowed);
      expect(identical(own.takingOver({'pve-101': pc}), own), isTrue);
      expect(own.modeFor('pve-101'), windowed);
      expect(own.modeFor(pc), fullscreen);
      // Its kind changes back, to a third id: what it was left as last.
      final third = own.takingOver({'pve-10000000101': 'pve-101'});
      expect(identical(third, own), isTrue);
      expect(
        own
            .left('pve-101', fullscreen)
            .takingOver({'pve-10000000101': 'pve-101'})
            .modeFor('pve-10000000101'),
        fullscreen,
      );
    });

    test('keeps its own, and nothing is made up for the others', () {
      final own = const LauncherPreferences().left('pve-101', fullscreen);
      expect(identical(own.takingOver({'pve-101': pc}), own), isTrue);
      expect(identical(own.takingOver(const {}), own), isTrue);
      const fresh = LauncherPreferences();
      expect(identical(fresh.takingOver({'pve-101': pc}), fresh), isTrue);
    });

    test('is kept with the other choices, and never beyond the limit', () {
      var prefs = const LauncherPreferences().left(pc, fullscreen);
      prefs = prefs
          .takingOver({'pve-101': pc})
          .opened('pve-101', windowed)
          .withView(LauncherView.cards, showPreviews: false)
          .withOrganize('tester', const OrganizePreference(sort: 'name'));
      expect(prefs.carried, {'pve-101'});
      for (var i = 0; i < LauncherPreferences.mostModes + 20; i++) {
        prefs = prefs
            .left(pc, windowed)
            .left(pc, fullscreen)
            .takingOver({'pve-${1000 + i}': pc});
      }
      expect(prefs.modes, hasLength(LauncherPreferences.mostModes));
      expect(prefs.carried, hasLength(LauncherPreferences.mostModes));
      expect(prefs.carried, contains('pve-1275'));
      expect(prefs.carried, isNot(contains('pve-101')));
    });
  });

  test(
    'Legacy view inputs become cards without changing other conveniences',
    () {
      final original =
          const LauncherPreferences(
            lastDesktop: 'pve-149',
            modes: {'pve-149': SessionDisplayMode.fullscreen},
            view: LauncherView.mini,
            showPreviews: false,
          ).withOrganize(
            'tester',
            const OrganizePreference(status: 'running', sort: 'name'),
          );
      final changed = original
          .opened('pve-170', SessionDisplayMode.windowed)
          .withView(LauncherView.list);
      expect(changed.view, LauncherView.cards);
      expect(changed.showPreviews, isFalse);
      expect(changed.lastDesktop, 'pve-170');
      expect(changed.modeFor('pve-149'), SessionDisplayMode.fullscreen);
      expect(changed.modeFor('pve-170'), SessionDisplayMode.windowed);
      expect(changed.modes, {'pve-149': SessionDisplayMode.fullscreen});
      expect(changed.organizeFor('tester').sort, 'name');
      expect(
        changed.withOrganize('other', const OrganizePreference()).view,
        LauncherView.cards,
      );
      expect(
        changed
            .withView(LauncherView.cards, showPreviews: true)
            .organizeFor('tester')
            .status,
        'running',
      );
    },
  );

  group('local launcher presentation file', () {
    late Directory directory;
    late File file;
    setUp(() {
      directory = Directory.systemTemp.createTempSync('totb-launcher-view-');
      file = File('${directory.path}/launcher.json');
    });
    tearDown(() {
      expect(
        directory.absolute.path,
        startsWith(
          '${Directory.systemTemp.absolute.path}${Platform.pathSeparator}',
        ),
      );
      directory.deleteSync(recursive: true);
    });

    test('All legacy inputs save cards and preserve preview and unrelated preferences', () async {
      final memory = FileLauncherMemory(file);
      await memory.saveTrayNoticeShown();
      for (final view in LauncherView.values) {
        await memory.save(
          'https://one.example',
          LauncherPreferences(view: view, showPreviews: false),
        );
        await memory.save(
          'https://two.example',
          const LauncherPreferences(view: LauncherView.list),
        );
        final stored = await FileLauncherMemory(file)
            .load('https://one.example');
        expect(stored.view, LauncherView.cards);
        expect(stored.showPreviews, isFalse);
        expect(
          (await memory.load('https://two.example')).view,
          LauncherView.cards,
        );
        expect(await memory.loadTrayNoticeShown(), isTrue);
      }
      final entry =
          (jsonDecode(await file.readAsString()) as Map)['https://one.example']
              as Map;
      expect(entry['view'], 'cards');
      expect(entry['showPreviews'], isFalse);
      expect(entry.keys, isNot(contains('token')));
      expect(entry.keys, isNot(contains('password')));
    });

    test(
      'Every prior raw layout reads as cards and retains preview settings',
      () async {
        for (final view in LauncherView.values) {
          await file.writeAsString(
            jsonEncode({
              'https://one.example': {
                'view': view.name,
                'showPreviews': false,
                'lastDesktop': 'pve-149',
                'modes': {'pve-149': 'fullscreen'},
              },
            }),
          );
          final restored = await FileLauncherMemory(file)
              .load('https://one.example');
          expect(restored.view, LauncherView.cards, reason: view.name);
          expect(restored.showPreviews, isFalse);
          expect(restored.lastDesktop, 'pve-149');
          expect(restored.modeFor('pve-149'), SessionDisplayMode.windowed);
          expect(restored.modes, isEmpty);
        }
      },
    );

    test('The desktops left in full screen are kept for each server', () async {
      final memory = FileLauncherMemory(file);
      await memory.save(
        'https://one.example',
        const LauncherPreferences(showPreviews: false)
            .left('pve-149', SessionDisplayMode.fullscreen)
            .left('pc-6f.b_0', SessionDisplayMode.fullscreen),
      );
      await memory.save(
        'https://two.example',
        const LauncherPreferences().left(
          'pve-149',
          SessionDisplayMode.windowed,
        ),
      );
      final one = await FileLauncherMemory(file).load('https://one.example');
      expect(one.modes.keys, ['pve-149', 'pc-6f.b_0']);
      expect(one.modeFor('pve-149'), SessionDisplayMode.fullscreen);
      expect(one.modeFor('pc-6f.b_0'), SessionDisplayMode.fullscreen);
      expect(one.modeFor('pve-170'), SessionDisplayMode.windowed);
      expect(one.showPreviews, isFalse);
      final two = await FileLauncherMemory(file).load('https://two.example');
      expect(two.modeFor('pve-149'), SessionDisplayMode.windowed);
      final raw = jsonDecode(await file.readAsString()) as Map;
      expect((raw['https://one.example'] as Map)['fullscreen'], [
        'pve-149',
        'pc-6f.b_0',
      ]);
      expect(
        (raw['https://two.example'] as Map).containsKey('fullscreen'),
        isFalse,
      );
      // Out of full screen again: the list goes with its last desktop.
      await memory.save(
        'https://one.example',
        one
            .left('pve-149', SessionDisplayMode.windowed)
            .left('pc-6f.b_0', SessionDisplayMode.windowed),
      );
      expect(
        ((jsonDecode(await file.readAsString()) as Map)['https://one.example']
                as Map)
            .containsKey('fullscreen'),
        isFalse,
      );
    });

    test('What a desktop took over from its old id is written once, and read '
        'back', () async {
      const server = 'https://one.example';
      const pc = 'pc-00000000-0000-4000-8000-000000000001';
      Future<Map> raw() async =>
          (jsonDecode(await file.readAsString()) as Map)[server] as Map;
      await FileLauncherMemory(file).save(
        server,
        const LauncherPreferences().left(pc, SessionDisplayMode.fullscreen),
      );
      // Nobody's id changed: the file is the one that earlier apps write.
      expect((await raw()).containsKey('carried'), isFalse);
      final before = await FileLauncherMemory(file).load(server);
      await FileLauncherMemory(file).save(
        server,
        before
            .takingOver({'pve-101': pc})
            .left('pve-101', SessionDisplayMode.windowed),
      );
      expect((await raw())['carried'], ['pve-101']);
      expect((await raw())['fullscreen'], [pc]);
      final next = await FileLauncherMemory(file).load(server);
      expect(next.carried, {'pve-101'});
      expect(
        next.takingOver({'pve-101': pc}).modeFor('pve-101'),
        SessionDisplayMode.windowed,
      );
      for (final bad in <Object?>['pve-101', {'pve-101': true}, 7, null]) {
        await file.writeAsString(
          jsonEncode({
            server: {'carried': bad},
          }),
        );
        expect((await FileLauncherMemory(file).load(server)).carried, isEmpty);
      }
      await file.writeAsString(
        jsonEncode({
          server: {
            'carried': ['pve-101', 7, null, 'two words', '', 'a' * 129, 'pve-102'],
          },
        }),
      );
      expect((await FileLauncherMemory(file).load(server)).carried, {
        'pve-101',
        'pve-102',
      });
    });

    test('Only desktop ids are read from the saved list', () async {
      for (final raw in <Object?>[
        'pve-149',
        {'pve-149': true},
        7,
        null,
      ]) {
        await file.writeAsString(
          jsonEncode({
            'https://one.example': {'fullscreen': raw},
          }),
        );
        expect(
          (await FileLauncherMemory(file).load('https://one.example')).modes,
          isEmpty,
          reason: '$raw',
        );
      }
      await file.writeAsString(
        jsonEncode({
          'https://one.example': {
            'fullscreen': [
              'pve-149',
              7,
              null,
              'two words',
              '',
              'a' * 129,
              ['pve-170'],
              'pve-149',
              'pve-171',
            ],
          },
        }),
      );
      expect(
        (await FileLauncherMemory(file).load('https://one.example')).modes.keys,
        ['pve-149', 'pve-171'],
      );
      await file.writeAsString(
        jsonEncode({
          'https://one.example': {
            'fullscreen': [for (var i = 0; i < 400; i++) 'pve-${1000 + i}'],
          },
        }),
      );
      final many = await FileLauncherMemory(file).load('https://one.example');
      expect(many.modes, hasLength(LauncherPreferences.mostModes));
      expect(many.modeFor('pve-1000'), SessionDisplayMode.fullscreen);
      expect(many.modeFor('pve-1399'), SessionDisplayMode.windowed);
    });

    test('The session bar is kept for each account and server, apart from what the launcher writes', () async {
      String key(String server, String account) =>
          sessionGuideAccountKey(Uri.parse(server), account)!;
      final one = key('https://one.example', 'a');
      // Every session window reads and writes on its own.
      FileLauncherMemory window() => FileLauncherMemory(file);
      final fresh = await window().sessionBar(one)!.load();
      expect((fresh.pinned, fresh.place), (false, 0));
      await window().sessionBar(one)!.save(pinned: true);
      await window().sessionBar(one)!.save(place: -120.5);
      await window().save('https://one.example', const LauncherPreferences());
      final left = await window().sessionBar(one)!.load();
      expect((left.pinned, left.place), (true, -120.5));
      for (final other in [
        key('https://one.example', 'b'),
        key('https://two.example', 'a'),
      ]) {
        final bar = await window().sessionBar(other)!.load();
        expect((bar.pinned, bar.place), (false, 0));
      }
      // Without an account key, or with what is none, nothing is kept.
      for (final none in [null, '', '../launcher', 'tester']) {
        expect(window().sessionBar(none), isNull);
      }
      expect(await file.readAsString(), isNot(contains(one)));
    });

    test('A damaged session bar file reads as folded in the middle', () async {
      final account = sessionGuideAccountKey(
        Uri.parse('https://one.example'),
        'a',
      )!;
      final bar = FileLauncherMemory(file).sessionBar(account)!;
      await bar.save(pinned: true, place: 40);
      final saved = File('${directory.path}/session-bars/$account.json');
      for (final raw in [
        '',
        '[]',
        '{"pinned": "true", "place": "40"}',
        '{"pinned": 1, "place": 1e999}',
      ]) {
        await saved.writeAsString(raw);
        final read = await bar.load();
        expect((read.pinned, read.place), (false, 0), reason: raw);
      }
      await bar.save(place: 12);
      expect((await bar.load()).place, 12);
    });

    test('Older or invalid values retain the default card view and visible previews', () async {
      for (final raw in <Map<String, Object?>>[
        {},
        {'view': 'unknown', 'showPreviews': 'false'},
        {'view': 7, 'showPreviews': null},
      ]) {
        await file.writeAsString(jsonEncode({'https://one.example': raw}));
        final restored = await FileLauncherMemory(file)
            .load('https://one.example');
        expect(restored.view, LauncherView.cards);
        expect(restored.showPreviews, isTrue);
      }
    });

    test(
      'Old mode entries are ignored and removed on the next preference save',
      () async {
        for (final mode in ['fullscreen', 'allMonitors']) {
          await file.writeAsString(
            jsonEncode({
              'https://one.example': {
                'lastDesktop': 'pve-149',
                'modes': {'pve-149': mode},
                'showPreviews': false,
                'organize': {
                  'tester': {
                    'chip': 'all',
                    'status': 'running',
                    'sort': 'name',
                  },
                },
              },
            }),
          );
          final memory = FileLauncherMemory(file);
          final restored = await memory.load('https://one.example');
          expect(restored.modeFor('pve-149'), SessionDisplayMode.windowed);
          expect(restored.modes, isEmpty);
          await memory.save(
            'https://one.example',
            restored.opened('pve-149', SessionDisplayMode.fullscreen),
          );
          final entry =
              (jsonDecode(await file.readAsString())
                      as Map)['https://one.example']
                  as Map;
          expect(entry.containsKey('modes'), isFalse);
          expect(entry['fullscreen'], ['pve-149']);
          expect(
            (await memory.load('https://one.example')).modeFor('pve-149'),
            SessionDisplayMode.fullscreen,
          );
          expect(entry['lastDesktop'], 'pve-149');
          expect(entry['showPreviews'], isFalse);
          expect(
            (await memory.load('https://one.example'))
                .organizeFor('tester')
                .sort,
            'name',
          );
        }
      },
    );
  });
}
