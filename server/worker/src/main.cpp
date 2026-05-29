// worker/main.cpp
//
// Rôle : consommer en boucle les frames JPEG depuis la liste Redis "frames"
//        (BRPOP, bloquant), les décoder avec OpenCV, et faire le traitement.
//
// Traitement POC :
//   - décodage JPEG → cv::Mat BGR
//   - log des dimensions toutes les N frames
//   - sauvegarde 1 frame sur SAVE_EVERY_N dans /data/<hostname>_<count>.jpg
//     (sert juste à vérifier que le pipeline marche de bout en bout)
//
// Scaling : lancer plusieurs replicas → Redis distribue automatiquement
//           via BRPOP (un seul worker reçoit chaque frame).

#include <hiredis/hiredis.h>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <unistd.h>     // gethostname

#include <chrono>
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

std::string short_hostname() {
    char buf[64] = {};
    if (gethostname(buf, sizeof(buf) - 1) == 0) return std::string(buf);
    return "worker";
}

// Boucle de reconnexion robuste à Redis.
redisContext* connect_redis(const std::string& host, int port) {
    while (true) {
        timeval tv{5, 0};
        redisContext* ctx = redisConnectWithTimeout(host.c_str(), port, tv);
        if (ctx && !ctx->err) {
            std::cout << "[worker] connected to redis " << host << ":" << port << '\n';
            return ctx;
        }
        std::cerr << "[worker] redis connect failed ("
                  << (ctx ? ctx->errstr : "alloc") << "), retry in 2s\n";
        if (ctx) redisFree(ctx);
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

}  // namespace

int main() {
    const std::string redis_host = env_or("REDIS_HOST", "redis");
    const int redis_port = env_int("REDIS_PORT", 6379);
    const std::string queue_name = env_or("QUEUE_NAME", "frames");
    const int save_every = env_int("SAVE_EVERY_N", 50);
    const std::string host = short_hostname();

    std::cout << "[worker " << host << "] starting (queue=" << queue_name
              << ", save_every=" << save_every << ")\n";

    redisContext* ctx = connect_redis(redis_host, redis_port);

    size_t processed = 0;
    auto last_log = std::chrono::steady_clock::now();

    while (true) {
        // BRPOP bloquant avec timeout 5s (sinon le worker ne respire jamais).
        redisReply* r = static_cast<redisReply*>(
            redisCommand(ctx, "BRPOP %s 5", queue_name.c_str()));

        if (!r) {
            std::cerr << "[worker] redis error: " << ctx->errstr << ", reconnecting\n";
            redisFree(ctx);
            ctx = connect_redis(redis_host, redis_port);
            continue;
        }

        // BRPOP renvoie NIL si timeout.
        if (r->type == REDIS_REPLY_NIL) {
            freeReplyObject(r);
            continue;
        }

        // BRPOP renvoie un array : [ key, value ]
        if (r->type != REDIS_REPLY_ARRAY || r->elements != 2) {
            std::cerr << "[worker] unexpected reply type " << r->type << '\n';
            freeReplyObject(r);
            continue;
        }

        redisReply* payload = r->element[1];
        if (payload->type != REDIS_REPLY_STRING) {
            std::cerr << "[worker] payload is not a string\n";
            freeReplyObject(r);
            continue;
        }

        // Décodage JPEG → Mat BGR.
        std::vector<uint8_t> bytes(payload->str, payload->str + payload->len);
        cv::Mat img = cv::imdecode(bytes, cv::IMREAD_COLOR);
        freeReplyObject(r);

        if (img.empty()) {
            std::cerr << "[worker] failed to decode JPEG\n";
            continue;
        }

        ++processed;

        // ─── Traitement OpenCV : à customiser ici plus tard ───
        // Pour l'instant on ne fait que loguer + sauvegarder un échantillon.

        if (save_every > 0 && processed % save_every == 0) {
            std::string path = "/data/" + host + "_" + std::to_string(processed) + ".jpg";
            cv::imwrite(path, img);
            std::cout << "[worker " << host << "] saved sample → " << path << '\n';
        }

        // Log de débit toutes les ~2 secondes.
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - last_log);
        if (elapsed.count() >= 2000) {
            std::cout << "[worker " << host << "] processed=" << processed
                      << " last_size=" << img.cols << "x" << img.rows << '\n';
            last_log = now;
        }
    }
}
