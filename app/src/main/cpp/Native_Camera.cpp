//
// Created by ladiaviakoye on 11/02/2025.
//

#include "Native_Camera.h"


Native_Camera::Native_Camera(camera_type type) {

    ACameraMetadata *cameraMetadata = nullptr;
    camera_status_t cameraStatus = ACAMERA_OK;

    m_camera_manager = ACameraManager_create();

    cameraStatus =
            ACameraManager_getCameraIdList(m_camera_manager, &m_camera_id_list);
    ASSERT(cameraStatus == ACAMERA_OK,
           "Failed to get camera id list (reason: %d)", cameraStatus);
    ASSERT(m_camera_id_list->numCameras > 0, "No camera device detected");

    // ASSUMPTION: Back camera is index[0] and front is index[1]
    // TODO - why I need orientation as is below
    if (type == BACK_CAMERA) {
        m_selected_camera_id = m_camera_id_list->cameraIds[0];
        m_camera_orientation = 90;
    } else {
        ASSERT(m_camera_id_list->numCameras > 1, "No dual camera setup");
        m_selected_camera_id = m_camera_id_list->cameraIds[1];
        m_camera_orientation = 270;
    }

    cameraStatus = ACameraManager_getCameraCharacteristics(
            m_camera_manager, m_selected_camera_id, &cameraMetadata);
    ASSERT(cameraStatus == ACAMERA_OK, "Failed to get camera meta data of ID: %s",
           m_selected_camera_id);

    m_device_state_callbacks.onDisconnected = CameraDeviceOnDisconnected;
    m_device_state_callbacks.onError = CameraDeviceOnError;

    cameraStatus =
            ACameraManager_openCamera(m_camera_manager, m_selected_camera_id,
                                      &m_device_state_callbacks, &m_camera_device);
    ASSERT(cameraStatus == ACAMERA_OK, "Failed to open camera device (id: %s)",
           m_selected_camera_id);

//  ACameraMetadata_const_entry entry;
//  ACameraMetadata_getConstEntry(
//      cameraMetadata, ACAMERA_INFO_SUPPORTED_HARDWARE_LEVEL, &entry);

    ACameraMetadata_free(cameraMetadata);
    m_camera_ready = true;
}

Native_Camera::~Native_Camera() {
    if (m_capture_request != nullptr) {
        ACaptureRequest_free(m_capture_request);
        m_capture_request = nullptr;
    }

    if (m_camera_output_target != nullptr) {
        ACameraOutputTarget_free(m_camera_output_target);
        m_camera_output_target = nullptr;
    }

    if (m_camera_device != nullptr) {
        ACameraDevice_close(m_camera_device);
        m_camera_device = nullptr;
    }

    ACaptureSessionOutputContainer_remove(m_capture_session_output_container,
                                          m_session_output);
    if (m_session_output != nullptr) {
        ACaptureSessionOutput_free(m_session_output);
        m_session_output = nullptr;
    }

    if (m_capture_session_output_container != nullptr) {
        ACaptureSessionOutputContainer_free(m_capture_session_output_container);
        m_capture_session_output_container = nullptr;
    }

    ACameraManager_delete(m_camera_manager);
}

bool Native_Camera::MatchCaptureSizeRequest(ImageFormat *resView, int32_t width, int32_t height) {
    Display_Dimension disp(width, height);
    if (m_camera_orientation == 90 || m_camera_orientation == 270) {
        disp.Flip();
    }

    ACameraMetadata *metadata;
    ACameraManager_getCameraCharacteristics(m_camera_manager,
                                            m_selected_camera_id, &metadata);
    ACameraMetadata_const_entry entry;
    ACameraMetadata_getConstEntry(
            metadata, ACAMERA_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, &entry);

    // ★ Cherche la PLUS GRANDE résolution YUV_420_888 sous un plafond de 1280×720
    // (HD raisonnable sans saturer la CPU phone ni le réseau).
    // L'algo original prenait la plus PETITE → image pixelisée.
    bool foundIt = false;
    const Display_Dimension max_cap(1280, 720);
    Display_Dimension foundRes(0, 0);

    for (int i = 0; i < entry.count; ++i) {
        int32_t input = entry.data.i32[i * 4 + 3];
        int32_t format = entry.data.i32[i * 4 + 0];
        if (input) continue;
        if (format != AIMAGE_FORMAT_YUV_420_888) continue;

        Display_Dimension res(entry.data.i32[i * 4 + 1],
                              entry.data.i32[i * 4 + 2]);
        if (!disp.IsSameRatio(res)) continue;

        // Plus grande que ce qu'on a déjà, mais sous le plafond
        if (max_cap > res && res > foundRes) {
            foundIt = true;
            foundRes = res;
        }
    }

    if (foundIt) {
        resView->width = foundRes.org_width();
        resView->height = foundRes.org_height();
    } else {
        if (disp.IsPortrait()) {
            resView->width = 600;
            resView->height = 800;
        } else {
            resView->width = 800;
            resView->height = 600;
        }
    }
    resView->format = AIMAGE_FORMAT_YUV_420_888;
    LOGI("Camera resolution selected: %d x %d (max cap 1280x720)",
         resView->width, resView->height);
    ACameraMetadata_free(metadata);
    return foundIt;
}

