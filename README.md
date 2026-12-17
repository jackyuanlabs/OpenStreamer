# OpenStreamer

Live streaming software: takes a media file or a live source (RTMP, MPEG-TS over UDP/SRT, …),
ingests it, (re)encodes it and sends it out as SRT or RTMP. Streams are configured and
started/stopped from a web UI; each running stream is its own `OpenStreamer.exe` process built
on the ffmpeg libraries.

**Phase 1 (this version):** media file input, stream copy (no re-encode), SRT/RTMP output.

## Screenshots

**My streams:** each stream's state, input and output, with live bitrate, frame rate, uptime
and media time for running streams, and Start/Stop, Logs and Edit controls.

![OpenStreamer Streams page](Streams.png)

## Architecture

```
Browser (React) ─HTTPS REST + WSS─► API Service (Node/TS) ◄─gRPC bidi (mTLS)── Manager (C++) ◄─gRPC bidi, 127.0.0.1── OpenStreamer.exe ×N
                                     auth, tenancy, scheduling        one per worker machine                       libav* (ffmpeg)
                                     SQLite (Kysely)                  heartbeats / TTL / restarts
```

| Component | Folder | What it does |
|---|---|---|
| **API Service** | `api/` | Node/TypeScript (Fastify). Login and sessions, per-user stream configs (SQLite through Kysely, so it can move to PostgreSQL), REST + WebSocket for browsers, and a gRPC gateway the managers connect to. Picks a worker node and allocates SRT listener ports. |
| **Manager Service** | `cpp/manager/` → `OpenStreamerManager.exe` | Thin C++ agent, one per worker machine. Dials out to the API Service (no inbound ports needed on worker machines), spawns and supervises workers, enforces heartbeat TTL / progress-stall watchdogs and restarts hung or crashed workers with backoff. Workers live in a Windows Job Object, so they die with the manager. |
| **Worker** | `cpp/worker/` → `OpenStreamer.exe` | One stream per process: demux → copy → mux with libavformat, `-re` pacing, SRT options (mode, passphrase, key length, stream ID, latency). Sends heartbeats, state, stats and log lines to its manager. |
| **Web UI** | `web/` | React + Vite. Users see and control only their own streams. |
| **Contracts** | `proto/`, `shared/` | gRPC `.proto` files (C++ and TS both use them) and zod schemas shared by API and UI. |
| **ffmpeg** | `third_party/ffmpeg/src` | Vendored copy of the ffmpeg source (see `UPSTREAM.txt`), built with MSVC into `third_party/ffmpeg/install`. |

### Protocols

* **Browser ↔ API Service:** REST/JSON for configuration and start/stop; a WebSocket
  (`/api/events`) pushes state changes, 1 Hz statistics and (on subscription) log lines.
  Session cookie (`HttpOnly`, `SameSite=Strict`, `Secure` over HTTPS) + per-session CSRF token;
  rate-limited login; Argon2id password hashes.
* **API Service ↔ Manager:** `NodeControl.Connect` (`proto/openstreamer/v1/node.proto`), one
  bidirectional stream opened by the manager. Authenticated by a per-node token (plus mutual TLS
  when the API Service is on another machine). The API's database holds the *desired* state; the
  manager reports the *actual* state and the API reconciles on every (re)connect. If the API
  Service is unreachable, workers keep streaming.
* **Manager ↔ Worker:** `WorkerControl.Connect` (`proto/openstreamer/v1/worker.proto`) on
  127.0.0.1. Each worker gets a one-time token through its environment; its configuration (incl.
  the SRT passphrase) is sent only after the token is verified, never on the command line.

### Supervision (heartbeats and TTL)

The worker sends a heartbeat every second. It carries the time of the last packet written by
the pipeline thread, so a hung pipeline is detected even if the heartbeat thread still runs. The
manager kills and replaces a worker when:

* it does not connect within 10 s of being spawned,
* no heartbeat arrives for 5 s (TTL), or
* it is *streaming* but has made no progress for 10 s.

Restarts back off exponentially (1 s → 30 s); after 5 restarts within 2 minutes the stream is
marked **failed**. All thresholds are in `manager.json`. The API Service similarly marks a
manager offline when its node heartbeats stop for 10 s.

### Multi-user isolation

Every stream has an owner. All stream queries reachable from a request are scoped by the
owner id from the session (`api/src/streams/repository.ts`), other users' streams answer
**404**, WebSocket events go only to the owner, and SRT passphrases are encrypted at rest and
never returned. Media files are read from `<mediaRoot>/<username>/` on the worker machine; the
manager re-checks the resolved path (no `..`, no symlink escapes) before starting a worker.

