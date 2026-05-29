//
// Created by Loez on 20/02/2026.
//

#include "SocketClient.h"

#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <opencv2/imgproc.hpp>
#include <opencv2/imgcodecs.hpp>

SocketClient::SocketClient(const char* hostname, int port)
        : m_hostname(hostname), m_port(port), m_socket_fd(-1), m_connected(false) {}

SocketClient::~SocketClient() {
    Disconnect();
}

bool SocketClient::ConnectToServer() {
    m_socket_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (m_socket_fd < 0) {
        LOGE("Failed to create socket");
        return false;
    }

    sockaddr_in server_addr{};
    server_addr.sin_family = AF_INET;
    server_addr.sin_port   = htons(m_port);

    if (inet_pton(AF_INET, m_hostname.c_str(), &server_addr.sin_addr) <= 0) {
        LOGE("Invalid address: %s", m_hostname.c_str());
        return false;
    }

    if (connect(m_socket_fd, (sockaddr*)&server_addr, sizeof(server_addr)) < 0) {
        LOGE("Connection failed to %s:%d", m_hostname.c_str(), m_port);
        return false;
    }

    m_connected = true;
    LOGI("Connected to %s:%d", m_hostname.c_str(), m_port);
    return true;
}

bool SocketClient::SendImageDims(int width, int height) {
    if (!m_connected) return false;

    // Envoi de 2 int32 : largeur puis hauteur
    int32_t dims[2] = { (int32_t)width, (int32_t)height };
    return SendAll(reinterpret_cast<uint8_t*>(dims), sizeof(dims));
}

bool SocketClient::SendImage(const cv::Mat& frame) {
    if (!m_connected || frame.empty()) return false;

    // Encodage JPEG. Qualité 95 = quasi sans perte visuelle, taille modérée.
    std::vector<uint8_t> buf;
    std::vector<int> params = { cv::IMWRITE_JPEG_QUALITY, 95 };

    cv::Mat bgr;
    cv::cvtColor(frame, bgr, cv::COLOR_RGBA2BGR);
    if (!cv::imencode(".jpg", bgr, buf, params)) {
        LOGE("Failed to encode image");
        return false;
    }

    // Type 0x01 = JPEG frame
    return SendTypedMessage(0x01, buf.data(), buf.size());
}

bool SocketClient::SendGpsUpdate(double lat, double lon, int64_t ts_ms) {
    if (!m_connected) return false;

    // Format ASCII compact "lat,lon,ts" — facile à parser côté serveur
    char buf[96];
    int n = snprintf(buf, sizeof(buf), "%.7f,%.7f,%lld",
                     lat, lon, (long long)ts_ms);
    if (n <= 0 || n >= (int)sizeof(buf)) return false;

    // Type 0x02 = GPS update
    return SendTypedMessage(0x02, reinterpret_cast<const uint8_t*>(buf),
                            static_cast<size_t>(n));
}

bool SocketClient::SendAudioChunk(const uint8_t* pcm_bytes, size_t length) {
    if (!m_connected || pcm_bytes == nullptr || length == 0) return false;
    // Type 0x03 = audio PCM
    return SendTypedMessage(0x03, pcm_bytes, length);
}

bool SocketClient::SendTypedMessage(uint8_t type, const uint8_t* data, size_t length) {
    if (!m_connected) return false;

    std::lock_guard<std::mutex> lk(m_send_mutex);

    // [type:u8][size:u32 LE][payload]
    if (!SendAll(&type, 1)) return false;
    int32_t size = (int32_t)length;
    if (!SendAll(reinterpret_cast<uint8_t*>(&size), sizeof(size))) return false;
    if (length > 0 && !SendAll(data, length)) return false;
    return true;
}

bool SocketClient::SendAll(const uint8_t* data, size_t length) {
    size_t sent = 0;
    while (sent < length) {
        ssize_t n = send(m_socket_fd, data + sent, length - sent, 0);
        if (n < 0) {
            LOGE("Send error: %s", strerror(errno));
            m_connected = false;
            return false;
        }
        sent += n;
    }
    return true;
}

void SocketClient::Disconnect() {
    if (m_socket_fd >= 0) {
        close(m_socket_fd);
        m_socket_fd = -1;
        m_connected = false;
        LOGI("Disconnected");
    }
}

bool SocketClient::RecvCommand(uint32_t* cmd_out) {
    if (!m_connected || m_socket_fd < 0 || cmd_out == nullptr) return false;

    size_t total = 0;
    while (total < sizeof(uint32_t)) {
        ssize_t n = recv(m_socket_fd,
                         reinterpret_cast<uint8_t*>(cmd_out) + total,
                         sizeof(uint32_t) - total, 0);
        if (n <= 0) {
            // 0 = peer closed, < 0 = error
            m_connected = false;
            return false;
        }
        total += static_cast<size_t>(n);
    }
    return true;
}