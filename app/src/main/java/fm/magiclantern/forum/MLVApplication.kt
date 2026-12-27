package fm.magiclantern.forum

import android.app.Application
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import dagger.hilt.android.HiltAndroidApp
import fm.magiclantern.forum.features.export.ExportPreferences

/**
 * Application class for Hilt dependency injection.
 */
@HiltAndroidApp
class MLVApplication : Application() {
    var showExportInterrupted by mutableStateOf(false)
        private set

    override fun onCreate() {
        super.onCreate()
        // Read once per process, before any export or download can start in it.
        showExportInterrupted = ExportPreferences(this).isExportInProgress()
        FocusPixelManager.deleteStaleDownloads(filesDir)
    }

    fun dismissExportInterrupted() {
        ExportPreferences(this).setExportInProgress(false)
        showExportInterrupted = false
    }
}