## Building on Windows

Prerequisites: Visual Studio 2026 or its Build Tools (C++ workload), CMake ≥ 4.2, Node.js ≥ 24,
Git, [MSYS2](https://www.msys2.org/) at `C:\msys64` and [vcpkg](https://vcpkg.io).

> vcpkg always compiles with the **newest** Visual Studio installed, and the `windows-msvc`
> preset must use the same toolset (it uses the `Visual Studio 18 2026` generator). If only
> VS 2022 is installed, change the preset's generator to `Visual Studio 17 2022`. A mismatch
> shows up as unresolved `__std_*` symbols at link time.

```powershell
# One-time tools
C:\msys64\usr\bin\bash.exe -lc "pacman -S --noconfirm make nasm diffutils mingw-w64-x86_64-pkgconf"
git clone https://github.com/microsoft/vcpkg D:\Code\vcpkg; D:\Code\vcpkg\bootstrap-vcpkg.bat -disableMetrics
$env:VCPKG_ROOT = 'D:\Code\vcpkg'

# 1. C++ dependencies (libsrt, OpenSSL, x264, gRPC, ...; the first build takes a while)
cd cpp
& $env:VCPKG_ROOT\vcpkg.exe install --triplet x64-windows-static-md --x-install-root=vcpkg_installed
cd ..

# 2. ffmpeg from the vendored source (MSVC, shared DLLs, --enable-libsrt --enable-libx264)
powershell -ExecutionPolicy Bypass -File scripts\build-ffmpeg.ps1
#    To update the vendored source first: scripts\sync-ffmpeg.ps1 -Source D:\Code\ffmpeg

# 3. Worker, manager and tests
cmake --preset windows-msvc -S cpp
cmake --build cpp/build/windows-msvc --config Release
ctest --test-dir cpp/build/windows-msvc -C Release --output-on-failure

# 4. API Service and web UI
npm install
npm run build          # builds web/dist, served by the API Service
npm test               # API tests (tenancy, node protocol, validation)
```

Binaries end up in `cpp/build/windows-msvc/bin/Release/` (`OpenStreamer.exe`,
`OpenStreamerManager.exe` and the ffmpeg DLLs).

## Building on Linux

Coming soon...

## Running locally

```powershell
# API Service
copy api\config\api.example.json api\config\api.json     # set a random node token
npm run create-user -- --username admin --role admin      # prints a generated password
npm start                                                  # http://127.0.0.1:8080

# Manager (same machine for now)
cd cpp\build\windows-msvc\bin\Release
copy manager.example.json manager.json                    # same node token, mediaRoot
.\OpenStreamerManager.exe
```

Put media files in `<mediaRoot>\<username>\` (e.g. `D:\Media\admin\BigBunny_1280x720_5mb.mp4`),
open http://127.0.0.1:8080, add a stream with input `BigBunny_1280x720_5mb.mp4` and output SRT
`srt://0.0.0.0:9000` mode *Listener*, press **Start**, then play it:

```
ffplay srt://127.0.0.1:9000
```

Run exactly one manager per node id. A second `OpenStreamerManager.exe` with the same `nodeId`
refuses to start on the same machine, and the API Service rejects one connecting from another
machine while the first is online ("node id 'node-1' is already connected").

For UI development run `npm run dev:api` and `npm run dev:web` (Vite on :5173, proxied to the API).

A worker can also run without a manager for debugging:
`OpenStreamer.exe --config stream.json` (a `StreamConfig` in protobuf JSON, with an absolute
input path).

## Deploying the API Service on its own machine

* Serve HTTPS (set `http.tls` or put a TLS-terminating reverse proxy in front and set
  `http.trustProxy`), and list the public origin in `allowedOrigins`.
* Expose the node gateway (`nodeGateway.listen`, e.g. `0.0.0.0:50061`) with
  `nodeGateway.tls.enabled` and a `clientCa` for mutual TLS; give each manager its own node id
  and token (`nodeGateway.nodes`) and its client certificate (`api.tls` in `manager.json`).

## Roadmap

Live inputs (RTMP listen, MPEG-TS over UDP/SRT), transcoding (decode → filter → x264 / NVENC /
QSV / AMF + AAC), Linux build and container images (API Deployment + Manager DaemonSet),
PostgreSQL/Redis for several API replicas, rescheduling streams away from offline nodes.

## License

GPL-3.0-or-later (ffmpeg is built with `--enable-gpl` and libx264).
