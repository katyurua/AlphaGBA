package com.alphagba.emu

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Handler
import android.provider.DocumentsContract
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import android.os.Looper
import android.view.Surface
import io.flutter.embedding.android.FlutterActivity
import io.flutter.embedding.engine.FlutterEngine
import io.flutter.plugin.common.EventChannel
import io.flutter.plugin.common.MethodChannel
import io.flutter.view.TextureRegistry
import java.io.File
import java.net.Inet4Address
import java.net.NetworkInterface
import java.nio.ByteBuffer
import java.nio.charset.Charset
import java.nio.charset.CodingErrorAction
import java.util.concurrent.Executors

class MainActivity : FlutterActivity() {
    companion object {
        init {
            // mGBA is linked statically/bundled with libalphagba_native.so;
            // loading a missing standalone library throws UnsatisfiedLinkError.
            System.loadLibrary("alphagba_native")
        }

        private fun tryDecode(bytes: ByteArray, charsetName: String): String? {
            return try {
                val decoder = Charset.forName(charsetName)
                    .newDecoder()
                    .onMalformedInput(CodingErrorAction.REPORT)
                    .onUnmappableCharacter(CodingErrorAction.REPORT)
                decoder.decode(ByteBuffer.wrap(bytes)).toString()
            } catch (_: Exception) {
                null
            }
        }

        /// 将压缩包内原始路径字节准确解码为 UTF-8（自动识别 UTF-8、中文 GB18030/GBK、日文 Shift_JIS/MS932）
        @JvmStatic
        fun decodeArchivePath(bytes: ByteArray): String {
            tryDecode(bytes, "UTF-8")?.let { return it }

            val sjis = tryDecode(bytes, "MS932") ?: tryDecode(bytes, "Shift_JIS")
            val gbk = tryDecode(bytes, "GB18030") ?: tryDecode(bytes, "GBK")

            if (sjis != null && gbk == null) return sjis
            if (gbk != null && sjis == null) return gbk
            if (sjis != null && gbk != null) {
                // 若解码结果包含日文平假名/片假名，优先判定为日文 Shift_JIS
                val hasKana = sjis.any { ch ->
                    val code = ch.code
                    (code in 0x3040..0x309F) || (code in 0x30A0..0x30FF) || (code in 0xFF65..0xFF9F)
                }
                return if (hasKana) sjis else gbk
            }
            return String(bytes, Charsets.ISO_8859_1)
        }
    }

    private var surfaceProducer: TextureRegistry.SurfaceProducer? = null
    private var textureWidth = 240
    private var textureHeight = 160
    private val slotProducers = arrayOfNulls<TextureRegistry.SurfaceProducer>(2)
    private val slotWidths = intArrayOf(240, 240)
    private val slotHeights = intArrayOf(160, 160)
    private var metricsSink: EventChannel.EventSink? = null
    private val mainHandler = Handler(Looper.getMainLooper())
    private var metricsRunnable: Runnable? = null
    private val nativeExecutor = Executors.newSingleThreadExecutor()

    private external fun nativeInit()
    private external fun nativeSetSurface(surface: Surface?, width: Int, height: Int)
    private external fun nativeLoadRom(romPath: String, saveDir: String): IntArray
    private external fun nativeStartLoop()
    private external fun nativePause()
    private external fun nativeResume()
    private external fun nativeReset()
    private external fun nativeUnload()
    private external fun nativeSetSpeed(speed: Double)
    private external fun nativeSetKeys(mask: Int)
    private external fun nativeSetSlotSurface(slot: Int, surface: Surface?, width: Int, height: Int)
    private external fun nativeLoadDualRoms(topRomPath: String, topSaveDir: String, bottomRomPath: String, bottomSaveDir: String): IntArray
    private external fun nativeStartDualLoop()
    private external fun nativeSetActiveSlot(slot: Int)
    private external fun nativeSetSlotKeys(slot: Int, mask: Int)
    private external fun nativeSaveState(slot: Int): Boolean
    private external fun nativeLoadState(slot: Int): Boolean
    private external fun nativeSaveSlotState(coreSlot: Int, stateSlot: Int): Boolean
    private external fun nativeLoadSlotState(coreSlot: Int, stateSlot: Int): Boolean
    private external fun nativeFlushBatterySave(): Boolean
    private external fun nativeSetMuted(muted: Boolean)
    private external fun nativeSetVolume(volume: Double)
    private external fun nativeClearCheats()
    private external fun nativeAddCheat(name: String, code: String)
    private external fun nativeGetMetrics(): DoubleArray
    private external fun nativeSetLogEnabled(enabled: Boolean)
    private external fun nativeSetLogPath(path: String)
    private external fun nativeGetLogs(): String
    private external fun nativeClearLogs()
    private external fun nativeLanHost(port: Int): Boolean
    private external fun nativeLanConnect(hostIp: String, port: Int): Boolean
    private external fun nativeLanStop()
    private external fun nativeLanGetStatus(): IntArray
    private external fun nativeGetLinkDebugInfo(): String
    private external fun nativeDumpDebugSnapshot(): String
    private external fun nativeSetCorePreference(singleCore: String, dualCore: String)
    private external fun nativeSetVbamLinkMode(mode: Int)

