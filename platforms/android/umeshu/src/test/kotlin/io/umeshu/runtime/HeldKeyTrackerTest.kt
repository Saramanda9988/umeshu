package io.umeshu.runtime

/** Standalone JVM tests. Compile with HeldKeyTracker.kt and run io.umeshu.runtime.HeldKeyTrackerTest. */
internal object HeldKeyTrackerTest {
    private val keyboard = 1 to 113
    private val secondKeyboard = 2 to 113
    private const val CTRL = 0x11
    private const val LEFT_CTRL = 0xA2
    private const val RIGHT_CTRL = 0xA3

    private class Fixture {
        var ready = true
        var sendSucceeds = true
        private val attempts = mutableListOf<Pair<Int, Boolean>>()
        val keys = HeldKeyTracker({ ready }) { vk, down ->
            attempts.add(vk to down)
            sendSucceeds
        }

        fun expect(vararg events: Pair<Int, Boolean>) {
            check(attempts == events.toList()) { "Expected ${events.toList()}, got $attempts" }
        }
    }

    private fun hardwareFirst() = with(Fixture()) {
        check(keys.pressKey(keyboard, LEFT_CTRL, 10))
        check(keys.pressKey(null, CTRL, 0))
        check(keys.pressKey(keyboard, LEFT_CTRL, 20))
        keys.releaseKey(keyboard, 20)
        expect(LEFT_CTRL to true)
        keys.releaseKey(null)
        expect(LEFT_CTRL to true, LEFT_CTRL to false)
    }

    private fun fastForwardFirst() = with(Fixture()) {
        check(keys.pressKey(null, CTRL, 0))
        check(keys.pressKey(keyboard, LEFT_CTRL, 10))
        keys.releaseKey(null)
        keys.repeatKey(keyboard, 10)
        keys.releaseKey(keyboard, 10)
        expect(CTRL to true, CTRL to true, CTRL to false)
    }

    private fun newPressAfterSharedModifier() = with(Fixture()) {
        keys.pressKey(null, CTRL, 0)
        keys.pressKey(keyboard, LEFT_CTRL, 10)
        keys.releaseKey(null)
        keys.pressKey(keyboard, LEFT_CTRL, 20)
        keys.releaseKey(keyboard, 20)
        expect(CTRL to true, CTRL to false, LEFT_CTRL to true, LEFT_CTRL to false)
    }

    private fun freshPressAfterLostRelease() = with(Fixture()) {
        check(keys.pressKey(keyboard, LEFT_CTRL, 10))
        check(keys.pressKey(keyboard, LEFT_CTRL, 20))
        keys.pressKey(keyboard, LEFT_CTRL, 10)
        keys.repeatKey(keyboard, 10)
        keys.releaseKey(keyboard, 10)
        expect(LEFT_CTRL to true, LEFT_CTRL to true)
        keys.releaseKey(keyboard, 20)
        expect(LEFT_CTRL to true, LEFT_CTRL to true, LEFT_CTRL to false)
    }

    private fun unreadySurfaceRejectsEvenSharedKeys() = with(Fixture()) {
        keys.pressKey(keyboard, LEFT_CTRL, 10)
        ready = false
        check(!keys.pressKey(null, CTRL, 0))
        check(!keys.pressKey(secondKeyboard, LEFT_CTRL, 20))
        check(!keys.pressKey(1 to 114, RIGHT_CTRL, 20))
        ready = true
        keys.releaseKey(keyboard, 10)
        expect(LEFT_CTRL to true, LEFT_CTRL to false)
    }

    private fun failedPressLeavesNoOwner() = with(Fixture()) {
        sendSucceeds = false
        check(!keys.pressKey(keyboard, LEFT_CTRL, 10))
        sendSucceeds = true
        keys.repeatKey(keyboard, 10)
        keys.releaseKey(keyboard, 10)
        keys.releaseAll()
        expect(LEFT_CTRL to true)
        check(keys.pressKey(null, CTRL, 0))
        keys.releaseAll()
        expect(LEFT_CTRL to true, CTRL to true, CTRL to false)
    }

    private fun failedRepressPreservesLastSuccessfulPress() = with(Fixture()) {
        keys.pressKey(keyboard, LEFT_CTRL, 10)
        sendSucceeds = false
        check(!keys.pressKey(keyboard, LEFT_CTRL, 20))
        sendSucceeds = true
        keys.releaseKey(keyboard, 10)
        expect(LEFT_CTRL to true, LEFT_CTRL to true, LEFT_CTRL to false)
    }

    private fun releaseAllClearsEachKeyOnce() = with(Fixture()) {
        keys.pressKey(keyboard, LEFT_CTRL, 10)
        keys.pressKey(secondKeyboard, LEFT_CTRL, 11)
        keys.pressKey(null, CTRL, 0)
        keys.pressKey(1 to 114, RIGHT_CTRL, 12)
        keys.releaseAll()
        keys.releaseAll()
        keys.repeatKey(keyboard, 10)
        keys.releaseKey(secondKeyboard, 11)
        keys.releaseKey(null)
        expect(LEFT_CTRL to true, RIGHT_CTRL to true, LEFT_CTRL to false, RIGHT_CTRL to false)
    }

    private fun virtualKeyBounds() = with(Fixture()) {
        for (vk in listOf(-1, 0, 256)) check(!keys.pressKey(null, vk, 0))
        for (vk in listOf(1, 255)) {
            check(keys.pressKey(null, vk, 0))
            check(keys.releaseKey(null))
        }
        expect(1 to true, 1 to false, 255 to true, 255 to false)
    }

    @JvmStatic
    fun main(args: Array<String>) {
        hardwareFirst()
        fastForwardFirst()
        newPressAfterSharedModifier()
        freshPressAfterLostRelease()
        unreadySurfaceRejectsEvenSharedKeys()
        failedPressLeavesNoOwner()
        failedRepressPreservesLastSuccessfulPress()
        releaseAllClearsEachKeyOnce()
        virtualKeyBounds()
        println("HeldKeyTracker tests passed")
    }
}
