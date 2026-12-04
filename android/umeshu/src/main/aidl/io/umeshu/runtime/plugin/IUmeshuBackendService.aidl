package io.umeshu.runtime.plugin;

import io.umeshu.runtime.plugin.IUmeshuBackendCallback;

interface IUmeshuBackendService {
    int getProtocolVersion();
    String getBackendInfoJson();
    String getDeviceCapsJson();
    String getSettingsSchemaJson();
    String detectGameJson(String gameDirPath);
    String planLaunchJson(String factsJson, String settingsJson, String overridesJson);
    String validatePlanJson(String planJson);
    String listPrefixesJson();
    String deletePrefixJson(String prefixId);
    String resetPrefixJson(String prefixId);
    String installComponentFromFileJson(String componentKind, String sourcePath, String expectedSha256, String version);
    String installComponentFromZipJson(String componentKind, String zipPath, String expectedSha256, String version);
    String removeComponentJson(String componentKind);
    String updateLiveSettingsJson(String sessionId, String patchJson);
    String stopSessionJson(String sessionId);
    String getActiveSessionJson();
    void registerCallback(IUmeshuBackendCallback callback);
    void unregisterCallback(IUmeshuBackendCallback callback);
}
