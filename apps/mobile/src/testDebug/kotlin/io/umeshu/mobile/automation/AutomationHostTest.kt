package io.umeshu.mobile.automation

import java.io.File
import java.nio.file.Files
import java.nio.file.LinkOption

/**
 * Standalone JVM test suite for the debug-only Android automation host.
 * Matches `:umeshu`'s `HeldKeyTrackerTest` pattern so tests compile under `:mobile:compileDebugUnitTestKotlin`
 * and run directly on the JVM without requiring external test dependencies.
 */
object AutomationHostTest {
    private fun <T> withTempDir(name: String, block: (File) -> T): T {
        val dir = Files.createTempDirectory("umeshu-mobile-auto-$name-").toFile()
        return try {
            block(dir)
        } finally {
            dir.deleteRecursively()
        }
    }

    private fun assertThrows(label: String, block: () -> Unit) {
        val thrown = try {
            block()
            false
        } catch (_: Exception) {
            true
        }
        check(thrown) { "Expected exception for: $label" }
    }

    private fun testJsonRoundTripAndStrictParsing() {
        val sample = jsonObject {
            put("id", 42)
            put("cmd", "text")
            put("text", "Hello \"Umeshu\"\n日本語\t\\/")
            put("ok", true)
            put("ratio", 1.5)
            put("none", null as String?)
            put("items", jsonArray(JsonNumber.of(1), JsonBool(false), JsonString("x")))
        }
        val encoded = sample.toJsonString()
        check('\n' !in encoded) { "NDJSON serialization must be single-line: $encoded" }
        val parsed = AutomationJson.parseObject(encoded)
        check(parsed.optInt("id") == 42)
        check(parsed.optString("text") == "Hello \"Umeshu\"\n日本語\t\\/")
        check(parsed.optBoolean("ok") == true)
        check(parsed.optDouble("ratio") == 1.5)
        check(parsed["none"] === JsonNull)
        check(parsed.optArray("items")?.size == 3)

        // Unicode escapes including surrogate pair (U+1F3AE video game emoji)
        val uni = AutomationJson.parseObject("""{"s":"\u65e5\u672c\ud83c\udfae"}""")
        check(uni.optString("s") == "日本\uD83C\uDFAE")

        assertThrows("trailing garbage") { AutomationJson.parse("""{"a":1} trailing""") }
        assertThrows("unterminated string") { AutomationJson.parse("""{"a":"abc""") }
        assertThrows("invalid escape") { AutomationJson.parse("""{"a":"\q"}""") }
        assertThrows("leading zero") { AutomationJson.parse("""{"a":01}""") }
        assertThrows("non-object") { AutomationJson.parseObject("""[1,2,3]""") }
    }

    private fun testRunIdAndPathIsolation() = withTempDir("paths") { root ->
        val dataDir = File(root, "app-data").apply { mkdirs() }
        val filesDir = File(dataDir, "files").apply { mkdirs() }

        // Valid run_ids
        check(AutomationPaths.isValidRunId("a"))
        check(AutomationPaths.isValidRunId("run_01-AZ_99"))
        check(AutomationPaths.isValidRunId("a".repeat(48)))

        // Invalid run_ids
        val invalidIds = listOf(
            null,
            "",
            "a".repeat(49),
            "..",
            ".hidden",
            "a/b",
            "a\\b",
            "run id",
            "run:1",
            "测试",
            "run\u0000id",
        )
        for (bad in invalidIds) {
            check(!AutomationPaths.isValidRunId(bad)) { "Expected invalid run_id: $bad" }
            assertThrows("resolveLayout($bad)") {
                AutomationPaths.resolveLayout(dataDir, filesDir, bad)
            }
        }

        val layout = AutomationPaths.resolveLayout(dataDir, filesDir, "smoke_run-01")
        Files.createDirectories(layout.gameDir.toPath())
        Files.createDirectories(layout.logRoot.toPath())
        val sessionLog = File(layout.logRoot, "session-12345").apply { mkdirs() }

        val relLog = AutomationPaths.toSafeDataDirRelative(layout.dataDir, sessionLog)
        check(relLog == "files/automation/smoke_run-01/logs/session-12345") { "Unexpected relLog: $relLog" }
        check(!relLog.startsWith("/") && ".." !in relLog)

        // Reject escaping dataDir
        val outside = File(root, "outside").apply { mkdirs() }
        assertThrows("outside dataDir") {
            AutomationPaths.toSafeDataDirRelative(layout.dataDir, outside)
        }

        // Reject symlink escape inside gameDir and automation root
        val secretFile = File(root, "secret.txt").apply { writeText("private") }
        val symlinkInGame = File(layout.gameDir, "evil.exe")
        Files.createSymbolicLink(symlinkInGame.toPath(), secretFile.toPath())
        assertThrows("symlink inside gameDir") {
            AutomationPaths.resolveInsideDir(layout.gameDir, "evil.exe")
        }
        assertThrows("parent traversal") {
            AutomationPaths.resolveInsideDir(layout.gameDir, "../config.json")
        }
        assertThrows("absolute path") {
            AutomationPaths.resolveInsideDir(layout.gameDir, "/etc/passwd")
        }
        assertThrows("backslash traversal") {
            AutomationPaths.resolveInsideDir(layout.gameDir, "..\\evil.exe")
        }
        assertThrows("drive letter") {
            AutomationPaths.resolveInsideDir(layout.gameDir, "C:game.exe")
        }

        // Reject symlink for automation/<run_id>
        val symlinkRun = File(filesDir, "automation/link_run")
        Files.createSymbolicLink(symlinkRun.toPath(), outside.toPath())
        assertThrows("symlink runDir") {
            AutomationPaths.resolveLayout(dataDir, filesDir, "link_run")
        }

        // Path sanitization removes private host directories
        val rawErr = "Failed to open ${dataDir.canonicalPath}/files/automation/smoke_run-01/secret"
        val sanitized = AutomationPaths.sanitizePrivatePaths(rawErr, listOf("<app-data>" to dataDir))
        check(!sanitized.contains(dataDir.canonicalPath)) { "Private path leaked: $sanitized" }
        check(sanitized.contains("<app-data>/files/automation/smoke_run-01/secret"))
    }

