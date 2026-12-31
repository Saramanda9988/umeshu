import 'dart:convert';

enum UmeshuScalingMode {
  fit(0),
  integer(1),
  stretch(2),
  fill(3);

  const UmeshuScalingMode(this.nativeId);
  final int nativeId;
}

/// Encode with jsonEncode for the settingsJson argument of plan or launch.
class UmeshuGameSettings {
  const UmeshuGameSettings({this.windowsVersion, this.scaling});

  final String? windowsVersion;
  final UmeshuScalingMode? scaling;

  Map<String, Object?> toJson() => {
    'windows_version': ?windowsVersion,
    'scaling': ?scaling?.name,
  };
}

class UmeshuLaunchRequest {
  const UmeshuLaunchRequest({
    required this.title,
    required this.gameDir,
    this.sessionId,
    this.planJson,
    this.settingsJson,
    this.overridesJson,
    this.showOverlay = false,
  });

  final String title, gameDir;
  final String? sessionId, planJson, settingsJson, overridesJson;
  final bool showOverlay;

  factory UmeshuLaunchRequest.fromJson(Map<String, Object?> json) =>
      UmeshuLaunchRequest(
        title: json['title'] as String,
        gameDir: json['game_dir'] as String,
        sessionId: json['session_id'] as String?,
        planJson: json['plan_json'] as String?,
        settingsJson: json['settings_json'] as String?,
        overridesJson: json['overrides_json'] as String?,
        showOverlay: json['show_overlay'] as bool? ?? false,
      );

  Map<String, Object?> toJson() => {
    'title': title,
    'game_dir': gameDir,
    if (sessionId != null) 'session_id': sessionId,
    if (planJson != null) 'plan_json': planJson,
    if (settingsJson != null) 'settings_json': settingsJson,
    if (overridesJson != null) 'overrides_json': overridesJson,
    'show_overlay': showOverlay,
  };
}

class UmeshuBackendInfo {
  UmeshuBackendInfo.fromJson(Map<String, Object?> json)
    : this._(json, json['readiness'] as Map<String, Object?>);

  UmeshuBackendInfo._(this.raw, Map<String, Object?> readiness)
    : readyForX86 = readiness['ready_for_x86'] as bool,
      readyForX64 = readiness['ready_for_x64'] as bool,
      missingForX86 = List<String>.from(readiness['missing_for_x86'] as List),
      missingForX64 = List<String>.from(readiness['missing_for_x64'] as List),
      components = (readiness['components'] as List)
          .cast<Map<String, Object?>>()
          .map(UmeshuComponentStatus.fromJson)
          .toList();

  final bool readyForX86, readyForX64;
  final List<String> missingForX86, missingForX64;
  final List<UmeshuComponentStatus> components;
  final Map<String, Object?> raw;
}

class UmeshuGameFacts {
  UmeshuGameFacts.fromJson(Map<String, Object?> json, {String? rawJson})
    : arch = json['arch'] as String,
      engine = json['engine'] as String,
      primaryExecutable = json['primary_executable'] as String,
      detectedLocale = json['detected_locale'] as String,
      recommendedGraphics = json['recommended_graphics'] as String,
      missingRuntimeDlls = List<String>.from(
        json['missing_runtime_dlls'] as List? ?? const [],
      ),
      rawJson = rawJson ?? jsonEncode(json);

  final String arch,
      engine,
      primaryExecutable,
      detectedLocale,
      recommendedGraphics;
  final List<String> missingRuntimeDlls;
  final String rawJson;
}

class UmeshuComponentStatus {
  UmeshuComponentStatus.fromJson(Map<String, Object?> json)
    : kind = json['kind'] as String,
      installed = json['installed'] as bool,
      version = json['version'] as String?,
      path = json['path'] as String?,
      detail = json['detail'] as String?;

  final String kind;
  final bool installed;
  final String? version, path, detail;
}

class UmeshuPrefixInfo {
  UmeshuPrefixInfo.fromJson(Map<String, Object?> json)
    : prefixId = json['prefix_id'] as String,
      dir = json['dir'] as String,
      initialized = json['initialized'] as bool,
      sizeBytes = json['size_bytes'] as int,
      lastModified = DateTime.fromMillisecondsSinceEpoch(
        json['last_modified_ms'] as int,
        isUtc: true,
      ),
      saveDirs = List<String>.from(json['save_dirs'] as List);

  final String prefixId, dir;
  final bool initialized;
  final int sizeBytes;
  final DateTime lastModified;
  final List<String> saveDirs;
}

class UmeshuSessionResult {
  UmeshuSessionResult.fromJson(Map<String, Object?> json)
    : sessionId = json['session_id'] as String,
      title = json['title'] as String,
      summary = json['summary'] as String,
      exitCode = json['exit_code'] as int?,
      abnormal = json['abnormal'] as bool,
      diagnostics = json['diagnostics'] as Map<String, Object?>?,
      logDir = json['log_dir'] as String?;

  final String sessionId, title, summary;
  final int? exitCode;
  final bool abnormal;
  final String? logDir;
  final Map<String, Object?>? diagnostics;
}

sealed class UmeshuSessionEvent {
  UmeshuSessionEvent(this.sessionId);
  final String sessionId;

  /// Returns null for event types introduced by newer hosts.
  static UmeshuSessionEvent? fromJson(Map<String, Object?> json) =>
      switch (json['type']) {
        'lifecycle' => UmeshuLifecycleEvent.fromJson(json),
        'frame' => UmeshuFrameEvent.fromJson(json),
        'exit' => UmeshuExitEvent.fromJson(json),
        _ => null,
      };
}

enum UmeshuSessionState { idle, preparing, running, exited, failed }

class UmeshuLifecycleEvent extends UmeshuSessionEvent {
  UmeshuLifecycleEvent.fromJson(Map<String, Object?> json)
    : state = UmeshuSessionState.values.byName(json['state'] as String),
      message = json['message'] as String?,
      winePid = json['wine_pid'] as int?,
      diagnostics = json['diagnostics'] as Map<String, Object?>?,
      super(json['session_id'] as String);

  final UmeshuSessionState state;
  final String? message;
  final int? winePid;
  final Map<String, Object?>? diagnostics;
}

class UmeshuFrameEvent extends UmeshuSessionEvent {
  UmeshuFrameEvent.fromJson(Map<String, Object?> json)
    : frame = json['frame'] as int,
      width = json['width'] as int,
      height = json['height'] as int,
      contentWidth = json['content_width'] as int,
      contentHeight = json['content_height'] as int,
      scaling = json['scaling'] as String,
      super(json['session_id'] as String);

  final int frame, width, height, contentWidth, contentHeight;
  final String scaling;
}

class UmeshuExitEvent extends UmeshuSessionEvent {
  UmeshuExitEvent.fromJson(Map<String, Object?> json)
    : result = UmeshuSessionResult.fromJson(
        json['result'] as Map<String, Object?>,
      ),
      super(json['session_id'] as String);

  final UmeshuSessionResult result;
}

class UmeshuException implements Exception {
  const UmeshuException(this.code, this.message);
  final String code, message;

  @override
  String toString() => 'UmeshuException($code): $message';
}
