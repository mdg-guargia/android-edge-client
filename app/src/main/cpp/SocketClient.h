#pragma once
#include <cstdint>
#include <mutex>
#include <string>
#include <opencv2/core.hpp>
#include <android/log.h>

#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "SocketClient", __VA_ARGS__)
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO,  "SocketClient", __VA_ARGS__)

class SocketClient {
public:
    SocketClient(const char* hostname, int port);
    ~SocketClient();

    bool ConnectToServer();
    bool SendImageDims(int width, int height);

    /// Envoie une frame JPEG. Prefixe avec type=0x01 + size.
    bool SendImage(const cv::Mat& frame);

    /// Envoie une mise à jour GPS au format "lat,lon,timestamp_ms".
    /// Prefixe avec type=0x02 + size.
    bool SendGpsUpdate(double lat, double lon, int64_t ts_ms);

    /// Envoie un chunk audio PCM 16-bit signed LE 16 kHz mono.
    /// Prefixe avec type=0x03 + size.
    bool SendAudioChunk(const uint8_t* pcm_bytes, size_t length);

    void Disconnect();
    bool IsConnected() const { return m_connected; }

    /// Lit (bloquant) un uint32 little-endian envoyé par le serveur.
    bool RecvCommand(uint32_t* cmd_out);

private:
    std::string m_hostname;
    int         m_port;
    int         m_socket_fd;
    bool        m_connected;

    // Sérialise les writes (SendImage + SendGpsUpdate peuvent venir de threads
    // différents → sans ce mutex on aurait des messages interleavés).
    std::mutex  m_send_mutex;

    bool SendAll(const uint8_t* data, size_t length);

    // Envoie un message typé : [type:u8][size:u32 LE][payload].
    // Thread-safe (acquiert m_send_mutex).
    bool SendTypedMessage(uint8_t type, const uint8_t* data, size_t length);
};