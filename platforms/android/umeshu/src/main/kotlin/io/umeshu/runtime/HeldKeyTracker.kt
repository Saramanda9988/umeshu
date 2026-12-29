package io.umeshu.runtime

/** Hardware owners are device ID and key code pairs. A null owner represents fast-forward. */
internal class HeldKeyTracker(
    private val canDispatchInput: () -> Boolean,
    private val sendKeyEvent: (vk: Int, down: Boolean) -> Boolean,
) {
    private data class HeldKey(val vk: Int, val downTime: Long)
    private val heldKeys = mutableMapOf<Pair<Int, Int>?, HeldKey>()

    // Win32 resolves a generic modifier to its left-hand key by default.
    private fun keyIdentity(vk: Int): Int = when (vk) {
        0x10 -> 0xA0
        0x11 -> 0xA2
        0x12 -> 0xA4
        else -> vk
    }

    fun pressKey(owner: Pair<Int, Int>?, vk: Int, downTime: Long): Boolean {
        if (!canDispatchInput() || vk !in 1..255) return false
        val existing = heldKeys[owner]
        if (existing != null && downTime < existing.downTime) return true

        val shared = heldKeys.entries.firstOrNull { (other, held) ->
            other != owner && keyIdentity(held.vk) == keyIdentity(vk)
        }?.value
        val pressedVk = shared?.vk ?: vk
        // A previous shared press may have used a different spelling of this modifier.
        if (existing != null && existing.vk != pressedVk) releaseKey(owner, downTime)
        if (shared == null && !sendKeyEvent(vk, true)) return false
        heldKeys[owner] = HeldKey(pressedVk, downTime)
        return true
    }

    fun repeatKey(owner: Pair<Int, Int>, downTime: Long): Boolean {
        // A repeat after focus loss must never start a fresh press.
        val held = heldKeys[owner] ?: return true
        return downTime < held.downTime || sendKeyEvent(held.vk, true)
    }

    fun releaseKey(owner: Pair<Int, Int>?, downTime: Long = 0L): Boolean {
        val held = heldKeys[owner] ?: return true
        if (downTime < held.downTime) return true
        heldKeys.remove(owner)
        return heldKeys.values.any { it.vk == held.vk } || sendKeyEvent(held.vk, false)
    }

    fun releaseAll() {
        if (heldKeys.isEmpty()) return
        val keys = heldKeys.values.map { it.vk }.distinct()
        heldKeys.clear()
        for (vk in keys) sendKeyEvent(vk, false)
    }
}
