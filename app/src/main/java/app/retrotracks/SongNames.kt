package app.retrotracks

/** Song names: the real ones come with the app's own list ([Soundtracks.learnNames]). */
object SongNames {
    /** A name that says nothing about the song: "Song 12", "Track 3", "bgm_014", "0x1F", "se12a". */
    fun generic(title: String): Boolean {
        val t = title.trim()
        if (t.isEmpty() || t.none { it.isLetter() }) return true
        if (Regex("""(?i)^(song|track|bgm|music|stream|seq|sequence|sound|sfx|se|voice|unknown|untitled|audio|file|theme)?[\s_#.-]*(0x)?[0-9a-f]*\d[0-9a-f]*[a-z]?$""").matches(t)) return true
        // "Unknown Song 1", "Jingle #02": a list's own way of saying it has no name.
        if (Regex("""(?i)^((unknown|untitled|unnamed)\b\W*(song|track|tune|jingle|music|bgm|theme|sound|sfx)?|jingle\s*#)[\s_#.?-]*\d*\??$""").matches(t)) return true
        // A file's name: no spaces, with figures or underscores in it.
        return ' ' !in t && t.any { it.isDigit() } && (t.contains('_') || t.count { it.isDigit() } >= 2)
    }
}
