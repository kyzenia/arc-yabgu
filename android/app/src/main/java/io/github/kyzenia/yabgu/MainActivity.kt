package io.github.kyzenia.yabgu

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.provider.OpenableColumns
import android.system.Os
import android.text.format.Formatter
import android.view.View
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.webkit.MimeTypeMap
import android.widget.Button
import android.widget.EditText
import android.widget.ImageView
import android.widget.TextView
import androidx.activity.OnBackPressedCallback
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.ActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.updatePadding
import androidx.core.widget.ImageViewCompat
import androidx.core.widget.doAfterTextChanged
import com.google.android.material.color.MaterialColors
import com.google.android.material.progressindicator.LinearProgressIndicator
import com.google.android.material.textfield.TextInputLayout
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.io.IOException
import java.util.concurrent.atomic.AtomicBoolean

class MainActivity : AppCompatActivity() {

    /** A file the user picked (or the one Yabgu just made). */
    private data class Picked(val uri: Uri, val name: String, val size: Long?)

    /** How a run ended. */
    private class Outcome(
        val code: Int,
        val error: Int = 0,
        val failure: Throwable? = null,
        /** The new file went through a copy (a cloud drive, say), so the original is kept. */
        val viaCopy: Boolean = false,
    )

    private enum class Tone { NOTE, GOOD, BAD }

    private lateinit var fileIcon: ImageView
    private lateinit var fileName: TextView
    private lateinit var fileInfo: TextView
    private lateinit var choose: Button
    private lateinit var progress: LinearProgressIndicator
    private lateinit var seed: EditText
    private lateinit var key: EditText
    private lateinit var seedLayout: TextInputLayout
    private lateinit var keyLayout: TextInputLayout
    private lateinit var encrypt: Button
    private lateinit var decrypt: Button
    private lateinit var working: View
    private lateinit var progressText: TextView
    private lateinit var cancel: Button
    private lateinit var status: TextView

    private var file: Picked? = null
    private var pendingDecrypt: Boolean? = null     // waiting for "save as"
    private var busy = false
    private val stop = AtomicBoolean(false)
    @Volatile private var shownStage = -1
    @Volatile private var shownPermille = -1