bool Native_Camera::CreateCaptureSession(ANativeWindow *window) {

    camera_status_t cameraStatus = ACAMERA_OK;

    ACaptureSessionOutputContainer_create(&m_capture_session_output_container);
    ANativeWindow_acquire(window);
    ACaptureSessionOutput_create(window, &m_session_output);
    ACaptureSessionOutputContainer_add(m_capture_session_output_container,
                                       m_session_output);
    ACameraOutputTarget_create(window, &m_camera_output_target);

    // TEMPLATE_RECORD because rather have post-processing quality for more
    // accureate CV algo
    // Frame rate should be good since all image buffers are being done from
    // native side
    cameraStatus = ACameraDevice_createCaptureRequest(m_camera_device,
                                                      TEMPLATE_RECORD, &m_capture_request);
    ASSERT(cameraStatus == ACAMERA_OK,
           "Failed to create preview capture request (id: %s)",
           m_selected_camera_id);

    ACaptureRequest_addTarget(m_capture_request, m_camera_output_target);

    // ── Auto-focus continu vidéo ──
    uint8_t af_mode = ACAMERA_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_CONTROL_AF_MODE, 1, &af_mode);

    // ── Auto-exposure continu ──
    uint8_t ae_mode = ACAMERA_CONTROL_AE_MODE_ON;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_CONTROL_AE_MODE, 1, &ae_mode);

    // ── Auto white balance ──
    uint8_t awb_mode = ACAMERA_CONTROL_AWB_MODE_AUTO;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_CONTROL_AWB_MODE, 1, &awb_mode);

    // ── ★ Edge enhancement HAUTE QUALITÉ ──
    // Le défaut est FAST (rapide mais flou). HIGH_QUALITY améliore nettement
    // les contours sans surcoût perceptible sur les capteurs modernes.
    uint8_t edge_mode = ACAMERA_EDGE_MODE_HIGH_QUALITY;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_EDGE_MODE, 1, &edge_mode);

    // ── ★ Noise reduction HAUTE QUALITÉ ──
    // Idem : par défaut FAST, on passe en HQ pour des aplats plus propres.
    uint8_t nr_mode = ACAMERA_NOISE_REDUCTION_MODE_HIGH_QUALITY;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_NOISE_REDUCTION_MODE, 1, &nr_mode);

    // ── ★ Stabilisation vidéo numérique (EIS) si supportée ──
    // Atténue le micro-shake → moins de motion-blur.
    uint8_t stab_mode = ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE_ON;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_CONTROL_VIDEO_STABILIZATION_MODE, 1, &stab_mode);

    m_capture_session_state_callbacks.onReady = CaptureSessionOnReady;
    m_capture_session_state_callbacks.onActive = CaptureSessionOnActive;
    ACameraDevice_createCaptureSession(
            m_camera_device, m_capture_session_output_container,
            &m_capture_session_state_callbacks, &m_capture_session);

    ACameraCaptureSession_setRepeatingRequest(m_capture_session, nullptr, 1,
                                              &m_capture_request, nullptr);

    return true;
}

void Native_Camera::SetTorch(bool on) {
    if (m_capture_request == nullptr || m_capture_session == nullptr) {
        LOGE("SetTorch: capture session not ready");
        return;
    }

    // 1. Désactiver l'auto-flash de l'AE → on contrôle la torche manuellement.
    uint8_t ae_mode = ACAMERA_CONTROL_AE_MODE_ON;
    ACaptureRequest_setEntry_u8(m_capture_request,
                                ACAMERA_CONTROL_AE_MODE, 1, &ae_mode);

    // 2. Régler le flash en mode torche (continu) ou off.
    uint8_t flash_mode = on ? ACAMERA_FLASH_MODE_TORCH : ACAMERA_FLASH_MODE_OFF;
    camera_status_t s = ACaptureRequest_setEntry_u8(
            m_capture_request, ACAMERA_FLASH_MODE, 1, &flash_mode);
    if (s != ACAMERA_OK) {
        LOGE("SetTorch: setEntry FLASH_MODE failed (%d)", s);
        return;
    }

    // 3. Ré-émettre la repeating request avec le request modifié.
    s = ACameraCaptureSession_setRepeatingRequest(
            m_capture_session, nullptr, 1, &m_capture_request, nullptr);
    if (s != ACAMERA_OK) {
        LOGE("SetTorch: setRepeatingRequest failed (%d)", s);
        return;
    }

    LOGI("Torch %s", on ? "ON" : "OFF");
}