    private fun testConfigValidationAndIsolation() = withTempDir("config") { root ->
        val dataDir = File(root, "data").apply { mkdirs() }
        val filesDir = File(dataDir, "files").apply { mkdirs() }
        val layout = AutomationPaths.resolveLayout(dataDir, filesDir, "cfg-test")
        Files.createDirectories(File(layout.gameDir, "bin").toPath())
        File(layout.gameDir, "game.exe").writeBytes(byteArrayOf(0x4D, 0x5A))
        File(layout.gameDir, "bin/sub.exe").writeBytes(byteArrayOf(0x4D, 0x5A))
        File(layout.gameDir, "disc1.iso").writeBytes(byteArrayOf(0x01))
        File(layout.runDir, "script.ndjson").writeText("""{"at_ms":10,"cmd":"key","code":13}""" + "\n")

        // Valid minimal contract config
        layout.configFile.writeText("""{"exe":"game.exe","args":["--windowed"],"settings":{"scaling":"integer"}}""")
        val parsed = AutomationConfigParser.load(layout)
        check(parsed.exe == "game.exe")
        check(parsed.args == listOf("--windowed"))
        check(parsed.prefixId == AutomationConfigParser.DEFAULT_PREFIX_ID)
        check(parsed.settingsJson.optString("executable") == "game.exe")
        check(parsed.settingsJson.optString("prefix_id") == AutomationConfigParser.DEFAULT_PREFIX_ID)
        check(parsed.settingsJson.optString("scaling") == "integer")
        check(parsed.settingsJson.optArray("extra_args")?.size == 1)
        check(!parsed.recordInputs && !parsed.unattended)
        check(AutomationConfigParser.parse("""{"exe":"game.exe","unattended":true}""", layout).unattended)
        val manual = AutomationConfigParser.parse("""{"exe":"game.exe","record_inputs":true,"unattended":true}""", layout)
        check(manual.recordInputs && !manual.unattended)

        // Nested exe + extra_args merge + replay_inputs
        val nestedJson = """
            {
              "exe": "bin/sub.exe",
              "args": ["--b"],
              "replay_inputs": "script.ndjson",
              "settings": {
                "working_dir": "bin",
                "prefix_id": "custom_p1",
                "extra_args": ["--a"],
                "disc_images": ["disc1.iso"],
                "env_overrides": {"UMESHU_TEST": "1"}
              }
            }
        """.trimIndent()
        val nested = AutomationConfigParser.parse(nestedJson, layout)
        check(nested.exe == "bin/sub.exe")
        check(nested.args == listOf("--a", "--b"))
        check(nested.prefixId == "custom_p1")
        check(nested.replayInputsFile?.name == "script.ndjson")
        check(nested.settingsJson.optString("working_dir") == "bin")

        // Auto-disable recording when replay_inputs targets inputs.ndjson to avoid feedback loop
        layout.inputsFile.writeText("""{"at_ms":0,"cmd":"key","code":13}""" + "\n")
        val selfReplay = AutomationConfigParser.parse("""{"exe":"game.exe","replay_inputs":"inputs.ndjson"}""", layout)
        check(!selfReplay.recordInputs) { "Expected recordInputs=false when replaying inputs.ndjson" }
        val explicitDisable = AutomationConfigParser.parse("""{"exe":"game.exe","record_inputs":false}""", layout)
        check(!explicitDisable.recordInputs)

        // Reject unsafe configs
        assertThrows("exe traversal") {
            AutomationConfigParser.parse("""{"exe":"../outside.exe","args":[],"settings":{}}""", layout)
        }
        assertThrows("missing exe") {
            AutomationConfigParser.parse("""{"exe":"missing.exe","args":[],"settings":{}}""", layout)
        }
        assertThrows("working_dir traversal") {
            AutomationConfigParser.parse("""{"exe":"game.exe","settings":{"working_dir":"../.."}}""", layout)
        }
        assertThrows("absolute disc image") {
            AutomationConfigParser.parse("""{"exe":"game.exe","settings":{"disc_images":["/sdcard/foo.iso"]}}""", layout)
        }
        assertThrows("forbidden WINEPREFIX env") {
            AutomationConfigParser.parse("""{"exe":"game.exe","settings":{"env_overrides":{"WINEPREFIX":"/tmp/x"}}}""", layout)
        }
        assertThrows("forbidden LD_PRELOAD env") {
            AutomationConfigParser.parse("""{"exe":"game.exe","settings":{"env_overrides":{"LD_PRELOAD":"/tmp/x.so"}}}""", layout)
        }
        assertThrows("bad prefix_id") {
            AutomationConfigParser.parse("""{"exe":"game.exe","settings":{"prefix_id":"../escape"}}""", layout)
        }
        assertThrows("bad replay_inputs path") {
            AutomationConfigParser.parse("""{"exe":"game.exe","replay_inputs":"../secret.ndjson"}""", layout)
        }
    }

