package com.example.projetedge

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.hardware.camera2.CameraAccessException
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.location.Location
import android.location.LocationListener
import android.location.LocationManager
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.os.Build
import android.os.Bundle
import android.util.Log
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import com.example.projetedge.databinding.ActivityMainBinding
import java.util.concurrent.atomic.AtomicBoolean

class MainActivity : AppCompatActivity() {
    private var binding: ActivityMainBinding? = null
    private var locationManager: LocationManager? = null

    // Audio capture
    private var audioRecord: AudioRecord? = null
    private var audioThread: Thread? = null
    private val audioRunning = AtomicBoolean(false)

    // ───── Méthodes natives (JNI) ─────
    external fun scan()
    external fun flipCamera()
    external fun setSurface(surface: Surface?)
    external fun configureStreaming(host: String, port: Int, targetFps: Int)
    /** Pousse une position GPS vers le code natif. */
    external fun pushLocation(lat: Double, lon: Double, tsMs: Long)
    /** Pousse un chunk audio PCM 16-bit signed LE 16 kHz mono. */
    external fun pushAudio(data: ByteArray, length: Int)

    // LocationListener réutilisable
    private val locationListener = object : LocationListener {
        override fun onLocationChanged(location: Location) {
            Log.d(TAG, "Location: ${location.latitude}, ${location.longitude}")
            try {
                pushLocation(location.latitude, location.longitude, location.time)
            } catch (e: Throwable) {
                Log.e(TAG, "pushLocation failed", e)
            }
        }
        // Pas utiles sur API ≥ 24 mais requis pour compat
        @Deprecated("Deprecated in API 29")
        override fun onStatusChanged(provider: String?, status: Int, extras: Bundle?) {}
        override fun onProviderEnabled(provider: String) {
            Log.i(TAG, "Provider enabled: $provider")
        }
        override fun onProviderDisabled(provider: String) {
            Log.w(TAG, "Provider disabled: $provider")
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding?.root)

        val requiredPermissions = arrayOf(
            Manifest.permission.CAMERA,
            Manifest.permission.INTERNET,
            Manifest.permission.ACCESS_FINE_LOCATION,
            Manifest.permission.ACCESS_COARSE_LOCATION,
            Manifest.permission.RECORD_AUDIO,
        )

        if (!hasPermissions(requiredPermissions)) {
            ActivityCompat.requestPermissions(this, requiredPermissions, PERMISSION_REQUEST_CODE)
        } else {
            initNativeComponents()
        }
    }

