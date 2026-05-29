#include "CV_Manager.h"

using namespace std;
using namespace cv;

CV_Manager::CV_Manager()
        : m_native_window(nullptr), m_native_camera(nullptr),
          m_image_reader(nullptr), m_image(nullptr),
          m_camera_ready(false) {
}

CV_Manager::~CV_Manager() {
    // 1. Stop le thread CameraLoop avant de toucher aux ressources qu'il utilise
    StopCameraLoop();

    // 2. Stop le thread d'envoi
    m_streamer.Stop();

    // 3. Libère les ressources caméra
    if (m_native_camera != nullptr) {
        delete m_native_camera;
        m_native_camera = nullptr;
    }
    if (m_native_window != nullptr) {
        ANativeWindow_release(m_native_window);
        m_native_window = nullptr;
    }
    if (m_image_reader != nullptr) {
        delete m_image_reader;
        m_image_reader = nullptr;
    }
}

void CV_Manager::StartCameraLoop() {
    if (m_camera_thread.joinable()) {
        LOGE("StartCameraLoop: thread already running");
        return;
    }
    m_camera_thread_stopped = false;
    m_camera_thread = std::thread(&CV_Manager::CameraLoop, this);
    LOGI("CameraLoop started");
}

void CV_Manager::StopCameraLoop() {
    if (!m_camera_thread.joinable()) return;
    m_camera_thread_stopped = true;
    m_camera_thread.join();
    LOGI("CameraLoop stopped");
}

void CV_Manager::ConfigureStreaming(const std::string& host, int port, int target_fps) {
    // Délégation au FrameStreamer + enregistrement du dispatcher de commandes.
    // Le callback est appelé dans le thread receveur du FrameStreamer ; on
    // dispatche vers les méthodes appropriées de CV_Manager.
    m_streamer.Start(host, port, target_fps,
        [this](uint32_t cmd) { HandleServerCommand(cmd); });
}

void CV_Manager::OnLocationChanged(double lat, double lon, int64_t ts_ms) {
    LOGI("CV_Manager: location %.6f, %.6f (ts=%lld)",
         lat, lon, (long long)ts_ms);
    m_streamer.SendGps(lat, lon, ts_ms);
}

void CV_Manager::OnAudioChunk(const uint8_t* pcm_bytes, size_t length) {
    // Pas de log par chunk (5/s = trop bruyant). Le serveur loguera.
    m_streamer.SendAudio(pcm_bytes, length);
}

void CV_Manager::HandleServerCommand(uint32_t cmd_id) {
    LOGI("CV_Manager: command %u", cmd_id);
    switch (cmd_id) {
        case 1:  // FLIP
            FlipCamera();   // gère elle-même le reset de m_torch_on
            break;

        case 2:  // TORCH toggle
            m_torch_on = !m_torch_on;
            if (m_native_camera != nullptr) {
                m_native_camera->SetTorch(m_torch_on);
            } else {
                LOGE("HandleServerCommand: torch toggle ignored (no camera)");
            }
            break;

        default:
            LOGE("HandleServerCommand: unknown cmd %u", cmd_id);
            break;
    }
}

void CV_Manager::SetNativeWindow(ANativeWindow *native_window) {
    m_native_window = native_window;
}

void CV_Manager::SetUpCamera() {
    m_native_camera = new Native_Camera(m_selected_camera_type);

    m_native_camera->MatchCaptureSizeRequest(&m_view,
                                             ANativeWindow_getWidth(m_native_window),
                                             ANativeWindow_getHeight(m_native_window));

    ASSERT(m_view.width && m_view.height, "Could not find supportable resolution");

    int nativeWidth = ANativeWindow_getWidth(m_native_window);
    int nativeHeight = ANativeWindow_getHeight(m_native_window);
    LOGI("Native window dimensions: %d x %d", nativeWidth, nativeHeight);

    // ★ FIX CRITIQUE : la caméra capture en LANDSCAPE (832x600 par ex.) mais
    // PresentImage90/270 fait une rotation 90° → l'image affichée est PORTRAIT
    // (600x832). Le buffer doit donc avoir les dimensions SWAPPÉES, sinon
    // PresentImage90 ne remplit qu'une zone partielle → bandes noires.
    uint32_t orientation = m_native_camera->GetOrientation();
    int buf_w = m_view.width;
    int buf_h = m_view.height;
    if (orientation == 90 || orientation == 270) {
        std::swap(buf_w, buf_h);
    }
    LOGI("Buffer geometry: %d x %d (camera native %d x %d, rotation %u)",
         buf_w, buf_h, m_view.width, m_view.height, orientation);

    ANativeWindow_setBuffersGeometry(m_native_window, buf_w, buf_h,
                                     WINDOW_FORMAT_RGBX_8888);

    m_image_reader = new Image_Reader(&m_view, AIMAGE_FORMAT_YUV_420_888);
    m_image_reader->SetPresentRotation(orientation);

    ANativeWindow *image_reader_window = m_image_reader->GetNativeWindow();
    m_camera_ready = m_native_camera->CreateCaptureSession(image_reader_window);
}