    private fun testCoordinateMapperParityWithHostGeometry() {
        // 1. FIT pillarbox (matches crates/umeshu-host/src/geometry.rs pillarbox_on_wide_screen)
        val fit = ViewportLayout.layout(800, 600, 2400, 1080, AutomationScalingMode.FIT)!!
        check(fit.dst == ViewportRect(480, 0, 1440, 1080)) { "FIT dst mismatch: ${fit.dst}" }
        check(fit.viewToContent(480f + 720f, 540f) == (400 to 300))
        check(fit.viewToContent(10f, 2000f) == (0 to 599))
        check(fit.viewToContent(2399f, 0f) == (799 to 0))
        val fitCrop = fit.captureCropInView()
        check(fitCrop == CaptureCrop(ViewportRect(480, 0, 1440, 1080), 800, 600))

        // 2. INTEGER 2x (matches integer_scaling_centers_largest_multiple_and_maps_touch)
        val integer = ViewportLayout.layout(640, 480, 2400, 1080, AutomationScalingMode.INTEGER)!!
        check(integer.dst == ViewportRect(560, 60, 1280, 960))
        check(integer.viewToContent(560f + 200f, 60f + 100f) == (100 to 50))
        check(integer.captureCropInView() == CaptureCrop(ViewportRect(560, 60, 1280, 960), 640, 480))

        // 3. STRETCH (matches stretch_fills_view_and_maps_asymmetric_coordinates)
        val stretch = ViewportLayout.layout(800, 600, 2400, 1080, AutomationScalingMode.STRETCH)!!
        check(stretch.dst == ViewportRect(0, 0, 2400, 1080))
        check(stretch.viewToContent(600f, 180f) == (200 to 100))
        check(stretch.captureCropInView() == CaptureCrop(ViewportRect(0, 0, 2400, 1080), 800, 600))

        // 4. FILL 4:3 -> 20:9 (matches fill_crops_4_3_to_20_9)
        val fill = ViewportLayout.layout(800, 600, 2400, 1080, AutomationScalingMode.FILL)!!
        check(fill.dst == ViewportRect(0, -360, 2400, 1800))
        check(fill.viewToContent(1200f, 540f) == (400 to 300))
        check(fill.viewToContent(0f, 0f) == (0 to 120))
        check(fill.viewToContent(2399f, 1079f) == (799 to 479))
        // Cropped pixels above y=120 return null on contentToView
        check(fill.contentToView(400, 50) == null)
        // Visible pixels round-trip accurately
        val fillPt = fill.contentToView(400, 300)!!
        check(fill.viewToContent(fillPt.first, fillPt.second) == (400 to 300))
        check(fill.captureCropInView() == CaptureCrop(ViewportRect(0, 0, 2400, 1080), 2400, 1080))

        // Exhaustive grid round-trip for FIT / INTEGER / STRETCH (including downscale & portrait)
        val cases = listOf(
            Triple(800 to 600, 2400 to 1080, AutomationScalingMode.FIT),
            Triple(1280 to 720, 1080 to 2400, AutomationScalingMode.FIT),
            Triple(640 to 480, 2400 to 1080, AutomationScalingMode.INTEGER),
            Triple(1920 to 1080, 1280 to 720, AutomationScalingMode.INTEGER),
            Triple(800 to 600, 2400 to 1080, AutomationScalingMode.STRETCH),
        )
        for ((content, view, mode) in cases) {
            val vp = ViewportLayout.layout(content.first, content.second, view.first, view.second, mode)!!
            val sampleXs = listOf(0, 1, 40, content.first / 2, content.first - 2, content.first - 1)
            val sampleYs = listOf(0, 1, 80, content.second / 2, content.second - 2, content.second - 1)
            for (cx in sampleXs) {
                for (cy in sampleYs) {
                    val mapped = vp.contentToView(cx, cy)
                    check(mapped != null) { "Expected visible point ($cx,$cy) for $mode" }
                    val back = vp.viewToContent(mapped.first, mapped.second)
                    check(back == (cx to cy)) {
                        "Round-trip mismatch for $mode ($cx,$cy) -> $mapped -> $back"
                    }
                }
            }
            check(vp.contentToView(-1, 0) == null)
            check(vp.contentToView(content.first, 0) == null)
            check(vp.contentToView(0, content.second) == null)
        }
    }

