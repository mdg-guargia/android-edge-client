#ifndef RINNEGAN_CV_MANAGER_H
#define RINNEGAN_CV_MANAGER_H

#include <android/native_window.h>
#include <jni.h>
#include <opencv2/core/core.hpp>
#include <opencv2/imgproc/imgproc.hpp>
#include "Image_Reader.h"
#include "Native_Camera.h"
#include "Util.h"
#include "FrameStreamer.h"

#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>
#include <thread>


using namespace cv;
using namespace std;

class CV_Manager {
public:
    CV_Manager();
    ~CV_Manager();
    CV_Manager(const CV_Manager &other) = delete;
    CV_Manager &operator=(const CV_Manager &other) = delete;

    // Définit le pointeur vers le buffer de Surface
    void SetNativeWindow(ANativeWindow *native_window);

    void SetUpCamera();
    void CameraLoop();
    void BarcodeDetect(Mat &frame);
    void RunCV();

    /// Configure le streaming TCP vers le serveur edge.
    /// Délègue à FrameStreamer ; non-bloquant (la connexion se fait en
    /// arrière-plan sur le thread sender).
    /// host  : IP de la VM (ex: "172.20.10.8")
    /// port  : port TCP du serveur (ex: 5005)
    /// fps   : cadence max d'envoi (ex: 10) — la caméra capture à ~30, on
    ///         throttle pour ne pas saturer le réseau.
    void ConfigureStreaming(const std::string& host, int port, int target_fps = 10);

    void HaltCamera();
    void FlipCamera();
    void ReleaseMats();

    /// Démarre le thread CameraLoop (joinable, suivi par CV_Manager).
    /// Doit être appelé après SetUpCamera. Sans effet si déjà démarré.
    void StartCameraLoop();

    /// Signale au thread CameraLoop de s'arrêter et bloque jusqu'à son join.
    /// Sans effet si pas démarré.
    void StopCameraLoop();

    /// Dispatcher de commandes reçues du serveur (via FrameStreamer).
    /// Codes :
    ///   1 = FLIP camera
    ///   2 = TORCH toggle
    void HandleServerCommand(uint32_t cmd_id);

    /// Notifie le manager d'une nouvelle position GPS (depuis Java).
    void OnLocationChanged(double lat, double lon, int64_t ts_ms);

    /// Reçoit un chunk audio PCM depuis Java (AudioRecord) → transmet au serveur.
    void OnAudioChunk(const uint8_t* pcm_bytes, size_t length);

private:
    ANativeWindow *m_native_window = nullptr;
    ANativeWindow_Buffer m_native_buffer{};
    Native_Camera *m_native_camera = nullptr;
    camera_type m_selected_camera_type = BACK_CAMERA; // Par défaut
    ImageFormat m_view{0, 0, 0};
    Image_Reader *m_image_reader = nullptr;
    AImage *m_image = nullptr;
    volatile bool m_camera_ready = false;
    clock_t start_t = 0, end_t = 0;
    double  total_t = 0;
    bool scan_mode = false;
    Mat display_mat;
    Mat frame_gray;
    Mat grad_x;
    Mat abs_grad_x;
    Mat grad_y;
    Mat abs_grad_y;
    Mat detected_edges;
    Mat thresh;
    Mat kernel;
    Mat anchor;
    Mat cleaned;
    Mat hierarchy;
    vector<vector<Point>> contours;
    Scalar CV_PURPLE = Scalar(255, 0, 255);
    Scalar CV_RED = Scalar(255, 0, 0);
    Scalar CV_GREEN = Scalar(0, 255, 0);
    Scalar CV_BLUE = Scalar(0, 0, 255);
    bool m_camera_thread_stopped = false;
    std::thread m_camera_thread;  // suivi du thread CameraLoop (joinable)

    // État de la torche (toggle côté mobile)
    bool m_torch_on = false;

    // Streaming TCP délégué → cf. FrameStreamer.h
    FrameStreamer m_streamer;
};

#endif //RINNEGAN_CV_MANAGER_H
