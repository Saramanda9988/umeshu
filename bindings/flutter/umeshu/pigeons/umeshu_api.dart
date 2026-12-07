import 'package:pigeon/pigeon.dart';

@ConfigurePigeon(
  PigeonOptions(
    dartPackageName: 'umeshu',
    dartOut: 'lib/src/messages.g.dart',
    kotlinOut: 'android/src/main/kotlin/io/umeshu/flutter/Messages.g.kt',
    kotlinOptions: KotlinOptions(package: 'io.umeshu.flutter'),
    swiftOut: ['ios/umeshu/Sources/umeshu/Messages.g.swift'],
  ),
)
@HostApi()
abstract class UmeshuHostApi {
  @async
  bool isSupported();
  @async
  String backendInfo();
  @async
  String deviceCaps();
  @async
  String settingsSchema();
  @async
  String detect(String gameDir);
  @async
  String plan(String factsJson, String? settingsJson, String? overridesJson);
  @async
  void validatePlan(String planJson);
  @async
  String installComponentFile(
    String kind,
    String path,
    String? sha256,
    String? version,
  );
  @async
  String installComponentZip(
    String kind,
    String path,
    String? sha256,
    String? version,
  );
  @async
  void removeComponent(String kind);
  @async
  String listPrefixes();
  @async
  void deletePrefix(String prefixId);
  @async
  void resetPrefix(String prefixId);
  @async
  String launch(String requestJson);
  @async
  void updateLiveSettings(String sessionId, String patchJson);
  @async
  void stop(String sessionId);
}

@FlutterApi()
abstract class UmeshuEventsApi {
  void onEvent(String eventJson);
}
