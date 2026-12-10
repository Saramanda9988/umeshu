import 'dart:async';
import 'dart:convert';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

import 'src/messages.g.dart';
import 'src/models.dart';

export 'src/messages.g.dart' show UmeshuHostApi;
export 'src/models.dart';

Map<String, Object?> _object(String json) =>
    jsonDecode(json) as Map<String, Object?>;

class _Events implements UmeshuEventsApi {
  final controller = StreamController<UmeshuSessionEvent>.broadcast();

  _Events() {
    UmeshuEventsApi.setUp(this);
  }

  @override
  void onEvent(String eventJson) {
    final event = UmeshuSessionEvent.fromJson(_object(eventJson));
    if (event != null) controller.add(event);
  }
}

class Umeshu {
  Umeshu({UmeshuHostApi? hostApi})
    : _host = hostApi ?? UmeshuHostApi(),
      _injected = hostApi != null;

  static final Umeshu instance = Umeshu();
  final UmeshuHostApi _host;
  final bool _injected;
  static final _events = _Events();

  // Each isolate has one incoming Pigeon channel, shared by all facades.
  Stream<UmeshuSessionEvent> get events => _events.controller.stream;

  bool get _hasHost =>
      _injected ||
      (!kIsWeb &&
          (defaultTargetPlatform == TargetPlatform.android ||
              defaultTargetPlatform == TargetPlatform.iOS));

  Future<T> _call<T>(Future<T> Function() invoke) async {
    if (!_hasHost) {
      throw const UmeshuException('unsupported', 'Umeshu requires Android.');
    }
    try {
      return await invoke();
    } on PlatformException catch (error) {
      final code = switch (error.code) {
        'unsupported' ||
        'invalid_argument' ||
        'not_found' ||
        'session_not_active' => error.code,
        _ => 'internal_error',
      };
      throw UmeshuException(code, error.message ?? error.code);
    }
  }

  Future<bool> isSupported() async =>
      _hasHost && await _call(_host.isSupported);
  Future<UmeshuBackendInfo> backendInfo() async =>
      UmeshuBackendInfo.fromJson(_object(await _call(_host.backendInfo)));
  Future<Map<String, Object?>> deviceCaps() async =>
      _object(await _call(_host.deviceCaps));
  Future<Map<String, Object?>> settingsSchema() async =>
      _object(await _call(_host.settingsSchema));

  Future<UmeshuGameFacts> detect(String gameDir) async {
    final json = await _call(() => _host.detect(gameDir));
    return UmeshuGameFacts.fromJson(_object(json), rawJson: json);
  }

  Future<String> plan({
    required String factsJson,
    String? settingsJson,
    String? overridesJson,
  }) => _call(() => _host.plan(factsJson, settingsJson, overridesJson));
  Future<void> validatePlan(String planJson) =>
      _call(() => _host.validatePlan(planJson));

  Future<UmeshuComponentStatus> installComponentFile(
    String kind,
    String path, {
    String? sha256,
    String? version,
  }) async => UmeshuComponentStatus.fromJson(
    _object(
      await _call(
        () => _host.installComponentFile(kind, path, sha256, version),
      ),
    ),
  );
  Future<UmeshuComponentStatus> installComponentZip(
    String kind,
    String path, {
    String? sha256,
    String? version,
  }) async => UmeshuComponentStatus.fromJson(
    _object(
      await _call(() => _host.installComponentZip(kind, path, sha256, version)),
    ),
  );
  Future<void> removeComponent(String kind) =>
      _call(() => _host.removeComponent(kind));

  Future<List<UmeshuPrefixInfo>> listPrefixes() async {
    final list = jsonDecode(await _call(_host.listPrefixes)) as List;
    return list
        .cast<Map<String, Object?>>()
        .map(UmeshuPrefixInfo.fromJson)
        .toList();
  }

  Future<void> deletePrefix(String prefixId) =>
      _call(() => _host.deletePrefix(prefixId));
  Future<void> resetPrefix(String prefixId) =>
      _call(() => _host.resetPrefix(prefixId));

  /// Opens the Android game activity and completes when it finishes.
  Future<UmeshuSessionResult> launch(UmeshuLaunchRequest request) async =>
      UmeshuSessionResult.fromJson(
        _object(await _call(() => _host.launch(jsonEncode(request.toJson())))),
      );

  Future<void> updateLiveSettings(
    String sessionId, {
    int? frameRateCap,
    String? scaling,
    String? touchMode,
    String? fastForwardMode,
  }) => _call(
    () => _host.updateLiveSettings(
      sessionId,
      jsonEncode({
        'frame_rate_cap': ?frameRateCap,
        'scaling': ?scaling,
        'touch_mode': ?touchMode,
        'fast_forward_mode': ?fastForwardMode,
      }),
    ),
  );
  Future<void> stop(String sessionId) => _call(() => _host.stop(sessionId));
}
