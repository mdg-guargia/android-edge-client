// gateway/main.cpp
//
// Rôle : accepter les connexions TCP des clients mobiles, lire chaque frame
//        ([uint32 size][JPEG bytes]) et la pousser dans une liste Redis
//        que les workers consomment via BRPOP.
//
// Protocole filaire (client → gateway, stream continu sur la même socket) :
//   ┌─────────────────┬──────────────────────────┐
//   │ size (uint32 LE)│   JPEG payload (size B)  │
//   └─────────────────┴──────────────────────────┘
//
// Scaling : un thread par client (simple, suffisant pour POC).
//           Pour > qq centaines de clients, passer à epoll/io_uring.

#include <hiredis/hiredis.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string env_or(const char* key, const std::string& def) {
    const char* v = std::getenv(key);
    return (v && *v) ? std::string(v) : def;
}

int env_int(const char* key, int def) {
    const char* v = std::getenv(key);
    return (v && *v) ? std::atoi(v) : def;
}

// Lit exactement n octets sur la socket, gère les reads partiels.
bool read_exact(int fd, void* buf, size_t n) {
    auto* p = static_cast<uint8_t*>(buf);
    size_t got = 0;
    while (got < n) {
        ssize_t k = ::recv(fd, p + got, n - got, 0);
        if (k <= 0) return false;  // 0 = peer closed, < 0 = error
        got += static_cast<size_t>(k);
    }
    return true;
}

constexpr uint32_t MAX_FRAME_BYTES = 5 * 1024 * 1024;  // 5 MB hard cap

struct RedisConn {
    redisContext* ctx = nullptr;

    bool connect(const std::string& host, int port) {
        timeval tv{2, 0};  // 2s timeout
        ctx = redisConnectWithTimeout(host.c_str(), port, tv);
        if (!ctx || ctx->err) {
            std::cerr << "[gateway] redis connect failed: "
                      << (ctx ? ctx->errstr : "alloc") << '\n';
            return false;
        }
        return true;
    }

    // LPUSH binaire (la clé est ASCII, la valeur est du binaire JPEG).
    bool lpush(const std::string& key, const uint8_t* data, size_t len) {
        redisReply* r = static_cast<redisReply*>(redisCommand(
            ctx, "LPUSH %s %b", key.c_str(), data, len));
        if (!r) {
            std::cerr << "[gateway] LPUSH failed: " << ctx->errstr << '\n';
            return false;
        }
        bool ok = (r->type != REDIS_REPLY_ERROR);
        freeReplyObject(r);
        return ok;
    }

    ~RedisConn() {
        if (ctx) redisFree(ctx);
    }
};

void handle_client(int client_fd, std::string client_ip,
                   std::string redis_host, int redis_port,
                   std::string queue_name) {
    std::cout << "[gateway] client connected: " << client_ip << '\n';

    RedisConn redis;
    if (!redis.connect(redis_host, redis_port)) {
        ::close(client_fd);
        return;
    }

    std::vector<uint8_t> frame_buf;
    frame_buf.reserve(128 * 1024);
    size_t frame_count = 0;

    while (true) {
        uint32_t size_le = 0;
        if (!read_exact(client_fd, &size_le, sizeof(size_le))) {
            break;  // client closed or error
        }
        // Le client envoie en host-byte-order (ARM little-endian).
        // x86_64 server est aussi little-endian → on lit tel quel.
        // Si on passe sur un host big-endian un jour, ajouter le32toh().
        uint32_t size = size_le;

        if (size == 0 || size > MAX_FRAME_BYTES) {
            std::cerr << "[gateway] invalid frame size " << size
                      << " from " << client_ip << ", closing\n";
            break;
        }

        frame_buf.resize(size);
        if (!read_exact(client_fd, frame_buf.data(), size)) {
            std::cerr << "[gateway] short read for frame body\n";
            break;
        }

        if (!redis.lpush(queue_name, frame_buf.data(), size)) {
            std::cerr << "[gateway] failed to enqueue, dropping frame\n";
            continue;
        }

        ++frame_count;
        if (frame_count % 30 == 0) {
            std::cout << "[gateway] " << client_ip
                      << " : " << frame_count << " frames enqueued\n";
        }
    }

    std::cout << "[gateway] client disconnected: " << client_ip
              << " (total frames: " << frame_count << ")\n";
    ::close(client_fd);
}

}  // namespace

int main() {
    const std::string redis_host = env_or("REDIS_HOST", "redis");
    const int redis_port = env_int("REDIS_PORT", 6379);
    const int listen_port = env_int("LISTEN_PORT", 5005);
    const std::string queue_name = env_or("QUEUE_NAME", "frames");

    std::cout << "[gateway] starting on :" << listen_port
              << " (redis=" << redis_host << ":" << redis_port
              << ", queue=" << queue_name << ")\n";

    int srv = ::socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) {
        std::perror("socket");
        return 1;
    }

    int opt = 1;
    ::setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(listen_port));

    if (::bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        std::perror("bind");
        return 1;
    }
    if (::listen(srv, 16) < 0) {
        std::perror("listen");
        return 1;
    }

    while (true) {
        sockaddr_in caddr{};
        socklen_t clen = sizeof(caddr);
        int cfd = ::accept(srv, reinterpret_cast<sockaddr*>(&caddr), &clen);
        if (cfd < 0) {
            std::perror("accept");
            continue;
        }
        char ip[INET_ADDRSTRLEN] = {};
        ::inet_ntop(AF_INET, &caddr.sin_addr, ip, sizeof(ip));

        std::thread(handle_client, cfd, std::string(ip),
                    redis_host, redis_port, queue_name).detach();
    }
}
