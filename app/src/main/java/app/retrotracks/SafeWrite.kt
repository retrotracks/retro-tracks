package app.retrotracks

import java.io.BufferedOutputStream
import java.io.File
import java.io.FileOutputStream
import java.io.OutputStream

/**
 * Writing a file so a crash, a forced close or the phone switching off never leaves it half written: the new content
 * goes to a hidden temporary file beside it, is forced onto storage, then renamed over the old one in one step. Until
 * the rename the old file is untouched; after it, the new one is complete. The temporary file is noted in the job log
 * ([Jobs.temp]) so one a crash left behind is deleted at the next start.
 */
object SafeWrite {
    fun tempFor(target: File) = File(target.parentFile, "." + target.name + ".rstmp")

    /** Writes [target] with [block] (which must not close the stream). */
    fun write(target: File, block: (OutputStream) -> Unit) {
        target.parentFile?.mkdirs()
        val tmp = tempFor(target)
        Jobs.temp(tmp)
        var keep = false
        try {
            FileOutputStream(tmp).use { fos ->
                val out = BufferedOutputStream(fos, 1 shl 16)
                block(out)
                out.flush()
                runCatching { fos.fd.sync() }  // onto storage before the rename
            }
            if (!tmp.renameTo(target)) {
                // A storage that won't rename over a file: the old one goes first (the new one is complete by now).
                val gone = target.delete()
                // (Nor then: the new one stays, under its hidden name, rather than none at all.)
                if (!tmp.renameTo(target)) { keep = gone; throw java.io.IOException(tr("Could not write {1}", target.name)) }
            }
        } finally {
            if (!keep && tmp.exists()) tmp.delete()
            Jobs.tempDone(tmp)
        }
    }

    /** Copies [from] to [to] the same way (the copy keeps [from]'s time). */
    fun copy(from: File, to: File) {
        write(to) { out -> from.inputStream().use { it.copyTo(out) } }
        to.setLastModified(from.lastModified())
    }
}

fun File.writeTextSafe(text: String) = SafeWrite.write(this) { it.write(text.toByteArray()) }
fun File.writeBytesSafe(bytes: ByteArray) = SafeWrite.write(this) { it.write(bytes) }
