//
// FrameStreamer
// ─────────────
// Encapsule l'envoi des frames vers le serveur edge sur un thread dédié.
//
// Principes :
//   • Thread sender séparé → la CameraLoop ne bloque JAMAIS, même si le
//     serveur est down (reconnect()/send() bloquants confinés au thread).
//   • Queue bornée avec drop-oldest → privilégie la fraîcheur, encaisse les
//     pics de latence réseau sans gonfler la mémoire.
//   • Throttling producteur → cap à `target_fps` (camera = 30fps, réseau = 10).
//   • Reconnexion automatique avec backoff exponentiel (500ms → 5s).
//   • API thread-safe (Start/Stop/Enqueue appelables depuis n'importe quel
//     thread).
//
#ifndef PROJETEDGE_FRAME_STREAMER_H
#define PROJETEDGE_FRAME_STREAMER_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <opencv2/core.hpp>

#include "SocketClient.h"

class FrameStreamer {
public:
    /// Callback appelé quand une commande de 4 octets arrive du serveur.
    /// Invoqué dans le thread receveur — l'implémentation doit être rapide
    /// (idéalement déléguer à un autre thread si lourd).
    using CommandHandler = std::function<void(uint32_t)>;

    FrameStreamer() = default;
    ~FrameStreamer();

    FrameStreamer(const FrameStreamer&) = delete;
    FrameStreamer& operator=(const FrameStreamer&) = delete;

    /// Démarre (ou redémarre) le streaming vers host:port à target_fps.
    /// Si on_command est fourni, un thread receveur sera spawné pour lire
    /// les commandes uint32 envoyées par le serveur.
    void Start(const std::string& host, int port, int target_fps,
               CommandHandler on_command = nullptr);

    /// Stoppe le thread sender et libère la socket. Bloque jusqu'à join().
    void Stop();

    /// Ajoute une frame à la queue. Non-bloquant. Thread-safe.
    void Enqueue(const cv::Mat& frame);

    /// Envoie immédiatement une mise à jour GPS au serveur (si connecté).
    void SendGps(double lat, double lon, int64_t ts_ms);

    /// Envoie un chunk audio PCM (16-bit signed LE 16 kHz mono) au serveur.
    /// Non-bloquant côté caller modulo le send TCP (rapide en LAN).
    /// Thread-safe — appelé depuis le thread Java AudioRecord.
    void SendAudio(const uint8_t* pcm_bytes, size_t length);

    bool IsRunning() const { return m_running.load(); }

private:
    static constexpr size_t MAX_QUEUE_SIZE = 3;

    void SenderLoop();
    bool EnsureConnected();
    void ReceiverLoop(SocketClient* client);

    // Config (immuable une fois Start() appelé, jusqu'au prochain Start)
    std::string m_host;
    int         m_port = 0;
    int         m_period_ms = 100;

    // État du thread
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stop{false};
    std::thread       m_thread;

    // Queue
    std::deque<cv::Mat>     m_queue;
    std::mutex              m_queue_mutex;
    std::condition_variable m_queue_cv;

    // Throttling producteur (accessible depuis Enqueue, donc protégé)
    std::mutex                                       m_enqueue_mutex;
    std::chrono::steady_clock::time_point            m_last_enqueue{};

    // Socket (lifecycle géré par le thread sender uniquement).
    // Le thread receveur lit via un pointeur brut passé en argument à son
    // démarrage ; le sender garantit qu'il join le receveur avant de reset().
    std::unique_ptr<SocketClient> m_client;

    // Thread receveur de commandes (optionnel)
    CommandHandler                m_on_command;
    std::thread                   m_receiver_thread;
    std::atomic<bool>             m_receiver_active{false};
};

#endif //PROJETEDGE_FRAME_STREAMER_H