    private class FakeSessionTarget(
        private val layout: AutomationLayout,
        var metrics: AutomationMetrics = AutomationMetrics(
            state = "running",
            frame = 12L,
            generation = 3,
            contentWidth = 800,
            contentHeight = 600,
            viewWidth = 2400,
            viewHeight = 1080,
            surfaceReady = true,
            peerCount = 1,
            rendererPid = 4321,
            winePid = 4320,
            deduplicatedFrames = 4L,
            incrementalFrames = 6L,
            fullFrames = 2L,
            lastDirtyTiles = 5,
            lastTotalTiles = 7500,
            presenterActive = true,
            backend = "vulkan",
            scaling = "fit",
            upscaler = "off",
        ),
    ) : AutomationSessionTarget {
        val log = mutableListOf<String>()
        var locked = false
        var sawRequestFileDuringExecution = false
        var stopped = false

        private fun checkRequestDeletedFirst() {
            if (Files.exists(layout.requestFile.toPath(), LinkOption.NOFOLLOW_LINKS)) {
                sawRequestFileDuringExecution = true
            }
        }

        private fun checkBounds(x: Int, y: Int) {
            require(x in 0 until metrics.contentWidth && y in 0 until metrics.contentHeight) {
                "Coordinates ($x,$y) out of bounds"
            }
        }

        override fun currentMetrics(): AutomationMetrics {
            checkRequestDeletedFirst()
            return metrics
        }

        override fun move(x: Int, y: Int): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            checkBounds(x, y)
            log.add("move:$x,$y")
        }