    private val reqPickLogDir = 4109
    private val prefsName = "alphagba_prefs"
    private val keyLogTreeUri = "debug_log_tree_uri"
    private val keyLogEnabled = "debug_log_enabled"
    private var pendingLogDirResult: MethodChannel.Result? = null

    private fun extractTreeDisplayName(uri: Uri): String {
        val docId = try {
            DocumentsContract.getTreeDocumentId(uri)
        } catch (_: Exception) {
            uri.lastPathSegment ?: uri.toString()
        }
        return docId.substringAfterLast(':').ifBlank { docId }
    }

    private fun getSavedLogDirInfo(): Map<String, String>? {
        val prefs = getSharedPreferences(prefsName, Context.MODE_PRIVATE)
        val raw = prefs.getString(keyLogTreeUri, null) ?: return null
        val uri = Uri.parse(raw)
        val hasPerm = contentResolver.persistedUriPermissions.any {
            it.uri == uri && it.isWritePermission
        }
        if (!hasPerm) return null
        return mapOf("uri" to raw, "name" to extractTreeDisplayName(uri))
    }

    private fun saveLogContentToTree(treeUri: Uri, content: String): Map<String, String> {
        val parentDocId = DocumentsContract.getTreeDocumentId(treeUri)
        val parentDocUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, parentDocId)
        val stamp = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())
        val fileName = "alphagba_log_${stamp}.txt"
        val docUri = DocumentsContract.createDocument(contentResolver, parentDocUri, "text/plain", fileName)
            ?: throw IllegalStateException("DocumentsContract.createDocument returned null")
        contentResolver.openOutputStream(docUri, "w")?.use { out ->
            out.write(content.toByteArray(Charsets.UTF_8))
            out.flush()
        } ?: throw IllegalStateException("Failed to open output stream for $docUri")
        return mapOf("fileName" to fileName, "uri" to docUri.toString(), "dirName" to extractTreeDisplayName(treeUri))
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == reqPickLogDir) {
            val cb = pendingLogDirResult
            pendingLogDirResult = null
            if (resultCode == Activity.RESULT_OK && data?.data != null) {
                val uri = data.data!!
                val flags = data.flags and (Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
                try {
                    contentResolver.takePersistableUriPermission(
                        uri,
                        if (flags != 0) flags else (Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
                    )
                } catch (_: Exception) {
                }
                getSharedPreferences(prefsName, Context.MODE_PRIVATE)
                    .edit()
                    .putString(keyLogTreeUri, uri.toString())
                    .apply()
                cb?.success(mapOf("uri" to uri.toString(), "name" to extractTreeDisplayName(uri)))
            } else {
                cb?.success(null)
            }
        }
    }
    private external fun nativeGetActiveCoreInfo(): String
    private external fun nativeExtractArchive(archivePath: String, destDir: String): Array<String>
    private external fun nativeApplyCoreOptions(
        interframeBlending: Boolean,
        frameskip: Int,
        skipBios: Boolean,
        idleOptimization: String,
        allowOpposingDirections: Boolean,
        muteDuringFastForward: Boolean,
        audioBufferSize: Int,
        audioSampleRate: Int,
        gbModel: String,
        sgbBorders: Boolean,
        crispPixelFilter: Boolean
    )

    override fun configureFlutterEngine(flutterEngine: FlutterEngine) {
        super.configureFlutterEngine(flutterEngine)
        val logEnabled = getSharedPreferences(prefsName, MODE_PRIVATE).getBoolean(keyLogEnabled, true)
        nativeSetLogEnabled(logEnabled)
        nativeSetLogPath(File(filesDir, "alphagba_native.log").absolutePath)

        MethodChannel(flutterEngine.dartExecutor.binaryMessenger, "com.alphagba.emu/core")
            .setMethodCallHandler { call, result ->
                when (call.method) {
                    "initialize" -> {
                        nativeInit()
                        result.success(null)
                    }
                    "extractArchive" -> {
                        val archivePath = call.argument<String>("archivePath") ?: ""
                        val destDir = call.argument<String>("destDir") ?: ""
                        if (archivePath.isEmpty() || destDir.isEmpty()) {
                            result.success(emptyList<String>())
                        } else {
                            Thread {
                                val extracted = nativeExtractArchive(archivePath, destDir).toList()
                                mainHandler.post { result.success(extracted) }
                            }.start()
                        }
                    }
                    "createTexture" -> {
                        textureWidth = call.argument<Int>("width") ?: 240
                        textureHeight = call.argument<Int>("height") ?: 160
                        surfaceProducer?.release()
                        val producer = flutterEngine.renderer.createSurfaceProducer()
                        producer.setSize(textureWidth, textureHeight)
                        producer.setCallback(object : TextureRegistry.SurfaceProducer.Callback {
                            override fun onSurfaceAvailable() {
                                nativeSetSurface(producer.surface, textureWidth, textureHeight)
                            }

                            override fun onSurfaceCleanup() {
                                nativeSetSurface(null, 0, 0)
                            }
                        })
                        surfaceProducer = producer
                        nativeSetSurface(producer.surface, textureWidth, textureHeight)
                        result.success(producer.id())
                    }
                    "resizeTexture" -> {
                        textureWidth = call.argument<Int>("width") ?: 240
                        textureHeight = call.argument<Int>("height") ?: 160
                        surfaceProducer?.let { producer ->
                            producer.setSize(textureWidth, textureHeight)
                            nativeSetSurface(producer.surface, textureWidth, textureHeight)
                        }
                        result.success(null)
                    }
                    "disposeTexture" -> {
                        nativeSetSurface(null, 0, 0)
                        surfaceProducer?.release()
                        surfaceProducer = null
                        result.success(null)
                    }
                    "createSlotTexture" -> {
                        val slot = (call.argument<Int>("slot") ?: 0).coerceIn(0, 1)
                        val w = call.argument<Int>("width") ?: 240
                        val h = call.argument<Int>("height") ?: 160
                        slotWidths[slot] = w
                        slotHeights[slot] = h
                        slotProducers[slot]?.release()
                        val producer = flutterEngine.renderer.createSurfaceProducer()
                        producer.setSize(w, h)
                        producer.setCallback(object : TextureRegistry.SurfaceProducer.Callback {
                            override fun onSurfaceAvailable() {
                                nativeSetSlotSurface(slot, producer.surface, slotWidths[slot], slotHeights[slot])
                            }

                            override fun onSurfaceCleanup() {
                                nativeSetSlotSurface(slot, null, 0, 0)
                            }
                        })
                        slotProducers[slot] = producer
                        nativeSetSlotSurface(slot, producer.surface, w, h)
                        result.success(producer.id())
                    }
                    "resizeSlotTexture" -> {
                        val slot = (call.argument<Int>("slot") ?: 0).coerceIn(0, 1)
                        val w = call.argument<Int>("width") ?: 240
                        val h = call.argument<Int>("height") ?: 160
                        slotWidths[slot] = w
                        slotHeights[slot] = h
                        slotProducers[slot]?.let { producer ->
                            producer.setSize(w, h)
                            nativeSetSlotSurface(slot, producer.surface, w, h)
                        }
                        result.success(null)
                    }
                    "disposeSlotTexture" -> {
                        val slot = (call.argument<Int>("slot") ?: 0).coerceIn(0, 1)
                        nativeSetSlotSurface(slot, null, 0, 0)
                        slotProducers[slot]?.release()
                        slotProducers[slot] = null
                        result.success(null)
                    }
                    "loadDualRoms" -> {
                        val topRom = call.argument<String>("topRomPath") ?: ""
                        val topSave = call.argument<String>("topSaveDir") ?: ""
                        val botRom = call.argument<String>("bottomRomPath") ?: ""
                        val botSave = call.argument<String>("bottomSaveDir") ?: ""
                        nativeExecutor.execute {
                            val res = nativeLoadDualRoms(topRom, topSave, botRom, botSave)
                            val ok = res.isNotEmpty() && res[0] == 1
                            mainHandler.post {
                                result.success(mapOf(
                                    "ok" to ok,
                                    "topWidth" to (if (res.size >= 5) res[1] else 240),
                                    "topHeight" to (if (res.size >= 5) res[2] else 160),
                                    "bottomWidth" to (if (res.size >= 5) res[3] else 240),
                                    "bottomHeight" to (if (res.size >= 5) res[4] else 160),
                                ))
                            }
                        }
                    }
                    "startDualLoop" -> {
                        nativeStartDualLoop()
                        startMetricsTimer()
                        result.success(null)
                    }
                    "setActiveSlot" -> {
                        val slot = (call.argument<Int>("slot") ?: 0).coerceIn(0, 1)
                        nativeSetActiveSlot(slot)
                        result.success(null)
                    }
                    "setSlotKeys" -> {
                        val slot = (call.argument<Int>("slot") ?: 0).coerceIn(0, 1)
                        val mask = call.argument<Int>("mask") ?: 0
                        nativeSetSlotKeys(slot, mask)
                        result.success(null)
                    }
                    "saveSlotState" -> {
                        val coreSlot = (call.argument<Int>("coreSlot") ?: 0).coerceIn(0, 1)
                        val stateSlot = call.argument<Int>("stateSlot") ?: 1
                        nativeExecutor.execute {
                            val ok = nativeSaveSlotState(coreSlot, stateSlot)
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "loadSlotState" -> {
                        val coreSlot = (call.argument<Int>("coreSlot") ?: 0).coerceIn(0, 1)
                        val stateSlot = call.argument<Int>("stateSlot") ?: 1
                        nativeExecutor.execute {
                            val ok = nativeLoadSlotState(coreSlot, stateSlot)
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "loadRom" -> {
                        val romPath = call.argument<String>("romPath") ?: ""
                        val saveDir = call.argument<String>("saveDir") ?: ""
                        nativeExecutor.execute {
                            val res = nativeLoadRom(romPath, saveDir)
                            val ok = res.isNotEmpty() && res[0] == 1
                            val w = if (res.size >= 3) res[1] else 240
                            val h = if (res.size >= 3) res[2] else 160
                            mainHandler.post {
                                result.success(mapOf("ok" to ok, "width" to w, "height" to h))
                            }
                        }
                    }
                    "startLoop" -> {
                        nativeStartLoop()
                        startMetricsTimer()
                        result.success(null)
                    }
                    "pause" -> {
                        nativePause()
                        result.success(null)
                    }
                    "resume" -> {
                        nativeResume()
                        result.success(null)
                    }
                    "reset" -> {
                        nativeReset()
                        result.success(null)
                    }
                    "unload" -> {
                        stopMetricsTimer()
                        nativePause()
                        nativeExecutor.execute {
                            nativeUnload()
                            mainHandler.post { result.success(null) }
                        }
                    }
                    "setSpeedMultiplier" -> {
                        val speed = call.argument<Double>("speed") ?: 1.0
                        nativeSetSpeed(speed)
                        result.success(null)
                    }
                    "setKeys" -> {
                        val mask = call.argument<Int>("mask") ?: 0
                        nativeSetKeys(mask)
                        result.success(null)
                    }
                    "saveState" -> {
                        val slot = call.argument<Int>("slot") ?: 1
                        nativeExecutor.execute {
                            val ok = nativeSaveState(slot)
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "loadState" -> {
                        val slot = call.argument<Int>("slot") ?: 1
                        nativeExecutor.execute {
                            val ok = nativeLoadState(slot)
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "flushBatterySave" -> {
                        nativeExecutor.execute {
                            val ok = nativeFlushBatterySave()
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "setMuted" -> {
                        val muted = call.argument<Boolean>("muted") ?: false
                        nativeSetMuted(muted)
                        result.success(null)
                    }
                    "setVolume" -> {
                        val vol = call.argument<Double>("volume") ?: 1.0
                        nativeSetVolume(vol)
                        result.success(null)
                    }
                    "clearCheats" -> {
                        nativeClearCheats()
                        result.success(null)
                    }
                    "applyCheats" -> {
                        nativeClearCheats()
                        val list = call.argument<List<Map<String, Any>>>("cheats") ?: emptyList()
                        for (item in list) {
                            val name = item["name"] as? String ?: "Cheat"
                            val code = item["code"] as? String ?: ""
                            if (code.isNotEmpty()) {
                                nativeAddCheat(name, code)
                            }
                        }
                        result.success(null)
                    }
                    "getLogs" -> result.success(nativeGetLogs())
                    "applyCoreOptions" -> {
                        nativeSetCorePreference(
                            call.argument<String>("singleCore") ?: "mgba",
                            call.argument<String>("dualCore") ?: "vbam"
                        )
                        val linkModeStr = call.argument<String>("vbamLinkMode") ?: "broker"
                        nativeSetVbamLinkMode(if (linkModeStr == "cableIpc") 1 else 0)
                        nativeApplyCoreOptions(
                            call.argument<Boolean>("interframeBlending") ?: false,
                            call.argument<Int>("frameskip") ?: 0,
                            call.argument<Boolean>("skipBios") ?: true,
                            call.argument<String>("idleOptimization") ?: "detect",
                            call.argument<Boolean>("allowOpposingDirections") ?: false,
                            call.argument<Boolean>("muteDuringFastForward") ?: false,
                            call.argument<Int>("audioBufferSize") ?: 2048,
                            call.argument<Int>("audioSampleRate") ?: 48000,
                            call.argument<String>("gbModel") ?: "Autodetect",
                            call.argument<Boolean>("sgbBorders") ?: true,
                            call.argument<Boolean>("crispPixelFilter") ?: true
                        )
                        result.success(null)
                    }
                    "lanHost" -> {
                        val port = call.argument<Int>("port") ?: 45678
                        nativeExecutor.execute {
                            val ok = nativeLanHost(port)
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "lanConnect" -> {
                        val hostIp = call.argument<String>("hostIp") ?: ""
                        val port = call.argument<Int>("port") ?: 45678
                        nativeExecutor.execute {
                            val ok = nativeLanConnect(hostIp, port)
                            mainHandler.post { result.success(ok) }
                        }
                    }
                    "lanStop" -> {
                        nativeExecutor.execute {
                            nativeLanStop()
                            mainHandler.post { result.success(null) }
                        }
                    }
                    "lanGetStatus" -> {
                        val st = nativeLanGetStatus()
                        result.success(mapOf(
                            "state" to (if (st.size >= 6) st[0] else 0),
                            "role" to (if (st.size >= 6) st[1] else 0),
                            "rttMs" to (if (st.size >= 6) st[2] else -1),
                            "txCount" to (if (st.size >= 6) st[3] else 0),
                            "rxCount" to (if (st.size >= 6) st[4] else 0),
                            "port" to (if (st.size >= 6) st[5] else 45678),
                        ))
                    }
                    "setCorePreference" -> {
                        val single = call.argument<String>("singleCore") ?: "mgba"
                        val dual = call.argument<String>("dualCore") ?: "vbam"
                        nativeSetCorePreference(single, dual)
                        result.success(null)
                    }
                    "getActiveCoreInfo" -> {
                        result.success(nativeGetActiveCoreInfo())
                    }
                    "getLinkDebugInfo" -> {
                        result.success(nativeGetLinkDebugInfo())
                    }
                    "dumpDebugSnapshot" -> {
                        result.success(nativeDumpDebugSnapshot())
                    }
                    "getLocalIp" -> {
                        result.success(findLocalLanIp())
                    }
                    "setVbamLinkMode" -> {
                        val modeStr = call.argument<String>("mode") ?: "broker"
                        nativeSetVbamLinkMode(if (modeStr == "cableIpc") 1 else 0)
                        result.success(null)
                    }
                    "getLogDirectory" -> {
                        result.success(getSavedLogDirInfo())
                    }
                    "pickLogDirectory" -> {
                        if (pendingLogDirResult != null) {
                            result.error("BUSY", "Directory picker already open", null)
                            return@setMethodCallHandler
                        }
                        pendingLogDirResult = result
                        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).apply {
                            addFlags(
                                Intent.FLAG_GRANT_READ_URI_PERMISSION or
                                Intent.FLAG_GRANT_WRITE_URI_PERMISSION or
                                Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION
                            )
                        }
                        startActivityForResult(intent, reqPickLogDir)
                    }
                    "saveLogToDirectory" -> {
                        val content = call.argument<String>("content") ?: ""
                        val saved = getSavedLogDirInfo()
                        if (saved == null) {
                            result.error("NO_DIRECTORY", "No persistent log directory configured", null)
                            return@setMethodCallHandler
                        }
                        val treeUri = Uri.parse(saved["uri"]!!)
                        nativeExecutor.execute {
                            try {
                                val out = saveLogContentToTree(treeUri, content)
                                mainHandler.post { result.success(out) }
                            } catch (e: Exception) {
                                mainHandler.post {
                                    result.error("SAVE_FAILED", e.message ?: "Failed to save log", null)
                                }
                            }
                        }
                    }
                    "getLogEnabled" -> {
                        val enabled = getSharedPreferences(prefsName, MODE_PRIVATE).getBoolean(keyLogEnabled, true)
                        result.success(enabled)
                    }
                    "setLogEnabled" -> {
                        val enabled = call.argument<Boolean>("enabled") ?: true
                        getSharedPreferences(prefsName, MODE_PRIVATE)
                            .edit()
                            .putBoolean(keyLogEnabled, enabled)
                            .apply()
                        nativeSetLogEnabled(enabled)
                        result.success(null)
                    }
                    "clearLogs" -> {
                        nativeClearLogs()
                        result.success(null)
                    }
                    else -> result.notImplemented()
                }
            }

        EventChannel(flutterEngine.dartExecutor.binaryMessenger, "com.alphagba.emu/metrics")
            .setStreamHandler(object : EventChannel.StreamHandler {
                override fun onListen(arguments: Any?, events: EventChannel.EventSink?) {
                    metricsSink = events
                }

                override fun onCancel(arguments: Any?) {
                    metricsSink = null
                }
            })
    }

    private fun startMetricsTimer() {
        stopMetricsTimer()
        val r = object : Runnable {
            override fun run() {
                val m = nativeGetMetrics()
                if (m.size >= 4) {
                    metricsSink?.success(
                        mapOf(
                            "fps" to m[0],
                            "speed" to m[1],
                            "width" to m[2].toInt(),
                            "height" to m[3].toInt()
                        )
                    )
                }
                mainHandler.postDelayed(this, 500)
            }
        }
        metricsRunnable = r
        mainHandler.postDelayed(r, 500)
    }

    private fun stopMetricsTimer() {
        metricsRunnable?.let { mainHandler.removeCallbacks(it) }
        metricsRunnable = null
    }

    private fun findLocalLanIp(): String {
        try {
            val interfaces = NetworkInterface.getNetworkInterfaces() ?: return ""
            var fallback = ""
            while (interfaces.hasMoreElements()) {
                val nif = interfaces.nextElement()
                if (!nif.isUp || nif.isLoopback) continue
                val addrs = nif.inetAddresses
                while (addrs.hasMoreElements()) {
                    val addr = addrs.nextElement()
                    if (addr is Inet4Address && !addr.isLoopbackAddress) {
                        val ip = addr.hostAddress ?: continue
                        if (nif.name.startsWith("wlan") || nif.name.startsWith("eth") || nif.name.startsWith("ap")) {
                            return ip
                        }
                        if (fallback.isEmpty()) fallback = ip
                    }
                }
            }
            return fallback
        } catch (_: Exception) {
            return ""
        }
    }

    override fun onDestroy() {
        stopMetricsTimer()
        nativeLanStop()
        nativeSetSurface(null, 0, 0)
        surfaceProducer?.release()
        surfaceProducer = null
        for (i in 0..1) {
            nativeSetSlotSurface(i, null, 0, 0)
            slotProducers[i]?.release()
            slotProducers[i] = null
        }
        super.onDestroy()
    }
}
