import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:umeshu/src/messages.g.dart' show UmeshuEventsApi;
import 'package:umeshu/umeshu.dart';

const component = {
  'kind': 'fex-wow64',
  'installed': true,
  'version': '1.2',
  'path': '/runtime/fex',
  'detail': null,
};
const facts = '''{ "arch": "x86", "engine": "kirikiri",
  "primary_executable": "game.exe", "detected_locale": "cp932",
  "recommended_graphics": "gdi_dirty_surface", "schema_version": 1 }''';
const session = {
  'session_id': 's1',
  'title': 'Sample',
  'exit_code': 0,
  'abnormal': false,
  'log_dir': null,
  'summary': 'Exited normally',
};

class FakeHost extends Fake implements UmeshuHostApi {
  final calls = <List<Object?>>[];
  final activityResult = Completer<String>();
  PlatformException? error;

  @override
  Future<bool> isSupported() async => true;
  @override
  Future<String> backendInfo() async {
    if (error case final failure?) throw failure;
    return jsonEncode({
      'backend_id': 'umeshu',
      'readiness': {
        'ready_for_x86': true,
        'ready_for_x64': false,
        'missing_for_x86': [],
        'missing_for_x64': ['fex-arm64ec'],
        'components': [component],
      },
    });
  }

  @override
  Future<String> deviceCaps() async => '{"api_level":33}';
  @override
  Future<String> settingsSchema() async => '{"schema_version":1}';
  @override
  Future<String> detect(String gameDir) async {
    calls.add(['detect', gameDir]);
    return facts;
  }

  @override
  Future<String> plan(
    String factsJson,
    String? settingsJson,
    String? overridesJson,
  ) async {
    calls.add(['plan', factsJson, settingsJson, overridesJson]);
    return '{"prefix_id":"vn"}';
  }

  @override
  Future<void> validatePlan(String planJson) async =>
      calls.add(['validate', planJson]);
  @override
  Future<String> installComponentFile(
    String kind,
    String path,
    String? sha256,
    String? version,
  ) async {
    calls.add(['file', kind, path, sha256, version]);
    return jsonEncode(component);
  }

  @override
  Future<String> installComponentZip(
    String kind,
    String path,
    String? sha256,
    String? version,
  ) async {
    calls.add(['zip', kind, path, sha256, version]);
    return jsonEncode({...component, 'kind': kind});
  }

  @override
  Future<void> removeComponent(String kind) async =>
      calls.add(['remove', kind]);
  @override
  Future<String> listPrefixes() async => jsonEncode([
    {
      'prefix_id': 'vn',
      'dir': '/prefixes/vn',
      'size_bytes': 4294967300,
      'last_modified_ms': 1723456789012,
      'initialized': true,
      'save_dirs': ['/saves'],
    },
  ]);
  @override
  Future<void> deletePrefix(String prefixId) async =>
      calls.add(['delete', prefixId]);
  @override
  Future<void> resetPrefix(String prefixId) async =>
      calls.add(['reset', prefixId]);
  @override
  Future<String> launch(String requestJson) {
    calls.add(['launch', jsonDecode(requestJson)]);
    return activityResult.future;
  }

  @override
  Future<void> updateLiveSettings(String sessionId, String patchJson) async =>
      calls.add(['update', sessionId, jsonDecode(patchJson)]);
  @override
  Future<void> stop(String sessionId) async => calls.add(['stop', sessionId]);
}