void CV_Manager::CameraLoop() {
    bool buffer_printout = false;

    while (1) {
        if (m_camera_thread_stopped) { break; }
        if (!m_camera_ready || !m_image_reader) { continue; }
        m_image = m_image_reader->GetLatestImage();
        if (m_image == nullptr) { continue; }

        ANativeWindow_acquire(m_native_window);
        ANativeWindow_Buffer buffer;
        if (ANativeWindow_lock(m_native_window, &buffer, nullptr) < 0) {
            LOGE("ANativeWindow_lock failed");
            m_image_reader->DeleteImage(m_image);
            m_image = nullptr;
            ANativeWindow_release(m_native_window);
            continue;
        }

        if (!buffer_printout) {
            buffer_printout = true;
            LOGI("/// H-W-S-F: %d, %d, %d, %d",
                 buffer.height, buffer.width, buffer.stride, buffer.format);
        }

        // 1. Convertit YUV → RGBA et écrit dans le buffer de la SurfaceView.
        m_image_reader->DisplayImage(&buffer, m_image);
        m_image = nullptr;

        // 2. Mat qui pointe sur la zone utile du buffer (width pixels par row,
        //    avec stride entre les rows). Avant : on prenait buffer.stride
        //    comme "cols" → la Mat contenait du padding noir à droite → JPEG
        //    avait des bandes noires.
        display_mat = Mat(buffer.height, buffer.width, CV_8UC4,
                          buffer.bits, buffer.stride * 4);

        // 3. Envoi vers le serveur edge : non-bloquant, throttle interne,
        //    drop-oldest si la queue sature.
        m_streamer.Enqueue(display_mat);

        //BarcodeDetect(display_mat);  // détection locale désactivée (offload server)

        ANativeWindow_unlockAndPost(m_native_window);
        ANativeWindow_release(m_native_window);
        ReleaseMats();
    }
}

void CV_Manager::BarcodeDetect(Mat &frame) {
    int ddepth = CV_16S;

    cvtColor(frame, frame_gray, COLOR_RGBA2GRAY);

    Sobel(frame_gray, grad_x, ddepth, 1, 0);
    convertScaleAbs(grad_x, abs_grad_x);
    Sobel(frame_gray, grad_y, ddepth, 0, 1);
    convertScaleAbs(grad_y, abs_grad_y);

    // Combinaison X + Y (et non X + X comme dans le code original)
    addWeighted(abs_grad_x, 0.5, abs_grad_y, 0.5, 0, detected_edges);

    GaussianBlur(detected_edges, detected_edges, Size(3, 3), 0, 0, BORDER_DEFAULT);

    threshold(detected_edges, thresh, 120, 255, THRESH_BINARY);
    threshold(thresh, thresh, 0, 255, THRESH_BINARY + THRESH_OTSU);

    kernel = getStructuringElement(MORPH_RECT, Size(21, 7));
    morphologyEx(thresh, cleaned, MORPH_CLOSE, kernel);

    // Mat() = kernel 3x3 par défaut (l'ancien code passait un Mat non initialisé)
    erode(cleaned, cleaned, Mat(), Point(-1, -1), 4);
    dilate(cleaned, cleaned, Mat(), Point(-1, -1), 4);

    findContours(cleaned, contours, hierarchy, RETR_EXTERNAL, CHAIN_APPROX_SIMPLE);

    if (contours.empty()) return;  // évite underflow size_t plus bas

    std::sort(contours.begin(), contours.end(),
              [](const vector<Point>& c1, const vector<Point>& c2) {
                  return contourArea(c1, false) < contourArea(c2, false);
              });

    drawContours(frame, contours, int(contours.size() - 1),
                 CV_GREEN, 2, LINE_8, hierarchy, 0, Point());
}

void CV_Manager::RunCV() {
    scan_mode = true;
    total_t = 0;
    start_t = clock();
}

void CV_Manager::HaltCamera() {
    if (m_native_camera == nullptr) {
        LOGE("Can't flip camera without camera instance");
        return;
    } else if (m_native_camera->GetCameraCount() < 2) {
        LOGE("Only one camera is available");
        return;
    }
    m_camera_thread_stopped = true;
}

void CV_Manager::FlipCamera() {
    LOGI("FlipCamera: begin");

    // ★ 1. Stop le CameraLoop ET attend son join AVANT de toucher quoi que ce
    // soit. Sans ce join, on detruisait m_native_camera/m_image_reader pendant
    // que le thread les utilisait encore → use-after-free → crash random.
    StopCameraLoop();

    // 2. Libère les ressources caméra (maintenant safe, plus aucun thread)
    m_camera_ready = false;

    if (m_image_reader != nullptr) {
        delete m_image_reader;
        m_image_reader = nullptr;
    }
    if (m_native_camera != nullptr) {
        delete m_native_camera;
        m_native_camera = nullptr;
    }

    // 3. Bascule le type de caméra
    if (m_selected_camera_type == FRONT_CAMERA) {
        m_selected_camera_type = BACK_CAMERA;
    } else {
        m_selected_camera_type = FRONT_CAMERA;
    }

    // 4. Reset l'état torche : la nouvelle caméra démarre flash off
    m_torch_on = false;

    // 5. Re-création des ressources + redémarrage du loop
    SetUpCamera();
    StartCameraLoop();

    LOGI("FlipCamera: done (new type=%s)",
         m_selected_camera_type == BACK_CAMERA ? "BACK" : "FRONT");
}

void CV_Manager::ReleaseMats() {
    display_mat.release();
    frame_gray.release();
    grad_x.release();
    abs_grad_x.release();
    grad_y.release();
    abs_grad_y.release();
    detected_edges.release();
    thresh.release();
    kernel.release();
    anchor.release();
    cleaned.release();
    hierarchy.release();
}