        override fun mouseDown(x: Int, y: Int, button: MouseButton): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            checkBounds(x, y)
            log.add("mouse_down:$x,$y:${button.wire}")
        }

        override fun mouseUp(x: Int, y: Int, button: MouseButton): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            checkBounds(x, y)
            log.add("mouse_up:$x,$y:${button.wire}")
        }

        override fun click(x: Int, y: Int, button: MouseButton, holdMs: Long): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            checkBounds(x, y)
            log.add("click:$x,$y:${button.wire}:$holdMs")
        }

        override fun keyDown(vkCode: Int): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            log.add("key_down:$vkCode")
        }

        override fun keyUp(vkCode: Int): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            log.add("key_up:$vkCode")
        }

        override fun key(vkCode: Int, holdMs: Long): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            log.add("key:$vkCode:$holdMs")
        }

        override fun text(value: String): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            log.add("text:$value")
        }

        override fun capture(targetFile: File): Result<CaptureOutcome> = runCatching {
            checkRequestDeletedFirst()
            if (locked) throw AutomationBlocked("device_locked")
            // Write valid minimal PNG signature header atomically.
            AutomationPaths.writeBytesAtomically(
                targetFile,
                byteArrayOf(0x89.toByte(), 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A),
            )
            log.add("capture:${targetFile.name}")
            CaptureOutcome(
                frame = metrics.frame,
                width = metrics.contentWidth,
                height = metrics.contentHeight,
                generation = metrics.generation,
            )
        }

        override fun stop(): Result<Unit> = runCatching {
            checkRequestDeletedFirst()
            stopped = true
            log.add("stop")
        }
    }

    private fun testControllerRequestResponseContract() = withTempDir("controller") { root ->
        val dataDir = File(root, "data").apply { mkdirs() }
        val filesDir = File(dataDir, "files").apply { mkdirs() }
        val layout = AutomationPaths.resolveLayout(dataDir, filesDir, "ctrl_01")
        Files.createDirectories(layout.runDir.toPath())

        val target = FakeSessionTarget(layout)
        val sleeps = mutableListOf<Long>()
        val controller = AutomationController(
            layout = layout,
            target = target,
            sleepMs = { ms ->
                sleeps.add(ms)
                true
            },
        )

        val stats = """{"id":97,"cmd":"stats"}"""
        check(controller.executeRawRequest(stats)["audio_samples"] == null)
        target.metrics = target.metrics.copy(audioSamples = 0L)
        check(controller.executeRawRequest(stats).optInt("audio_samples") == 0)
        target.metrics = target.metrics.copy(audioSamples = 24000L, audioUnderruns = 1L)
        val measured = controller.executeRawRequest(stats)
        check(measured.optInt("audio_samples") == 24000 && measured.optInt("audio_underruns") == 1)
        target.locked = true
        val locked = controller.executeRawRequest("""{"id":98,"cmd":"capture"}""")
        check(locked.optBoolean("blocked") == true && locked.optString("code") == "device_locked")
        target.locked = false

        fun sendAndRead(rawJson: String): JsonObject {
            AutomationPaths.writeTextAtomically(layout.requestFile, rawJson)
            check(controller.pollOnce()) { "Expected controller to process request" }
            check(!layout.requestFile.exists()) { "request.json must be removed" }
            check(layout.responseFile.isFile) { "response.json must exist" }
            val resp = AutomationJson.parseObject(layout.responseFile.readText(Charsets.UTF_8))
            check(layout.responseFile.delete())
            return resp
        }

        // Idle poll returns false
        check(!controller.pollOnce())

        // click / move / mouse_down / mouse_up
        val r1 = sendAndRead("""{"id":1,"cmd":"click","x":40,"y":80}""")
        check(r1.optInt("id") == 1 && r1.optBoolean("ok") == true)
        val r2 = sendAndRead("""{"id":2,"cmd":"move","x":120,"y":240}""")
        check(r2.optInt("id") == 2 && r2.optBoolean("ok") == true)
        val r3 = sendAndRead("""{"id":3,"cmd":"mouse_down","x":120,"y":240,"button":"right"}""")
        check(r3.optInt("id") == 3 && r3.optBoolean("ok") == true)
        val r4 = sendAndRead("""{"id":4,"cmd":"mouse_up","x":120,"y":240,"button":2}""")
        check(r4.optInt("id") == 4 && r4.optBoolean("ok") == true)

        // key_down / key_up / key / text
        val r5 = sendAndRead("""{"id":5,"cmd":"key_down","code":13}""")
        check(r5.optInt("id") == 5 && r5.optBoolean("ok") == true)
        val r6 = sendAndRead("""{"id":6,"cmd":"key_up","code":13}""")
        check(r6.optInt("id") == 6 && r6.optBoolean("ok") == true)
        val r7 = sendAndRead("""{"id":7,"cmd":"key","code":32,"hold_ms":25}""")
        check(r7.optInt("id") == 7 && r7.optBoolean("ok") == true)
        val r8 = sendAndRead("""{"id":8,"cmd":"text","text":"abc日本語"}""")
        check(r8.optInt("id") == 8 && r8.optBoolean("ok") == true)

        // capture writes DIR/frame.png and returns frame, width, height, generation numbers
        val r9 = sendAndRead("""{"id":9,"cmd":"capture"}""")
        check(r9.optInt("id") == 9 && r9.optBoolean("ok") == true)
        check(r9.optLong("frame") == 12L)
        check(r9.optInt("width") == 800)
        check(r9.optInt("height") == 600)
        check(r9.optInt("generation") == 3)
        check(layout.frameFile.isFile && layout.frameFile.length() == 8L)

        // stats
        val r10 = sendAndRead("""{"id":10,"cmd":"stats"}""")
        check(r10.optInt("id") == 10 && r10.optBoolean("ok") == true)
        check(r10.optString("state") == "running")
        check(r10.optLong("frame") == 12L && r10.optLong("presented_frames") == 12L)
        check(r10.optInt("content_width") == 800 && r10.optInt("content_height") == 600)
        check(r10.optInt("generation") == 3 && r10.optInt("wine_pid") == 4320)
        check(r10.optBoolean("presenter_active") == true)

        // Bounds & protocol validation errors
        val rErrOob = sendAndRead("""{"id":11,"cmd":"click","x":9999,"y":80}""")
        check(rErrOob.optInt("id") == 11 && rErrOob.optBoolean("ok") == false && !rErrOob.optString("error").isNullOrBlank())
        val rErrNeg = sendAndRead("""{"id":12,"cmd":"move","x":-1,"y":10}""")
        check(rErrNeg.optInt("id") == 12 && rErrNeg.optBoolean("ok") == false)
        val rErrVk = sendAndRead("""{"id":13,"cmd":"key","code":256}""")
        check(rErrVk.optInt("id") == 13 && rErrVk.optBoolean("ok") == false)
        val rErrVk0 = sendAndRead("""{"id":14,"cmd":"key_down","code":0}""")
        check(rErrVk0.optInt("id") == 14 && rErrVk0.optBoolean("ok") == false)
        val rErrCmd = sendAndRead("""{"id":15,"cmd":"explode"}""")
        check(rErrCmd.optInt("id") == 15 && rErrCmd.optBoolean("ok") == false)
        val rErrBadJson = sendAndRead("""{"id":16, broken""")
        check(rErrBadJson.optBoolean("ok") == false && rErrBadJson["id"] === JsonNull)

        // Symlink request.json is rejected and removed without reading outside target
        val outside = File(root, "outside.json").apply { writeText("""{"id":99,"cmd":"stats"}""") }
        Files.createSymbolicLink(layout.requestFile.toPath(), outside.toPath())
        check(controller.pollOnce())
        check(!Files.exists(layout.requestFile.toPath(), LinkOption.NOFOLLOW_LINKS))
        check(outside.isFile) // Original target untouched
        val rSym = AutomationJson.parseObject(layout.responseFile.readText(Charsets.UTF_8))
        check(rSym.optBoolean("ok") == false)
        layout.responseFile.delete()

        // stop
        val rStop = sendAndRead("""{"id":17,"cmd":"stop"}""")
        check(rStop.optInt("id") == 17 && rStop.optBoolean("ok") == true)
        check(target.stopped)

        // Verify request.json was ALWAYS removed BEFORE execution
        check(!target.sawRequestFileDuringExecution) {
            "request.json must be deleted before command execution"
        }

        check(
            target.log == listOf(
                "click:40,80:left:80",
                "move:120,240",
                "mouse_down:120,240:right",
                "mouse_up:120,240:right",
                "key_down:13",
                "key_up:13",
                "key:32:25",
                "text:abc日本語",
                "capture:frame.png",
                "stop",
            ),
        ) { "Unexpected command log: ${target.log}" }
    }

    private fun testEventsAndResultContract() = withTempDir("events") { root ->
        val dataDir = File(root, "data").apply { mkdirs() }
        val filesDir = File(dataDir, "files").apply { mkdirs() }
        val layout = AutomationPaths.resolveLayout(dataDir, filesDir, "evt_run")
        val prefixDir = File(layout.prefixRoot, "prefix").apply { mkdirs() }
        val sessionLog = File(layout.logRoot, "session-9001").apply { mkdirs() }
        File(sessionLog, "stdout.log").writeText("hello\n")
        File(sessionLog, "stderr.log").writeText("")

        val sanitize: (String) -> String = { text ->
            AutomationPaths.sanitizePrivatePaths(text, listOf("<app-data>" to dataDir))
        }
        val sink = AutomationEventSink(layout, "android-evt_run-1", sanitize)

        val prep = sink.emitPreparing(prefixDir, sessionLog)!!
        check(prep.optString("event") == "preparing")
        check(prep.optString("log_dir") == "files/automation/evt_run/logs/session-9001")
        check(prep.optString("prefix_dir") == "files/automation/evt_run/prefixes/prefix")

        val launched = sink.emitLaunched(5678)!!
        check(launched.optString("event") == "launched")
        check(launched.optInt("pid") == 5678)

        val presenterDiag = """{"missing_runtime_dlls":["msvcp140.dll"],"presenter_diagnostic":{"phase":"present","error_kind":"vk_error","vk_result":-4,"errno":0,"message":"lost at ${dataDir.canonicalPath}/x","recovered":false}}"""
        val exited = sink.emitExited(
            exitCode = 1,
            abnormal = true,
            stopped = false,
            summary = "Failed inside ${dataDir.canonicalPath}/files",
            logDir = sessionLog,
            nativeDiagnosticsJson = presenterDiag,
        )!!
        // Duplicate terminal emit is ignored
        check(sink.emitExited(0, false, false, "dup", sessionLog) == null)

        val lines = layout.eventsFile.readLines(Charsets.UTF_8)
        check(lines.size == 3) { "Expected 3 NDJSON event lines, got ${lines.size}" }
        check(AutomationJson.parseObject(lines[0]).optString("event") == "preparing")
        check(AutomationJson.parseObject(lines[1]).optString("event") == "launched")
        val lastEvent = AutomationJson.parseObject(lines[2])
        val resultJson = AutomationJson.parseObject(layout.resultFile.readText(Charsets.UTF_8))
        check(lastEvent == resultJson) { "result.json must equal terminal exited event" }
        check(resultJson.optString("event") == "exited")
        check(resultJson.optInt("exit_code") == 1)
        check(resultJson.optBoolean("abnormal") == true)
        check(!resultJson.toJsonString().contains(dataDir.canonicalPath)) {
            "Private absolute path leaked into result.json: ${resultJson.toJsonString()}"
        }
        val diag = resultJson.optObject("diagnostics")!!
        check(diag.optInt("schema_version") == 1)
        check(diag.optString("coverage") == "partial")
        check(diag.optInt("primary_id") == 1)
        check(diag.optArray("events")?.size == 2)
        check(diag.optArray("missing_runtime_dlls")?.size == 1)

        // Verify passthrough when native `:umeshu` already supplies structured schema_version + events,
        // plus live diagnostic event streaming and replayError propagation
        val layout2 = AutomationPaths.resolveLayout(dataDir, filesDir, "evt_native")
        val sink2 = AutomationEventSink(layout2, "android-evt_native-2", sanitize)
        sink2.emitDiagnostic("""{"id":7,"code":"unhandled_exception","severity":"fatal","message":"crash at ${dataDir.canonicalPath}/bin"}""")
        val nativeStructured = """{"schema_version":1,"coverage":"partial","primary_id":7,"dropped_count":0,"events":[{"id":7,"code":"unhandled_exception","severity":"fatal"}],"guest_failure":true,"producer_seen":true,"private_server_stopped":true,"handed_off":true,"report_saved":true,"future_data":42}"""
        val exited2 = sink2.emitExited(
            exitCode = 139,
            abnormal = true,
            stopped = false,
            summary = "Guest crash",
            logDir = null,
            nativeDiagnosticsJson = nativeStructured,
            replayError = "replay failed at ${dataDir.canonicalPath}/x",
        )!!
        val diag2 = exited2.optObject("diagnostics")!!
        check(diag2.optInt("primary_id") == 7)
        check(diag2.optBoolean("guest_failure") == true)
        check(diag2.optBoolean("producer_seen") == true)
        check(diag2.optInt("future_data") == 42)
        check(exited2.optBoolean("private_server_stopped") == true)
        check(exited2.optBoolean("handed_off") == true)
        check(exited2.optBoolean("report_saved") == true)
        val autoErr = exited2.optString("automation_error")!!
        check(!autoErr.contains(dataDir.canonicalPath) && autoErr.contains("<app-data>/x"))
        val lines2 = layout2.eventsFile.readLines(Charsets.UTF_8)
        check(lines2.size == 2)
        val diagEvt = AutomationJson.parseObject(lines2[0])
        check(diagEvt.optString("event") == "diagnostic")
        check(!diagEvt.toJsonString().contains(dataDir.canonicalPath))
    }

    private fun testManualInputRecordingAndReplayRoundTrip() = withTempDir("record_replay") { root ->
        val dataDir = File(root, "data").apply { mkdirs() }
        val filesDir = File(dataDir, "files").apply { mkdirs() }
        val layout = AutomationPaths.resolveLayout(dataDir, filesDir, "rec_01")
        Files.createDirectories(layout.runDir.toPath())

        val vp = ViewportLayout.layout(800, 600, 2400, 1080, AutomationScalingMode.FIT)!!
        val writer = AutomationInputsFileWriter(layout.inputsFile)
        val recorder = ManualInputRecorder(
            mapViewToContent = { vx, vy -> vp.viewToContent(vx, vy) },
            onRecord = { writer.append(it) },
            touchSlopPx = 16f,
        )
        recorder.resetClock(1_000L)

        // 1. Single-finger tap -> click at mapped content (100, 50)
        val p1 = vp.contentToView(100, 50)!!
        recorder.onTouchDown(RecordedPointer(0, p1.first, p1.second), 1_100L)
        recorder.onTouchUp(RecordedPointer(0, p1.first, p1.second), 1_150L)

        // 2. Single-finger drag -> mouse_down + move + mouse_up
        val dStart = vp.contentToView(200, 200)!!
        val dMid = vp.contentToView(300, 250)!!
        val dEnd = vp.contentToView(350, 300)!!
        recorder.onTouchDown(RecordedPointer(0, dStart.first, dStart.second), 1_300L)
        recorder.onTouchMove(listOf(RecordedPointer(0, dMid.first, dMid.second)), 1_350L)
        recorder.onTouchMove(listOf(RecordedPointer(0, dEnd.first, dEnd.second)), 1_400L)
        recorder.onTouchUp(RecordedPointer(0, dEnd.first, dEnd.second), 1_450L)

        // 3. Two-finger tap -> right click at midpoint
        val rA = vp.contentToView(400, 300)!!
        val rB = vp.contentToView(420, 300)!!
        recorder.onTouchDown(RecordedPointer(0, rA.first, rA.second), 1_600L)
        recorder.onTouchPointerDown(
            RecordedPointer(1, rB.first, rB.second),
            listOf(RecordedPointer(0, rA.first, rA.second), RecordedPointer(1, rB.first, rB.second)),
            1_610L,
        )
        recorder.onTouchPointerUp(
            1,
            listOf(RecordedPointer(0, rA.first, rA.second), RecordedPointer(1, rB.first, rB.second)),
            1_660L,
        )
        recorder.onTouchUp(RecordedPointer(0, rA.first, rA.second), 1_670L)

        // 4. Hardware mouse move coalescing + keyboard + text
        val hPos = vp.contentToView(500, 400)!!
        recorder.onHardwareMouseMove(hPos.first, hPos.second, 1_800L)
        recorder.onHardwareMouseMove(hPos.first, hPos.second, 1_810L) // Coalesced duplicate
        recorder.onKeyDown(0x0D, repeatCount = 0, nowMs = 1_900L)
        recorder.onKeyDown(0x0D, repeatCount = 1, nowMs = 1_950L) // Ignored auto-repeat
        recorder.onKeyUp(0x0D, nowMs = 2_000L)
        recorder.onText("hello", nowMs = 2_100L)

        // Verify NDJSON file parses cleanly and replays faithfully via AutomationReplayer AND controller `replay`
        val loaded = AutomationReplayer.loadNdjson(layout.inputsFile)
        check(loaded.size == 10) { "Expected 10 recorded inputs, got ${loaded.size}: $loaded" }
        check(loaded[0] == TimedInput(150L, AutomationCommand.Click(100, 50, MouseButton.LEFT)))
        check(loaded[1] == TimedInput(350L, AutomationCommand.MouseDown(200, 200, MouseButton.LEFT)))
        check(loaded[2] == TimedInput(350L, AutomationCommand.Move(300, 250)))
        check(loaded[3] == TimedInput(400L, AutomationCommand.Move(350, 300)))
        check(loaded[4] == TimedInput(450L, AutomationCommand.MouseUp(350, 300, MouseButton.LEFT)))
        check(loaded[5] == TimedInput(670L, AutomationCommand.Click(410, 300, MouseButton.RIGHT)))
        check(loaded[6] == TimedInput(800L, AutomationCommand.Move(500, 400)))
        check(loaded[7] == TimedInput(900L, AutomationCommand.KeyDown(0x0D)))
        check(loaded[8] == TimedInput(1_000L, AutomationCommand.KeyUp(0x0D)))
        check(loaded[9] == TimedInput(1_100L, AutomationCommand.Text("hello")))

        val target = FakeSessionTarget(layout)
        val sleeps = mutableListOf<Long>()
        val count = AutomationReplayer.replay(
            inputs = loaded,
            target = target,
            sleepMs = { ms ->
                sleeps.add(ms)
                true
            },
        )
        check(count == 10)
        check(sleeps == listOf(150L, 200L, 50L, 50L, 220L, 130L, 100L, 100L, 100L)) {
            "Unexpected replay sleep intervals: $sleeps"
        }
        check(
            target.log == listOf(
                "click:100,50:left:80",
                "mouse_down:200,200:left",
                "move:300,250",
                "move:350,300",
                "mouse_up:350,300:left",
                "click:410,300:right:80",
                "move:500,400",
                "key_down:13",
                "key_up:13",
                "text:hello",
            ),
        ) { "Unexpected replayed log: ${target.log}" }

        // Controller `replay` command replays from file in DIR
        val target2 = FakeSessionTarget(layout)
        val ctrl = AutomationController(layout, target2, sleepMs = { true })
        AutomationPaths.writeTextAtomically(layout.requestFile, """{"id":21,"cmd":"replay","file":"inputs.ndjson"}""")
        check(ctrl.pollOnce())
        val resp = AutomationJson.parseObject(layout.responseFile.readText(Charsets.UTF_8))
        check(resp.optInt("id") == 21 && resp.optBoolean("ok") == true && resp.optInt("replayed") == 10)

        // Cancellation halts replay early
        val target3 = FakeSessionTarget(layout)
        val partial = AutomationReplayer.replay(
            inputs = loaded,
            target = target3,
            sleepMs = { true },
            isCancelled = { target3.log.size >= 2 },
        )
        check(partial == 2 && target3.log.last() == "mouse_up:200,200:left")
        target3.log.clear()
        assertThrows("replay failure should release keys") {
            AutomationReplayer.replay(
                listOf(loaded[7], TimedInput(950L, AutomationCommand.Stop)), target3, sleepMs = { true },
            )
        }
        check(target3.log == listOf("key_down:13", "key_up:13"))
        // Inline replay & security rejections
        val target4 = FakeSessionTarget(layout)
        val ctrl4 = AutomationController(layout, target4, sleepMs = { true })
        AutomationPaths.writeTextAtomically(
            layout.requestFile,
            """{"id":22,"cmd":"replay","inputs":[{"at_ms":0,"cmd":"key","code":13},{"at_ms":10,"cmd":"text","text":"ok"}]}""",
        )
        check(ctrl4.pollOnce())
        val respInline = AutomationJson.parseObject(layout.responseFile.readText(Charsets.UTF_8))
        check(respInline.optInt("id") == 22 && respInline.optBoolean("ok") == true && respInline.optInt("replayed") == 2)
        check(target4.log == listOf("key:13:40", "text:ok"))
        layout.responseFile.delete()

        AutomationPaths.writeTextAtomically(
            layout.requestFile,
            """{"id":23,"cmd":"replay","file":"../escape.ndjson"}""",
        )
        check(ctrl4.pollOnce())
        val respEscape = AutomationJson.parseObject(layout.responseFile.readText(Charsets.UTF_8))
        check(respEscape.optInt("id") == 23 && respEscape.optBoolean("ok") == false)
        layout.responseFile.delete()

        AutomationPaths.writeTextAtomically(
            layout.requestFile,
            """{"id":24,"cmd":"replay","inputs":[{"at_ms":0,"cmd":"stop"}]}""",
        )
        check(ctrl4.pollOnce())
        val respStopInReplay = AutomationJson.parseObject(layout.responseFile.readText(Charsets.UTF_8))
        check(respStopInReplay.optInt("id") == 24 && respStopInReplay.optBoolean("ok") == false)
        layout.responseFile.delete()
    }

    private fun testKeyMapAndStoppedDiagnostics() = withTempDir("stopped_diag") { root ->
        // Verify Android KeyEvent keycodes -> Windows VK mapping (inlined int constants)
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(62) == 0x20) // KEYCODE_SPACE
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(66) == 0x0D) // KEYCODE_ENTER
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(111) == 0x1B) // KEYCODE_ESCAPE
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(29) == 'A'.code) // KEYCODE_A
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(54) == 'Z'.code) // KEYCODE_Z
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(7) == '0'.code) // KEYCODE_0
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(16) == '9'.code) // KEYCODE_9
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(113) == 0xA2) // KEYCODE_CTRL_LEFT
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(131) == 0x70) // KEYCODE_F1
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(142) == 0x7B) // KEYCODE_F12
        check(AutomationKeyMap.androidKeyCodeToWin32Vk(4) == 0) // KEYCODE_BACK unmapped

        // Verify stopped=true produces abnormal=false and primary_id=null
        val dataDir = File(root, "data").apply { mkdirs() }
        val filesDir = File(dataDir, "files").apply { mkdirs() }
        val layout = AutomationPaths.resolveLayout(dataDir, filesDir, "stop_ok")
        val sink = AutomationEventSink(layout, "android-stop_ok-1")
        val exited = sink.emitExited(
            exitCode = null,
            abnormal = false,
            stopped = true,
            summary = "Stopped by controller",
            logDir = null,
        )!!
        check(exited.optBoolean("abnormal") == false)
        check(exited.optBoolean("stopped") == true)
        check(exited["exit_code"] === JsonNull)
        val diag = exited.optObject("diagnostics")!!
        check(diag["primary_id"] === JsonNull)
        check(diag.optArray("events")?.size == 0)
    }

    @JvmStatic
    fun main(args: Array<String>) {
        testJsonRoundTripAndStrictParsing()
        testRunIdAndPathIsolation()
        testConfigValidationAndIsolation()
        testCoordinateMapperParityWithHostGeometry()
        testControllerRequestResponseContract()
        testEventsAndResultContract()
        testManualInputRecordingAndReplayRoundTrip()
        testKeyMapAndStoppedDiagnostics()
        println("AutomationHostTest: all 8 suites passed")
    }
}
