package fm.magiclantern.forum.di

import javax.inject.Inject
import javax.inject.Singleton

/**
 * Provides system hardware information for ViewModels.
 */
@Singleton
class SystemInfoProvider @Inject constructor() {
    val cpuCores: Int = Runtime.getRuntime().availableProcessors().coerceAtLeast(DEFAULT_CPU_CORES)

    private companion object {
        const val DEFAULT_CPU_CORES = 4
    }
}