    private val openFile = registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null && !busy) takeFile(uri)
    }

    private val saveFile = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) {
        onSaveChosen(it)
    }

    // While Yabgu works, Back doesn't close the screen.
    private val backWhileBusy = object : OnBackPressedCallback(false) {
        override fun handleOnBackPressed() = showStatus(getString(R.string.still_working), Tone.NOTE)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        enableEdgeToEdge()
        super.onCreate(savedInstanceState)
        // Keeps the seed and key out of screenshots and the recent apps screen.
        window.setFlags(WindowManager.LayoutParams.FLAG_SECURE, WindowManager.LayoutParams.FLAG_SECURE)
        setContentView(R.layout.activity_main)

        fileIcon = findViewById(R.id.fileIcon)
        fileName = findViewById(R.id.fileName)
        fileInfo = findViewById(R.id.fileInfo)
        choose = findViewById(R.id.choose)
        progress = findViewById(R.id.progress)
        seed = findViewById(R.id.seed)
        key = findViewById(R.id.key)
        seedLayout = findViewById(R.id.seedLayout)
        keyLayout = findViewById(R.id.keyLayout)
        encrypt = findViewById(R.id.encrypt)
        decrypt = findViewById(R.id.decrypt)
        working = findViewById(R.id.working)
        progressText = findViewById(R.id.progressText)
        cancel = findViewById(R.id.cancel)
        status = findViewById(R.id.status)

        // Edge to edge: keep the content clear of the status bar, the
        // navigation bar and the keyboard.
        ViewCompat.setOnApplyWindowInsetsListener(findViewById(R.id.root)) { v, insets ->
            val bars = insets.getInsets(WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.displayCutout())
            val ime = insets.getInsets(WindowInsetsCompat.Type.ime())
            v.updatePadding(bars.left, bars.top, bars.right, maxOf(bars.bottom, ime.bottom))
            WindowInsetsCompat.CONSUMED
        }
        onBackPressedDispatcher.addCallback(this, backWhileBusy)

        choose.setOnClickListener { openFile.launch(arrayOf("*/*")) }
        encrypt.setOnClickListener { start(decrypt = false) }
        decrypt.setOnClickListener { start(decrypt = true) }
        cancel.setOnClickListener {
            stop.set(true)
            cancel.isEnabled = false
            progressText.setText(R.string.cancelling)
        }
        seed.doAfterTextChanged { seedLayout.error = null }
        key.doAfterTextChanged { keyLayout.error = null }
        showFile()
    }

    /* ---------- the file ---------- */

    /** The name and size the file's app (the "provider") reports. */
    private fun describe(uri: Uri): Pair<String?, Long?> = try {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)
            ?.use { c ->
                if (!c.moveToFirst()) return@use null to null
                val n = c.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                val s = c.getColumnIndex(OpenableColumns.SIZE)
                (if (n >= 0 && !c.isNull(n)) c.getString(n) else null) to
                    (if (s >= 0 && !c.isNull(s)) c.getLong(s) else null)
            } ?: (null to null)
    } catch (e: Exception) {
        null to null
    }

    private fun takeFile(uri: Uri) {
        val (name, size) = describe(uri)
        file = Picked(uri, name ?: uri.lastPathSegment ?: "?", size)
        showFile()
        hideStatus()
    }

    private fun isYabgu(name: String) = name.endsWith(SUFFIX) && name.length > SUFFIX.length

    private fun showFile() {
        val f = file
        if (f == null) {
            fileName.setText(R.string.no_file)
            fileInfo.setText(R.string.no_file_info)
            choose.setText(R.string.choose_file)
        } else {
            fileName.text = f.name
            fileInfo.text = f.size?.let { Formatter.formatShortFileSize(this, it) } ?: ""
            choose.setText(R.string.choose_another)
        }
        if (f != null && isYabgu(f.name)) {
            fileIcon.setImageResource(R.drawable.ic_launcher)     // Yabgu's own files get its icon
            ImageViewCompat.setImageTintList(fileIcon, null)
        } else {
            fileIcon.setImageResource(R.drawable.ic_file)
            ImageViewCompat.setImageTintList(
                fileIcon,
                android.content.res.ColorStateList.valueOf(
                    MaterialColors.getColor(fileIcon, com.google.android.material.R.attr.colorOnSurfaceVariant),
                ),
            )
        }
    }

    /* ---------- messages ---------- */

    private fun showStatus(msg: String, tone: Tone) {
        val attr = when (tone) {
            Tone.NOTE -> com.google.android.material.R.attr.colorOnSurfaceVariant
            Tone.GOOD -> androidx.appcompat.R.attr.colorPrimary
            Tone.BAD -> androidx.appcompat.R.attr.colorError
        }
        status.setTextColor(MaterialColors.getColor(status, attr))
        status.text = msg
        status.visibility = View.VISIBLE
    }

    private fun hideStatus() {
        status.visibility = View.GONE
    }

    /* ---------- encrypting and decrypting ---------- */

    /**
     * The typed seed or key as ASCII bytes. Anything that can't be part of
     * one (letters from other scripts, control characters) becomes "?",
     * which Yabgu refuses.
     */
    private fun asciiOf(field: EditText): ByteArray {
        val s = field.text ?: ""
        return ByteArray(s.length) { i ->
            val c = s[i]
            val ok = c.code in 32..126 || c == '\t' || c == '\n' || c == '\r'
            (if (ok) c.code else '?'.code).toByte()
        }
    }

    /** Checks the seed and key; points at a typo. */
    private fun seedAndKeyOk(): Boolean {
        val s = asciiOf(seed)
        val k = asciiOf(key)
        val seedOk = YabguNative.checkSeed(s) == YabguNative.OK
        val keyOk = YabguNative.checkKey(k) == YabguNative.OK
        s.fill(0)
        k.fill(0)
        if (!seedOk) seedLayout.error = getString(R.string.error_seed)
        if (!keyOk) keyLayout.error = getString(R.string.error_key)
        return seedOk && keyOk
    }

    /** Encrypt or Decrypt: checks everything, then asks where to save the new file. */
    private fun start(decrypt: Boolean) {
        if (busy) return
        currentFocus?.let { focused ->
            getSystemService(InputMethodManager::class.java).hideSoftInputFromWindow(focused.windowToken, 0)
        }
        val f = file
        if (f == null) {
            showStatus(getString(R.string.choose_first), Tone.NOTE)
            return
        }
        if (decrypt && !isYabgu(f.name)) {
            showStatus(getString(R.string.error_not_yabgu), Tone.BAD)
            return
        }
        if (!seedAndKeyOk()) {
            hideStatus()
            return
        }
        val outName = if (decrypt) f.name.dropLast(SUFFIX.length) else f.name + SUFFIX
        // An encrypted file is just bytes. A decrypted one gets the type its
        // name says, so the file's app doesn't add an extension of its own.
        val mime = if (decrypt) {
            MimeTypeMap.getSingleton().getMimeTypeFromExtension(outName.substringAfterLast('.', "").lowercase())
                ?: "application/octet-stream"
        } else {
            "application/octet-stream"
        }
        val intent = Intent(Intent.ACTION_CREATE_DOCUMENT)
            .addCategory(Intent.CATEGORY_OPENABLE)
            .setType(mime)
            .putExtra(Intent.EXTRA_TITLE, outName)
        if (Build.VERSION.SDK_INT >= 26) intent.putExtra(DocumentsContract.EXTRA_INITIAL_URI, f.uri)
        pendingDecrypt = decrypt
        try {
            saveFile.launch(intent)
        } catch (e: ActivityNotFoundException) {
            pendingDecrypt = null
            showStatus(getString(R.string.error_internal, e.toString()), Tone.BAD)
        }
    }

    private fun deleteDocument(uri: Uri): Boolean = try {
        DocumentsContract.deleteDocument(contentResolver, uri)
    } catch (e: Exception) {
        false
    }

    private fun onSaveChosen(result: ActivityResult) {
        val outUri = result.data?.data
        val decrypt = pendingDecrypt
        pendingDecrypt = null
        if (result.resultCode != Activity.RESULT_OK || outUri == null) return   // the user backed out
        val input = file
        if (decrypt == null || input == null || busy) {
            // Android closed Yabgu while the picker was open, so what to do is lost.
            deleteDocument(outUri)
            showStatus(getString(R.string.error_lost), Tone.BAD)
            return
        }
        if (!seedAndKeyOk()) {
            deleteDocument(outUri)
            hideStatus()
            return
        }
        val outName = describe(outUri).first ?: (if (decrypt) input.name.dropLast(SUFFIX.length) else input.name + SUFFIX)
        val seedBytes = asciiOf(seed)
        val keyBytes = asciiOf(key)
        setBusy(true)

        Thread {
            val outcome = try {
                run(input.uri, outUri, seedBytes, keyBytes, decrypt)
            } catch (e: Throwable) {
                Outcome(-1, failure = e)
            }
            seedBytes.fill(0)
            keyBytes.fill(0)
            // Done: the new file is on the disk, so the original can go. (Not
            // when the new file went through a copy: then its app may still
            // be uploading it.) Failed: the half-made new file goes.
            var deleted = false
            if (outcome.code == YabguNative.OK) {
                if (!outcome.viaCopy) deleted = deleteDocument(input.uri)
            } else {
                deleteDocument(outUri)
            }
            val outSize = if (outcome.code == YabguNative.OK) describe(outUri).second else null
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                setBusy(false)
                show(outcome, decrypt, input, Picked(outUri, outName, outSize), deleted)
            }
        }.start()
    }

    /** Runs on the worker thread. */
    private fun run(inUri: Uri, outUri: Uri, seed: ByteArray, key: ByteArray, decrypt: Boolean): Outcome {
        val listener = YabguNative.Progress { stage, permille ->
            report(stage, permille, decrypt)
            stop.get()
        }
        val error = IntArray(1)
        val inPfd = try {
            contentResolver.openFileDescriptor(inUri, "r")
        } catch (e: Exception) {
            null
        } ?: return Outcome(YabguNative.NO_INPUT)
        inPfd.use {
            val outPfd = try {
                contentResolver.openFileDescriptor(outUri, "rwt")
            } catch (e: Exception) {
                null      // some file apps can't open a file for reading and writing at once
            }
            if (outPfd != null) {
                val code = outPfd.use { YabguNative.crypt(inPfd.fd, it.fd, seed, key, decrypt, listener, error) }
                if (code != YabguNative.NOT_SEEKABLE) return Outcome(code, error[0])
            }
        }
        return runViaCopies(inUri, outUri, seed, key, decrypt, listener)
    }

    /**
     * For files that live in a cloud drive or another app that only hands
     * out a stream: works on copies in Yabgu's own storage, then copies the
     * new file over. The copies are deleted afterwards.
     */
    private fun runViaCopies(
        inUri: Uri, outUri: Uri, seed: ByteArray, key: ByteArray, decrypt: Boolean,
        listener: YabguNative.Progress,
    ): Outcome {
        val dir = File(noBackupFilesDir, "work").apply { mkdirs() }
        val copyIn = File.createTempFile("in", null, dir)
        val copyOut = File.createTempFile("out", null, dir)
        try {
            try {
                val stream = contentResolver.openInputStream(inUri) ?: return Outcome(YabguNative.NO_INPUT)
                stream.use { s -> FileOutputStream(copyIn).use { s.copyTo(it) } }
            } catch (e: IOException) {
                return Outcome(YabguNative.READ_FAILED, errnoOf(e))
            }
            val error = IntArray(1)
            val code = ParcelFileDescriptor.open(copyIn, ParcelFileDescriptor.MODE_READ_ONLY).use { i ->
                ParcelFileDescriptor.open(copyOut, ParcelFileDescriptor.MODE_READ_WRITE or ParcelFileDescriptor.MODE_TRUNCATE)
                    .use { o -> YabguNative.crypt(i.fd, o.fd, seed, key, decrypt, listener, error) }
            }
            if (code != YabguNative.OK) return Outcome(code, error[0])
            try {
                val pfd = contentResolver.openFileDescriptor(outUri, "wt") ?: return Outcome(YabguNative.WRITE_FAILED)
                pfd.use {
                    FileOutputStream(it.fileDescriptor).use { os ->
                        FileInputStream(copyOut).use { s -> s.copyTo(os) }
                        os.flush()
                        try {
                            it.fileDescriptor.sync()
                        } catch (e: IOException) {
                            // a stream to another app can't be synced; it saves the file itself
                        }
                    }
                }
            } catch (e: IOException) {
                return Outcome(YabguNative.WRITE_FAILED, errnoOf(e))
            }
            return Outcome(YabguNative.OK, viaCopy = true)
        } finally {
            copyIn.delete()
            copyOut.delete()
        }
    }

    private fun errnoOf(e: Throwable): Int {
        var t: Throwable? = e
        while (t != null) {
            if (t is android.system.ErrnoException) return t.errno
            t = t.cause
        }
        return 0
    }

    private fun reasonOf(error: Int): String = if (error != 0) Os.strerror(error) else "I/O error"

    /** Called on the worker thread about once per megabyte. */
    private fun report(stage: Int, permille: Int, decrypt: Boolean) {
        if (stage == shownStage && permille - shownPermille < 5 && permille != 1000) return
        shownStage = stage
        shownPermille = permille
        runOnUiThread {
            if (!busy || stop.get()) return@runOnUiThread
            if (stage == YabguNative.STRETCHING) {
                progress.isIndeterminate = true
                progressText.setText(R.string.stretching)
            } else {
                if (progress.isIndeterminate) progress.isIndeterminate = false
                progress.setProgressCompat(permille, true)
                progressText.text = getString(if (decrypt) R.string.decrypting else R.string.encrypting, permille / 10)
            }
        }
    }

    private fun setBusy(on: Boolean) {
        busy = on
        listOf<View>(choose, encrypt, decrypt, seed, key).forEach { it.isEnabled = !on }
        working.visibility = if (on) View.VISIBLE else View.GONE
        progress.visibility = if (on) View.VISIBLE else View.INVISIBLE
        backWhileBusy.isEnabled = on
        if (on) {
            stop.set(false)
            shownStage = -1
            shownPermille = -1
            cancel.isEnabled = true
            progress.isIndeterminate = true
            progressText.setText(R.string.stretching)
            hideStatus()
            window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        } else {
            window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        }
    }

    private fun show(outcome: Outcome, decrypt: Boolean, input: Picked, output: Picked, deleted: Boolean) {
        when (outcome.code) {
            YabguNative.OK -> {
                file = output         // the new file, ready for the next step
                showFile()
                val msg = when {
                    outcome.viaCopy -> getString(
                        R.string.done_kept_copy,
                        getString(if (decrypt) R.string.verb_decrypted else R.string.verb_encrypted),
                        output.name, input.name,
                    )
                    !deleted -> getString(
                        R.string.done_kept,
                        getString(if (decrypt) R.string.verb_decrypted else R.string.verb_encrypted),
                        output.name, input.name,
                    )
                    decrypt -> getString(R.string.done_decrypt, output.name, input.name)
                    else -> getString(R.string.done_encrypt, output.name)
                }
                showStatus(msg, if (deleted || outcome.viaCopy) Tone.GOOD else Tone.BAD)
            }
            YabguNative.BAD_SEED -> seedLayout.error = getString(R.string.error_seed)
            YabguNative.BAD_KEY -> keyLayout.error = getString(R.string.error_key)
            YabguNative.NO_INPUT, YabguNative.NOT_A_FILE ->
                showStatus(getString(R.string.error_open, input.name), Tone.BAD)
            YabguNative.READ_FAILED ->
                showStatus(getString(R.string.error_read, input.name, reasonOf(outcome.error)), Tone.BAD)
            YabguNative.WRITE_FAILED, YabguNative.NO_OUTPUT, YabguNative.OUTPUT_EXISTS ->
                showStatus(getString(R.string.error_write, reasonOf(outcome.error), input.name), Tone.BAD)
            YabguNative.NO_MEMORY -> showStatus(getString(R.string.error_memory), Tone.BAD)
            YabguNative.KDF_FAILED -> showStatus(getString(R.string.error_kdf), Tone.BAD)
            YabguNative.CANCELLED -> showStatus(getString(R.string.cancelled), Tone.NOTE)
            else -> showStatus(
                getString(R.string.error_internal, outcome.failure?.toString() ?: "code ${outcome.code}"),
                Tone.BAD,
            )
        }
    }

    private companion object {
        const val SUFFIX = ".yabgu"
    }
}