void main() {
  test('preserves optional diagnostics and unknown fields', () {
    const details = {'primary_id': 7, 'future': true};
    expect(UmeshuSessionResult.fromJson(session).diagnostics, isNull);
    final result = UmeshuSessionResult.fromJson({
      ...session,
      'diagnostics': details,
    });
    expect(result.diagnostics, details);
  });
  TestWidgetsFlutterBinding.ensureInitialized();
  late FakeHost host;
  late Umeshu api;
  setUp(() {
    host = FakeHost();
    api = Umeshu(hostApi: host);
  });

  test(
    'reads nested backend readiness, raw metadata and device capabilities',
    () async {
      expect(await api.isSupported(), isTrue);
      final info = await api.backendInfo();
      expect(info.readyForX86, isTrue);
      expect(info.readyForX64, isFalse);
      expect(info.missingForX86, isEmpty);
      expect(info.missingForX64, ['fex-arm64ec']);
      expect(info.raw['backend_id'], 'umeshu');
      expect(info.components.single.kind, 'fex-wow64');
      expect(await api.deviceCaps(), {'api_level': 33});
      expect(await api.settingsSchema(), {'schema_version': 1});
    },
  );

  test(
    'detects, passes unmodified facts to the planner and validates its JSON',
    () async {
      final game = await api.detect('/games/vn');
      expect(
        [
          game.arch,
          game.engine,
          game.primaryExecutable,
          game.detectedLocale,
          game.recommendedGraphics,
        ],
        ['x86', 'kirikiri', 'game.exe', 'cp932', 'gdi_dirty_surface'],
      );
      expect(game.rawJson, facts);
      expect(game.missingRuntimeDlls, isEmpty);
      final plan = await api.plan(
        factsJson: game.rawJson,
        settingsJson: '{}',
        overridesJson: '{"scaling":"fit"}',
      );
      expect(plan, '{"prefix_id":"vn"}');
      await api.validatePlan(plan);
      await api.plan(factsJson: facts);
      expect(host.calls, [
        ['detect', '/games/vn'],
        ['plan', facts, '{}', '{"scaling":"fit"}'],
        ['validate', plan],
        ['plan', facts, null, null],
      ]);
    },
  );

  test('encodes fill and Windows version and preserves missing DLLs', () async {
    const settings = UmeshuGameSettings(
      windowsVersion: 'win7',
      scaling: UmeshuScalingMode.fill,
    );
    expect(jsonEncode(const UmeshuGameSettings()), '{}');
    expect(UmeshuScalingMode.fill.nativeId, 3);
    final game = UmeshuGameFacts.fromJson({
      ...jsonDecode(facts) as Map<String, Object?>,
      'missing_runtime_dlls': ['mfc42u.dll', 'mscoree.dll'],
    });
    expect(game.missingRuntimeDlls, ['mfc42u.dll', 'mscoree.dll']);
    expect(
      jsonDecode(game.rawJson)['missing_runtime_dlls'],
      game.missingRuntimeDlls,
    );
    await api.plan(factsJson: game.rawJson, settingsJson: jsonEncode(settings));
    await api.updateLiveSettings('s1', scaling: UmeshuScalingMode.fill.name);
    expect(host.calls, [
      [
        'plan',
        game.rawJson,
        '{"windows_version":"win7","scaling":"fill"}',
        null,
      ],
      [
        'update',
        's1',
        {'scaling': 'fill'},
      ],
    ]);
  });

  test(
    'installs both component formats and removes the selected kind',
    () async {
      final status = await api.installComponentFile(
        'fex-wow64',
        '/fex.dll',
        sha256: 'hash',
        version: '1.2',
      );
      expect(
        [
          status.kind,
          status.installed,
          status.version,
          status.path,
          status.detail,
        ],
        ['fex-wow64', true, '1.2', '/runtime/fex', null],
      );
      final zip = await api.installComponentZip('dxvk-x64', '/dxvk.zip');
      expect(zip.kind, 'dxvk-x64');
      await api.removeComponent(zip.kind);
      expect(host.calls, [
        ['file', 'fex-wow64', '/fex.dll', 'hash', '1.2'],
        ['zip', 'dxvk-x64', '/dxvk.zip', null, null],
        ['remove', 'dxvk-x64'],
      ]);
    },
  );

  test(
    'reads prefix byte count and epoch milliseconds and forwards prefix IDs',
    () async {
      final prefix = (await api.listPrefixes()).single;
      expect(
        [
          prefix.prefixId,
          prefix.dir,
          prefix.initialized,
          prefix.sizeBytes,
          prefix.lastModified.millisecondsSinceEpoch,
          prefix.saveDirs,
        ],
        [
          'vn',
          '/prefixes/vn',
          true,
          4294967300,
          1723456789012,
          ['/saves'],
        ],
      );
      await api.resetPrefix('vn');
      await api.deletePrefix('vn');
      expect(host.calls, [
        ['reset', 'vn'],
        ['delete', 'vn'],
      ]);
    },
  );

  test(
    'launch waits for the activity result and allows session control while pending',
    () async {
      const request = UmeshuLaunchRequest(
        title: 'Sample',
        gameDir: '/games/vn',
        sessionId: 's1',
        planJson: '{}',
        settingsJson: '{"locale":"cp932"}',
        overridesJson: '{"scaling":"integer"}',
        showOverlay: true,
      );
      final pending = api.launch(request);
      await api.updateLiveSettings('s1', frameRateCap: 30, scaling: 'integer');
      await api.updateLiveSettings(
        's1',
        scaling: 'stretch',
        touchMode: 'trackpad',
        fastForwardMode: 'toggle',
      );
      await api.stop('s1');
      expect(host.calls, [
        [
          'launch',
          {
            'title': 'Sample',
            'game_dir': '/games/vn',
            'session_id': 's1',
            'plan_json': '{}',
            'settings_json': '{"locale":"cp932"}',
            'overrides_json': '{"scaling":"integer"}',
            'show_overlay': true,
          },
        ],
        [
          'update',
          's1',
          {'frame_rate_cap': 30, 'scaling': 'integer'},
        ],
        [
          'update',
          's1',
          {
            'scaling': 'stretch',
            'touch_mode': 'trackpad',
            'fast_forward_mode': 'toggle',
          },
        ],
        ['stop', 's1'],
      ]);
      expect(
        UmeshuLaunchRequest.fromJson(request.toJson()).toJson(),
        request.toJson(),
      );
      expect(
        const UmeshuLaunchRequest(
          title: 'Sample',
          gameDir: '/games/vn',
        ).toJson(),
        {'title': 'Sample', 'game_dir': '/games/vn', 'show_overlay': false},
      );
      host.activityResult.complete(jsonEncode(session));
      final result = await pending;
      expect(
        [
          result.sessionId,
          result.title,
          result.exitCode,
          result.abnormal,
          result.logDir,
          result.summary,
        ],
        ['s1', 'Sample', 0, false, null, 'Exited normally'],
      );
    },
  );

  test(
    'broadcasts Pigeon callbacks in order and skips unknown event types',
    () async {
      final stream = api.events;
      expect(stream.isBroadcast, isTrue);
      final received = stream.take(3).toList();
      final secondListener = Umeshu.instance.events.take(3).toList();
      final messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      Future<void> send(Map<String, Object?> event) =>
          messenger.handlePlatformMessage(
            'dev.flutter.pigeon.umeshu.UmeshuEventsApi.onEvent',
            UmeshuEventsApi.pigeonChannelCodec.encodeMessage([
              jsonEncode(event),
            ]),
            (_) {},
          );
      await send({'type': 'future-event'});
      await send({
        'type': 'lifecycle',
        'session_id': 's1',
        'state': 'running',
        'wine_pid': 123,
      });
      await send({
        'type': 'frame',
        'session_id': 's1',
        'frame': 4294967301,
        'width': 1920,
        'height': 1080,
        'content_width': 800,
        'content_height': 600,
        'scaling': 'fit',
      });
      await send({
        'type': 'exit',
        'session_id': 's1',
        'result': {
          ...session,
          'abnormal': true,
          'exit_code': null,
          'log_dir': '/logs/1',
          'summary': 'Stopped',
        },
      });
      final events = await received;
      expect(await secondListener, events);
      expect(events.map((e) => e.sessionId), everyElement('s1'));
      final lifecycle = events[0] as UmeshuLifecycleEvent;
      expect(
        [lifecycle.state, lifecycle.message, lifecycle.winePid],
        [UmeshuSessionState.running, null, 123],
      );
      final frame = events[1] as UmeshuFrameEvent;
      expect(
        [
          frame.frame,
          frame.width,
          frame.height,
          frame.contentWidth,
          frame.contentHeight,
          frame.scaling,
        ],
        [4294967301, 1920, 1080, 800, 600, 'fit'],
      );
      final result = (events[2] as UmeshuExitEvent).result;
      expect(
        [
          result.sessionId,
          result.abnormal,
          result.exitCode,
          result.logDir,
          result.summary,
        ],
        ['s1', true, null, '/logs/1', 'Stopped'],
      );
    },
  );

  test('decodes each lifecycle state and its optional message', () {
    for (final state in UmeshuSessionState.values) {
      final event = UmeshuLifecycleEvent.fromJson({
        'session_id': 's1',
        'state': state.name,
        'message': 'status',
      });
      expect(event.state, state);
      expect(event.message, 'status');
      expect(event.winePid, isNull);
    }
  });

  for (final code in [
    'unsupported',
    'invalid_argument',
    'not_found',
    'session_not_active',
    'internal_error',
    'channel-error',
  ]) {
    test(
      'maps PlatformException $code and preserves the native message',
      () async {
        host.error = PlatformException(code: code, message: 'native message');
        await expectLater(
          api.backendInfo(),
          throwsA(
            isA<UmeshuException>()
                .having(
                  (e) => e.code,
                  'code',
                  code == 'channel-error' ? 'internal_error' : code,
                )
                .having((e) => e.message, 'message', 'native message'),
          ),
        );
      },
    );
  }

  test('platforms without a native plugin report unsupported', () async {
    debugDefaultTargetPlatformOverride = TargetPlatform.linux;
    addTearDown(() => debugDefaultTargetPlatformOverride = null);
    expect(await Umeshu.instance.isSupported(), isFalse);
    await expectLater(
      Umeshu.instance.backendInfo(),
      throwsA(
        isA<UmeshuException>().having((e) => e.code, 'code', 'unsupported'),
      ),
    );
  });
}
