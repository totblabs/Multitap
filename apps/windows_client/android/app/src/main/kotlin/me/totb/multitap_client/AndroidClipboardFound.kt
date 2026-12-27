package me.totb.multitap_client

/**
 * What AndroidClipboard answers for the clip it found on the phone, as the
 * Windows adapter answers for the PC's. No Android types: the JVM tests run it.
 *
 * A clip that stays here is said ([Stays]), never passed off as "nothing to
 * share": a paste in the desktop would then put in what was copied before it.
 */
sealed class ClipboardFound {
    /** An empty clipboard, or the clip this app placed: a paste in the desktop is its own. */
    data object NothingToShare : ClipboardFound()
    data class Text(val text: String) : ClipboardFound()
    data class Stays(val code: String, val detail: String? = null) : ClipboardFound()

    companion object {
        /**
         * [automatic]: nobody asked for this copy yet. [text] is null for a clip
         * that is not text (a picture, a file), and [items] counts what the clip holds.
         */
        fun of(automatic: Boolean, own: Boolean, sensitive: Boolean, items: Int, text: String?): ClipboardFound = when {
            automatic && own -> NothingToShare
            automatic && sensitive -> Stays("clipboard_policy_denied", "protected")
            items == 0 -> if (automatic) NothingToShare else Stays("clipboard_empty")
            items > 1 || text == null -> Stays("unsupported_clipboard_format")
            else -> Text(text)
        }
    }
}
