package me.totb.multitap_client

import org.junit.Assert.assertEquals
import org.junit.Test

// What the phone answers for the clip it found. lib/data/clipboard_sync.dart
// decides from it what a paste in the desktop does: "nothing" lets the
// desktop's own paste through, a reason holds it back.
class ClipboardFoundTest {
    private fun automatic(own: Boolean = false, sensitive: Boolean = false, items: Int = 1, text: String? = "글") =
        ClipboardFound.of(true, own, sensitive, items, text)
    private fun asked(sensitive: Boolean = false, items: Int = 1, text: String? = "글") =
        ClipboardFound.of(false, false, sensitive, items, text)

    @Test fun textGoesEitherWay() {
        assertEquals(ClipboardFound.Text("글"), automatic())
        assertEquals(ClipboardFound.Text("글"), asked())
        assertEquals(ClipboardFound.Text(""), automatic(text = ""))
    }

    @Test fun aSensitiveClipStaysUntilItIsAskedForAndSaysSo() {
        assertEquals(ClipboardFound.Stays("clipboard_policy_denied", "protected"), automatic(sensitive = true))
        // Its description alone was looked at: nothing was read.
        assertEquals(ClipboardFound.Stays("clipboard_policy_denied", "protected"), automatic(sensitive = true, items = 0, text = null))
        assertEquals(ClipboardFound.Text("글"), asked(sensitive = true))
    }

    @Test fun aPictureAFileOrSeveralItemsAreNoTextAndSaySo() {
        val stays = ClipboardFound.Stays("unsupported_clipboard_format")
        assertEquals(stays, automatic(text = null))
        assertEquals(stays, automatic(items = 3, text = null))
        assertEquals(stays, asked(text = null))
        assertEquals(stays, asked(items = 3, text = null))
    }

    @Test fun nothingCopiedAndTheClipThisAppPlacedAreNothingToShare() {
        assertEquals(ClipboardFound.NothingToShare, automatic(items = 0, text = null))
        assertEquals(ClipboardFound.NothingToShare, automatic(own = true, items = 0, text = null))
        assertEquals(ClipboardFound.NothingToShare, automatic(own = true))
        assertEquals(ClipboardFound.Stays("clipboard_empty"), asked(items = 0, text = null))
    }
}