    private fun initNativeComponents() {
        // 1. Streaming TCP (thread d'arrière-plan car connect() peut bloquer)
        val host = getString(R.string.server_host)
        val port = getString(R.string.server_port).toInt()
        val fps  = getString(R.string.server_fps).toInt()
        Log.i(TAG, "Configuring streaming to $host:$port @ $fps fps")
        Thread {
            try { configureStreaming(host, port, fps) }
            catch (e: Throwable) { Log.e(TAG, "configureStreaming failed", e) }
        }.start()

        // 2. SurfaceView
        val surfaceView: SurfaceView = binding!!.surfaceView
        surfaceView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                Log.v(TAG, "surfaceCreated"); setSurface(holder.surface)
            }
            override fun surfaceChanged(holder: SurfaceHolder, f: Int, w: Int, h: Int) {}
            override fun surfaceDestroyed(holder: SurfaceHolder) {}
        })

        // 3. Boutons
        binding!!.scanButton.setOnClickListener { scan() }
        binding!!.flipButton.setOnClickListener { flipCamera() }

        // 4. GPS — subscribe au LocationManager
        startLocationUpdates()

        // 5. Audio — démarre le thread de capture micro
        startAudioCapture()

        // 6. Log caméras
        val manager = getSystemService(CAMERA_SERVICE) as CameraManager
        try {
            for (cameraId in manager.cameraIdList) {
                val ch = manager.getCameraCharacteristics(cameraId)
                Log.d(TAG, "Camera ID: $cameraId, hwLevel=" +
                        ch.get(CameraCharacteristics.INFO_SUPPORTED_HARDWARE_LEVEL))
            }
        } catch (e: CameraAccessException) {
            Log.e(TAG, "Erreur d'accès à la caméra", e)
        }
    }

    /**
     * Démarre la subscription LocationManager. Émet une nouvelle position dès
     * que le téléphone bouge de >= 1m ou toutes les 2s, depuis les providers
     * GPS (extérieur) et NETWORK (intérieur, plus rapide à fixer).
     */
    private fun startLocationUpdates() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.ACCESS_FINE_LOCATION)
            != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "Location permission missing, skipping")
            return
        }

        locationManager = getSystemService(Context.LOCATION_SERVICE) as LocationManager
        val lm = locationManager ?: return

        val providers = mutableListOf<String>()
        if (lm.isProviderEnabled(LocationManager.GPS_PROVIDER))     providers += LocationManager.GPS_PROVIDER
        if (lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER)) providers += LocationManager.NETWORK_PROVIDER

        if (providers.isEmpty()) {
            Log.w(TAG, "Aucun provider GPS/Network actif. Active la localisation système.")
            Toast.makeText(this, "Active la localisation système pour le GPS",
                Toast.LENGTH_LONG).show()
            return
        }

        for (p in providers) {
            try {
                lm.requestLocationUpdates(p, 2000L /* minTime ms */, 1.0f /* minDistance m */,
                                          locationListener)
                Log.i(TAG, "Location subscribed to $p")
                // Envoie immédiatement la dernière position connue, si dispo
                val last = lm.getLastKnownLocation(p)
                if (last != null) {
                    pushLocation(last.latitude, last.longitude, last.time)
                }
            } catch (se: SecurityException) {
                Log.e(TAG, "SecurityException requesting updates from $p", se)
            }
        }
    }

    /**
     * Démarre la capture audio dans un thread dédié.
     * Format : PCM 16-bit signed LE, 16 kHz, mono. Chunks de ~200ms.
     */
    @Suppress("MissingPermission") // vérifiée juste avant l'appel
    private fun startAudioCapture() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO)
            != PackageManager.PERMISSION_GRANTED) {
            Log.w(TAG, "RECORD_AUDIO non accordée, skip audio")
            return
        }
        if (audioRunning.get()) return

        val sampleRate = 16_000
        val channel    = AudioFormat.CHANNEL_IN_MONO
        val encoding   = AudioFormat.ENCODING_PCM_16BIT
        val chunkBytes = 6_400  // 200 ms à 16 kHz mono 16-bit
        val minBuf     = AudioRecord.getMinBufferSize(sampleRate, channel, encoding)
        val bufSize    = maxOf(chunkBytes * 2, minBuf)

        try {
            audioRecord = AudioRecord(
                MediaRecorder.AudioSource.MIC,
                sampleRate, channel, encoding,
                bufSize
            )
            if (audioRecord?.state != AudioRecord.STATE_INITIALIZED) {
                Log.e(TAG, "AudioRecord init failed (state=${audioRecord?.state})")
                audioRecord?.release()
                audioRecord = null
                return
            }
            audioRecord?.startRecording()
        } catch (e: Throwable) {
            Log.e(TAG, "AudioRecord setup failed", e)
            return
        }

        audioRunning.set(true)
        audioThread = Thread {
            val buf = ByteArray(chunkBytes)
            Log.i(TAG, "Audio thread started (16 kHz mono PCM)")
            while (audioRunning.get()) {
                val n = try {
                    audioRecord?.read(buf, 0, buf.size) ?: -1
                } catch (e: Throwable) {
                    Log.e(TAG, "AudioRecord.read failed", e); -1
                }
                if (n > 0) {
                    try { pushAudio(buf, n) }
                    catch (e: Throwable) { Log.e(TAG, "pushAudio failed", e) }
                } else if (n < 0) {
                    Log.e(TAG, "AudioRecord.read returned $n, stop")
                    break
                }
            }
            Log.i(TAG, "Audio thread stopped")
        }.apply {
            name = "audio-capture"
            start()
        }
    }

    private fun stopAudioCapture() {
        audioRunning.set(false)
        audioThread?.join(500)
        audioThread = null
        try {
            audioRecord?.stop()
            audioRecord?.release()
        } catch (_: Throwable) {}
        audioRecord = null
    }

    override fun onDestroy() {
        super.onDestroy()
        locationManager?.removeUpdates(locationListener)
        stopAudioCapture()
    }

    private fun hasPermissions(permissions: Array<String>): Boolean {
        for (p in permissions) {
            if (ContextCompat.checkSelfPermission(this, p) != PackageManager.PERMISSION_GRANTED)
                return false
        }
        return true
    }

    override fun onRequestPermissionsResult(
        requestCode: Int, permissions: Array<String?>, grantResults: IntArray
    ) {
        if (requestCode == PERMISSION_REQUEST_CODE) {
            // On exige au moins CAMERA + INTERNET. Le GPS est optionnel : si refusé,
            // on continue quand même mais la carte restera vide.
            val cameraIdx    = permissions.indexOf(Manifest.permission.CAMERA)
            val internetIdx  = permissions.indexOf(Manifest.permission.INTERNET)
            val mandatoryOk =
                (cameraIdx   < 0 || grantResults[cameraIdx]   == PackageManager.PERMISSION_GRANTED) &&
                (internetIdx < 0 || grantResults[internetIdx] == PackageManager.PERMISSION_GRANTED)

            if (mandatoryOk) {
                initNativeComponents()
            } else {
                Toast.makeText(this,
                    "Camera et Internet sont nécessaires pour le bon fonctionnement.",
                    Toast.LENGTH_LONG).show()
                finish()
            }
        } else {
            super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        }
    }

    companion object {
        init { System.loadLibrary("ProjetEdge") }
        private const val TAG = "CameraNDK"
        private const val PERMISSION_REQUEST_CODE = 1
    }
}
