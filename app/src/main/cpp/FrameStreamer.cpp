#include "FrameStreamer.h"

#include <algorithm>

#include "Util.h"

using namespace std::chrono;

FrameStreamer::~FrameStreamer() {
    Stop();
}

void FrameStreamer::Start(const std::string& host, int port, int target_fps,
                          CommandHandler on_command) {
    // Arrête une éventuelle session précédente proprement.
    Stop();

    if (host.empty() || port <= 0) {
        LOGI("FrameStreamer: streaming disabled (host=%s port=%d)",
             host.c_str(), port);
        return;
    }

    m_host       = host;
    m_port       = port;
    m_period_ms  = (target_fps > 0) ? (1000 / target_fps) : 100;
    m_on_command = std::move(on_command);

    m_stop.store(false);
    m_running.store(true);
    m_thread = std::thread(&FrameStreamer::SenderLoop, this);

    LOGI("FrameStreamer: started (target %s:%d, %d fps, cmd=%s)",
         m_host.c_str(), m_port, target_fps, m_on_command ? "yes" : "no");
}

void FrameStreamer::Stop() {
    if (!m_thread.joinable()) return;

    m_stop.store(true);
    m_queue_cv.notify_all();

    // Force la fermeture de la socket pour réveiller un recv() bloqué
    // dans le thread receveur (sinon il attend éternellement).
    if (m_client) m_client->Disconnect();

    m_thread.join();
    m_running.store(false);

    // SenderLoop a déjà joiné le receveur avant de sortir, mais par sécurité :
    if (m_receiver_thread.joinable()) {
        m_receiver_thread.join();
    }
    m_receiver_active.store(false);

    {
        std::lock_guard<std::mutex> lk(m_queue_mutex);
        m_queue.clear();
    }
    m_client.reset();

    LOGI("FrameStreamer: stopped");
}

void FrameStreamer::Enqueue(const cv::Mat& frame) {
    if (!m_running.load() || frame.empty()) return;

    // ── Throttling producteur ──
    // On limite la cadence d'entrée pour ne pas saturer la queue et économiser
    // les clone() — le clone coûte ~3ms sur une frame 640x480.
    {
        std::lock_guard<std::mutex> lk(m_enqueue_mutex);
        auto now = steady_clock::now();
        auto since = duration_cast<milliseconds>(now - m_last_enqueue).count();
        if (since < m_period_ms) {
            return;  // trop tôt, skip
        }
        m_last_enqueue = now;
    }

    // ── Push avec drop-oldest si saturé ──
    {
        std::lock_guard<std::mutex> lk(m_queue_mutex);
        if (m_queue.size() >= MAX_QUEUE_SIZE) {
            m_queue.pop_front();  // privilégie la fraîcheur
        }
        // clone() : le buffer source (ANativeWindow_Buffer.bits) sera unlock
        // dès le retour de Enqueue → on doit copier les pixels.
        m_queue.push_back(frame.clone());
    }
    m_queue_cv.notify_one();
}

void FrameStreamer::SendGps(double lat, double lon, int64_t ts_ms) {
    if (!m_running.load()) return;
    SocketClient* client = m_client.get();
    if (client == nullptr || !client->IsConnected()) return;
    client->SendGpsUpdate(lat, lon, ts_ms);
}

void FrameStreamer::SendAudio(const uint8_t* pcm_bytes, size_t length) {
    if (!m_running.load() || pcm_bytes == nullptr || length == 0) return;
    SocketClient* client = m_client.get();
    if (client == nullptr || !client->IsConnected()) return;
    // Pas de queue : on push directement. Si le réseau ralentit, le thread
    // Java AudioRecord absorbera (il a son propre buffer interne). En pratique
    // 6 KB de PCM ne saturent jamais une TCP locale.
    client->SendAudioChunk(pcm_bytes, length);
}

bool FrameStreamer::EnsureConnected() {
    if (m_client && m_client->IsConnected()) return true;

    m_client = std::make_unique<SocketClient>(m_host.c_str(), m_port);
    if (!m_client->ConnectToServer()) {
        m_client.reset();
        return false;
    }
    return true;
}

void FrameStreamer::SenderLoop() {
    // Backoff exponentiel pour la reconnexion (500ms → 1s → 2s → 4s → 5s max).
    auto backoff = milliseconds(500);
    constexpr auto backoff_max = milliseconds(5000);

    while (!m_stop.load()) {
        // ── 1. S'assurer d'être connecté ──
        if (!EnsureConnected()) {
            LOGE("FrameStreamer: connect failed, retry in %lld ms",
                 (long long) backoff.count());
            std::unique_lock<std::mutex> lk(m_queue_mutex);
            m_queue_cv.wait_for(lk, backoff, [this] { return m_stop.load(); });
            backoff = std::min(backoff * 2, backoff_max);
            continue;
        }
        backoff = milliseconds(500);

        // ── 1bis. Spawn receveur de commandes si pas déjà fait ──
        // On le démarre une fois la connexion établie. Le receveur tient un
        // pointeur brut stable sur m_client.get() : on s'engage à le join
        // AVANT de m_client.reset() (cf. plus bas) pour éviter tout UAF.
        if (m_on_command && !m_receiver_active.load()) {
            m_receiver_active.store(true);
            m_receiver_thread = std::thread(&FrameStreamer::ReceiverLoop,
                                            this, m_client.get());
        }

        // ── 2. Récupérer une frame ──
        cv::Mat frame;
        {
            std::unique_lock<std::mutex> lk(m_queue_mutex);
            m_queue_cv.wait_for(lk, milliseconds(500), [this] {
                return !m_queue.empty() || m_stop.load();
            });
            if (m_stop.load()) break;
            if (m_queue.empty()) continue;

            frame = std::move(m_queue.front());
            m_queue.pop_front();
        }

        // ── 3. Envoyer ──
        if (!m_client->SendImage(frame)) {
            LOGE("FrameStreamer: SendImage failed, will reconnect");

            // Ferme la socket pour réveiller le recv() du receveur
            m_client->Disconnect();

            // Join le receveur AVANT de reset le client (sinon UAF)
            if (m_receiver_thread.joinable()) {
                m_receiver_thread.join();
            }
            m_receiver_active.store(false);

            m_client.reset();
            // La boucle reprendra à EnsureConnected().
        }
    }

    // Shutdown propre
    if (m_client) m_client->Disconnect();
    if (m_receiver_thread.joinable()) {
        m_receiver_thread.join();
    }
    m_receiver_active.store(false);

    if (m_client) m_client.reset();
}

void FrameStreamer::ReceiverLoop(SocketClient* client) {
    // Note : `client` est garanti valide pour toute la durée de cette fonction
    // par le contrat avec SenderLoop (qui join AVANT de reset).
    LOGI("FrameStreamer: receiver started");

    while (!m_stop.load() && m_receiver_active.load()) {
        uint32_t cmd = 0;
        if (!client->RecvCommand(&cmd)) {
            // Socket fermée ou erreur → on sort. SenderLoop verra plus tard
            // que IsConnected() est false et se chargera du reset.
            break;
        }

        LOGI("FrameStreamer: command received: %u", cmd);
        if (m_on_command) {
            try {
                m_on_command(cmd);
            } catch (...) {
                LOGE("FrameStreamer: command handler threw");
            }
        }
    }

    LOGI("FrameStreamer: receiver stopped");
}
