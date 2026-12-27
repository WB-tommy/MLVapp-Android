package fm.magiclantern.forum.features.export

import android.content.Context
import android.net.Uri
import dagger.hilt.android.qualifiers.ApplicationContext
import javax.inject.Inject
import javax.inject.Singleton

private const val EXPORT_PREFS = "export_prefs"
private const val KEY_OUTPUT_URI = "output_uri"
private const val KEY_EXPORT_IN_PROGRESS = "export_in_progress"

@Singleton
class ExportPreferences @Inject constructor(
    @ApplicationContext context: Context
) {
    private val prefs = context.getSharedPreferences(EXPORT_PREFS, Context.MODE_PRIVATE)

    fun getLastOutputDirectory(): Uri? =
        prefs.getString(KEY_OUTPUT_URI, null)?.let(Uri::parse)

    fun setLastOutputDirectory(uri: Uri) {
        prefs.edit().putString(KEY_OUTPUT_URI, uri.toString()).apply()
    }

    /** Still true at process start means the last export never reached a result. */
    fun isExportInProgress(): Boolean = prefs.getBoolean(KEY_EXPORT_IN_PROGRESS, false)

    fun setExportInProgress(inProgress: Boolean) {
        prefs.edit().putBoolean(KEY_EXPORT_IN_PROGRESS, inProgress).apply()
    }

    fun clearOutputDirectory() {
        prefs.edit().remove(KEY_OUTPUT_URI).apply()
    }
}
