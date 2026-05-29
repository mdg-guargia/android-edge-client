# ProjetEdge — Serveur OpenCV (Docker Compose)

Reçoit en TCP les frames JPEG streamées par l'app mobile et les distribue à
N workers OpenCV via une queue Redis.

```
[Mobile] ──TCP:5005──► [Gateway] ──LPUSH──► [Redis] ──BRPOP──► [Worker]×N
```

## Pré-requis sur la VM

- Linux (Ubuntu 22.04 recommandé)
- Docker + Docker Compose v2 (`docker compose ...`, pas `docker-compose`)
- Le port **5005** doit être ouvert (firewall / VMware port forward).

## Lancement

Depuis le dossier `server/` (copié sur la VM) :

```bash
# Build des images + lancement
docker compose up --build

# Pour lancer N workers en parallèle :
docker compose up --build --scale worker=4
```

Logs attendus :
```
gateway-1   | [gateway] starting on :5005 (redis=redis:6379, queue=frames)
worker-1    | [worker xxxx] connected to redis redis:6379
worker-1    | [worker xxxx] starting (queue=frames, save_every=50)
```

Quand un client mobile se connecte :
```
gateway-1   | [gateway] client connected: 192.168.1.42
gateway-1   | [gateway] 192.168.1.42 : 30 frames enqueued
worker-1    | [worker xxxx] saved sample → /data/xxxx_50.jpg
```

## Vérification

Les frames échantillons sont sauvées dans `./data/` (mappé sur le host par
le volume du compose). Ouvrir un `.jpg` pour confirmer que la vidéo arrive
bien décodée du téléphone.

## Configuration (variables d'env du compose)

| Variable        | Service | Défaut  | Rôle                                       |
|-----------------|---------|---------|--------------------------------------------|
| `LISTEN_PORT`   | gateway | 5005    | port TCP exposé aux clients                |
| `REDIS_HOST`    | tous    | redis   | hostname du service Redis                  |
| `QUEUE_NAME`    | tous    | frames  | nom de la liste Redis                      |
| `SAVE_EVERY_N`  | worker  | 50      | sauve 1 frame sur N (0 pour désactiver)    |

## Protocole filaire

Sur la même socket TCP, stream continu de :

```
┌─────────────────┬──────────────────────────┐
│ size (uint32 LE)│   JPEG payload (size B)  │
└─────────────────┴──────────────────────────┘
```

⚠️ Pour l'instant la taille est en **host byte order** (little-endian).
Comme ARM Android et x86_64 sont tous les deux LE, ça marche.
Pour rendre cross-platform : passer à `htonl/ntohl` des deux côtés.

## Ajouter du traitement OpenCV

Le worker reçoit déjà des `cv::Mat` BGR décodées. Édite
`worker/src/main.cpp` à l'endroit marqué `── Traitement OpenCV ──` :

```cpp
// Exemple : convertir en gris et sauvegarder
cv::Mat gray;
cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
cv::imwrite("/data/gray_" + std::to_string(processed) + ".jpg", gray);
```

Rebuild : `docker compose up --build worker`.

## Scaling horizontal

```bash
docker compose up -d --scale worker=8
```

Chaque worker fait un `BRPOP` sur la même liste → Redis distribue les frames
en round-robin automatiquement. Si un worker crash, son lock se libère et
les autres continuent.

## Limites connues (POC)

- **Pas d'auth** : n'importe qui sur le réseau peut envoyer des frames.
  Pour la prod : TLS + token côté gateway.
- **Pas de backpressure** : si les workers ne suivent pas, la liste Redis
  grossit indéfiniment. Solution : `LTRIM` périodique ou passer en
  Redis Streams avec `MAXLEN`.
- **Pas de retour vers le client** : boucle ouverte. Si tu veux renvoyer
  des résultats au téléphone, ajouter une socket dédiée ou une réponse
  inline sur la même connexion.
- **1 thread par client gateway** : ok jusqu'à ~quelques centaines.
  Au-delà, passer à `epoll` ou `io_uring`.
