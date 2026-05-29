#include <jni.h>
#include <string>
#include <android/asset_manager_jni.h>
#include <android/native_window_jni.h>
#include <thread>
#include "CV_Manager.h"

static CV_Manager app;

extern "C" JNIEXPORT jstring JNICALL
Java_com_example_projetedge_MainActivity_stringFromJNI(
        JNIEnv* env,
        jobject /* this */) {
    std::string hello = "Hello from C++";
    return env->NewStringUTF(hello.c_str());
}
extern "C"
JNIEXPORT void JNICALL
Java_com_example_projetedge_MainActivity_scan(JNIEnv *env, jobject thiz) {
    // TODO: implement scan()
    app.RunCV();

}
extern "C"
JNIEXPORT void JNICALL
Java_com_example_projetedge_MainActivity_flipCamera(JNIEnv *env, jobject thiz) {
    // TODO: implement flipCamera()
    app.FlipCamera();
}
extern "C"
JNIEXPORT void JNICALL
Java_com_example_projetedge_MainActivity_setSurface(JNIEnv *env, jobject thiz, jobject surface) {
    ANativeWindow* window = ANativeWindow_fromSurface(env, surface);
    app.SetNativeWindow(window);

    // Configuration de la caméra
    app.SetUpCamera();

    // Court délai pour assurer l'init des ressources caméra
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // ★ Démarre le thread CameraLoop via CV_Manager (joinable, tracké).
    // Indispensable pour que FlipCamera puisse l'arrêter proprement.
    app.StartCameraLoop();
}

// Configure le streaming TCP vers le serveur edge.
// À appeler depuis Java AVANT setSurface (sinon les premières frames ne partent pas).
extern "C"
JNIEXPORT void JNICALL
Java_com_example_projetedge_MainActivity_configureStreaming(
        JNIEnv* env, jobject /*thiz*/, jstring jhost, jint port, jint targetFps) {
    const char* c_host = env->GetStringUTFChars(jhost, nullptr);
    std::string host(c_host ? c_host : "");
    env->ReleaseStringUTFChars(jhost, c_host);

    app.ConfigureStreaming(host, port, targetFps);
}

// Pousse une mise à jour de position GPS depuis Java vers le natif.
extern "C"
JNIEXPORT void JNICALL
Java_com_example_projetedge_MainActivity_pushLocation(
        JNIEnv* /*env*/, jobject /*thiz*/,
        jdouble lat, jdouble lon, jlong tsMs) {
    app.OnLocationChanged(static_cast<double>(lat),
                          static_cast<double>(lon),
                          static_cast<int64_t>(tsMs));
}

// Pousse un chunk audio PCM (byte[]) depuis Java (AudioRecord) vers le natif.
// `length` est le nombre d'octets réellement lus (<= buffer.size).
extern "C"
JNIEXPORT void JNICALL
Java_com_example_projetedge_MainActivity_pushAudio(
        JNIEnv* env, jobject /*thiz*/,
        jbyteArray data, jint length) {
    if (length <= 0 || data == nullptr) return;

    // GetByteArrayElements peut copier ou pinner ; mode JNI_ABORT = pas de
    // copy-back (on lit seulement).
    jbyte* bytes = env->GetByteArrayElements(data, nullptr);
    if (bytes == nullptr) return;

    app.OnAudioChunk(reinterpret_cast<const uint8_t*>(bytes),
                     static_cast<size_t>(length));

    env->ReleaseByteArrayElements(data, bytes, JNI_ABORT);
}