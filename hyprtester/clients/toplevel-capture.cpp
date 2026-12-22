#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <fcntl.h>
#include <format>
#include <print>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/poll.h>
#include <unistd.h>
#include <vector>

#include <wayland-client.h>
#include <wayland.hpp>
#include <wlr-foreign-toplevel-management-unstable-v1.hpp>
#include <hyprland-toplevel-export-v1.hpp>
#include <wlr-screencopy-unstable-v1.hpp>

#include <hyprutils/memory/Casts.hpp>
#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/memory/WeakPtr.hpp>

using namespace Hyprutils::Memory;

// ── State ─────────────────────────────────────────────────────────────────────

struct SHandle {
    CSharedPointer<CCZwlrForeignToplevelHandleV1> resource;
    std::string                                   appID;
};

struct SState {
    wl_display*                                       display = nullptr;
    CSharedPointer<CCWlRegistry>                      registry;
    CSharedPointer<CCWlShm>                           shm;
    CSharedPointer<CCZwlrForeignToplevelManagerV1>    toplevelMgr;
    CSharedPointer<CCHyprlandToplevelExportManagerV1> exportMgr;
    CSharedPointer<CCZwlrScreencopyManagerV1>         screencopyMgr;
    std::vector<CSharedPointer<CCWlOutput>>           outputs;
    CSharedPointer<CCWlOutput>                        monitor;
    std::string                                       monitorName;

    std::vector<CSharedPointer<SHandle>>              handles;
    CSharedPointer<CCZwlrForeignToplevelHandleV1>     target;
    std::string                                       targetAppID;

    CSharedPointer<CCHyprlandToplevelExportFrameV1>   frame;
    CSharedPointer<CCZwlrScreencopyFrameV1>           monitorFrame;
    CSharedPointer<CCWlShmPool>                       pool;
    CSharedPointer<CCWlBuffer>                        buffer;
    int                                               bufferFD = -1;

    uint32_t                                          bufferFormat = 0;
    uint32_t                                          bufferWidth  = 0;
    uint32_t                                          bufferHeight = 0;
    uint32_t                                          bufferStride = 0;

    bool                                              overlayCursor = false;
    bool                                              cursorCheck   = false;
    bool                                              frameReceived = false;
    bool                                              shouldExit    = false;
};

static bool createCaptureBuffer(SState&);

// ── Helpers ───────────────────────────────────────────────────────────────────

static bool bindGlobals(SState& state) {
    state.registry = makeShared<CCWlRegistry>(rc<wl_proxy*>(wl_display_get_registry(state.display)));

    state.registry->setGlobal([&state](CCWlRegistry* r, uint32_t name, const char* iface, uint32_t ver) {
        const std::string_view IFACE = iface;

        if (IFACE == "wl_shm") {
            state.shm = makeShared<CCWlShm>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(r->resource()), name, &wl_shm_interface, 1)));

        } else if (IFACE == "zwlr_screencopy_manager_v1") {
            state.screencopyMgr = makeShared<CCZwlrScreencopyManagerV1>(
                rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(r->resource()), name, &zwlr_screencopy_manager_v1_interface, std::min(ver, 3U))));

        } else if (IFACE == "wl_output" && ver >= 4) {
            const auto                     OUTPUT = makeShared<CCWlOutput>(rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(r->resource()), name, &wl_output_interface, 4)));
            const CWeakPointer<CCWlOutput> WEAK   = OUTPUT;
            OUTPUT->setName([&state, WEAK](CCWlOutput*, const char* outputName) {
                if (state.monitorName == outputName)
                    state.monitor = WEAK.lock();
            });
            state.outputs.emplace_back(OUTPUT);

        } else if (IFACE == "zwlr_foreign_toplevel_manager_v1") {
            state.toplevelMgr = makeShared<CCZwlrForeignToplevelManagerV1>(
                rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(r->resource()), name, &zwlr_foreign_toplevel_manager_v1_interface, std::min(ver, 3U))));

            state.toplevelMgr->setToplevel([&state](CCZwlrForeignToplevelManagerV1*, wl_proxy* res) {
                const auto H = makeShared<SHandle>();
                H->resource  = makeShared<CCZwlrForeignToplevelHandleV1>(res);
                auto* h      = H.get();
                H->resource->setAppId([h](CCZwlrForeignToplevelHandleV1*, const char* id) { h->appID = id; });
                H->resource->setDone([&state, h](CCZwlrForeignToplevelHandleV1*) {
                    if (h->appID == state.targetAppID)
                        state.target = h->resource;
                });
                H->resource->setClosed([&state, h](CCZwlrForeignToplevelHandleV1*) {
                    if (state.target == h->resource)
                        state.target.reset();
                });
                state.handles.emplace_back(H);
            });
            state.toplevelMgr->setFinished([](CCZwlrForeignToplevelManagerV1*) {});

        } else if (IFACE == "hyprland_toplevel_export_manager_v1") {
            state.exportMgr = makeShared<CCHyprlandToplevelExportManagerV1>(
                rc<wl_proxy*>(wl_registry_bind(rc<wl_registry*>(r->resource()), name, &hyprland_toplevel_export_manager_v1_interface, std::min(ver, 2U))));
        }
    });
    state.registry->setGlobalRemove([](CCWlRegistry*, uint32_t) {});

    if (wl_display_roundtrip(state.display) < 0)
        return false;

    if (!state.monitorName.empty())
        return state.shm && state.screencopyMgr;
    return state.shm && state.toplevelMgr && state.exportMgr;
}

static bool requestMonitorCapture(SState& state) {
    for (size_t i = 0; i < 3 && !state.monitor; ++i) {
        if (wl_display_roundtrip(state.display) < 0)
            return false;
    }
    if (!state.monitor)
        return false;

    state.monitorFrame = makeShared<CCZwlrScreencopyFrameV1>(state.screencopyMgr->sendCaptureOutput(state.overlayCursor ? 1 : 0, rc<wl_proxy*>(state.monitor->resource())));
    state.monitorFrame->setBuffer([&state](CCZwlrScreencopyFrameV1*, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
        state.bufferFormat = fmt;
        state.bufferWidth  = w;
        state.bufferHeight = h;
        state.bufferStride = stride;
    });
    state.monitorFrame->setReady([&state](CCZwlrScreencopyFrameV1*, uint32_t, uint32_t, uint32_t) {
        state.frameReceived = true;
        state.shouldExit    = true;
    });
    state.monitorFrame->setFailed([&state](CCZwlrScreencopyFrameV1*) { state.shouldExit = true; });
    state.monitorFrame->setFlags([](CCZwlrScreencopyFrameV1*, uint32_t) {});
    state.monitorFrame->setDamage([](CCZwlrScreencopyFrameV1*, uint32_t, uint32_t, uint32_t, uint32_t) {});
    state.monitorFrame->setLinuxDmabuf([](CCZwlrScreencopyFrameV1*, uint32_t, uint32_t, uint32_t) {});
    state.monitorFrame->setBufferDone([&state](CCZwlrScreencopyFrameV1*) {
        if (!createCaptureBuffer(state)) {
            state.shouldExit = true;
            return;
        }
        state.monitorFrame->sendCopy(rc<wl_proxy*>(state.buffer->resource()));
    });
    return true;
}

static bool printMonitorChecksum(const SState& state) {
    const size_t SIZE = sc<size_t>(state.bufferStride) * state.bufferHeight;
    if (state.bufferStride < state.bufferWidth * sizeof(uint32_t))
        return false;

    const auto DATA = mmap(nullptr, SIZE, PROT_READ, MAP_SHARED, state.bufferFD, 0);
    if (DATA == MAP_FAILED)
        return false;

    if (state.cursorCheck) {
        uint32_t redCount = 0, greenCount = 0;
        uint32_t redMinX = UINT32_MAX, redMinY = UINT32_MAX, greenMinX = UINT32_MAX, greenMinY = UINT32_MAX;
        for (uint32_t y = 80; y < state.bufferHeight; ++y) {
            const auto ROW = rc<const uint32_t*>(rc<const uint8_t*>(DATA) + sc<size_t>(y) * state.bufferStride);
            for (uint32_t x = 0; x < state.bufferWidth; ++x) {
                const uint32_t RGB = ROW[x] & 0xFFFFFFU;
                const uint32_t R   = (RGB >> 16) & 0xFFU;
                const uint32_t G   = (RGB >> 8) & 0xFFU;
                const uint32_t B   = RGB & 0xFFU;
                if (R > 200 && G < 50 && B < 50) {
                    ++redCount;
                    redMinX = std::min(redMinX, x);
                    redMinY = std::min(redMinY, y);
                } else if (G > 200 && R < 50 && B < 50) {
                    ++greenCount;
                    greenMinX = std::min(greenMinX, x);
                    greenMinY = std::min(greenMinY, y);
                }
            }
        }
        munmap(DATA, SIZE);
        std::println("red={}@{},{} green={}@{},{}", redCount, redCount ? redMinX : 0U, redCount ? redMinY : 0U, greenCount, greenCount ? greenMinX : 0U,
                     greenCount ? greenMinY : 0U);
        return true;
    }

    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t y = 0; y < state.bufferHeight; ++y) {
        const auto ROW = rc<const uint32_t*>(rc<const uint8_t*>(DATA) + sc<size_t>(y) * state.bufferStride);
        for (uint32_t x = 0; x < state.bufferWidth; ++x) {
            // Ignore alpha and row padding, which XRGB captures do not define.
            hash ^= ROW[x] & 0xFFFFFFU;
            hash *= 1099511628211ULL;
        }
    }
    munmap(DATA, SIZE);
    std::println("{}x{}:{}", state.bufferWidth, state.bufferHeight, hash);
    return true;
}

static bool findTarget(SState& state) {
    for (size_t i = 0; i < 3 && !state.target; ++i) {
        if (wl_display_roundtrip(state.display) < 0)
            return false;
    }
    return !!state.target;
}

static bool createCaptureBuffer(SState& state) {
    const size_t SIZE = sc<size_t>(state.bufferStride) * state.bufferHeight;
    if (SIZE == 0)
        return false;

    const std::string NAME = std::format("/wl-shm-toplevel-capture-{}", getpid());
    const int         FD   = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (FD < 0)
        return false;
    if (shm_unlink(NAME.c_str()) < 0) {
        close(FD);
        return false;
    }
    if (ftruncate(FD, sc<off_t>(SIZE)) < 0) {
        close(FD);
        return false;
    }

    state.bufferFD = FD;
    state.pool     = makeShared<CCWlShmPool>(state.shm->sendCreatePool(FD, sc<int32_t>(SIZE)));
    if (!state.pool || !state.pool->resource())
        return false;

    state.buffer = makeShared<CCWlBuffer>(
        state.pool->sendCreateBuffer(0, sc<int32_t>(state.bufferWidth), sc<int32_t>(state.bufferHeight), sc<int32_t>(state.bufferStride), state.bufferFormat));
    return state.buffer && state.buffer->resource();
}

static bool requestCapture(SState& state) {
    state.frame =
        makeShared<CCHyprlandToplevelExportFrameV1>(state.exportMgr->sendCaptureToplevelWithWlrToplevelHandle(0 /*overlay_cursor*/, rc<wl_proxy*>(state.target->resource())));

    if (!state.frame || !state.frame->resource())
        return false;

    state.frame->setBuffer([&state](CCHyprlandToplevelExportFrameV1*, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
        state.bufferFormat = fmt;
        state.bufferWidth  = w;
        state.bufferHeight = h;
        state.bufferStride = stride;
    });
    state.frame->setDamage([](CCHyprlandToplevelExportFrameV1*, uint32_t, uint32_t, uint32_t, uint32_t) {});
    state.frame->setFlags([](CCHyprlandToplevelExportFrameV1*, uint32_t) {});
    state.frame->setReady([&state](CCHyprlandToplevelExportFrameV1*, uint32_t, uint32_t, uint32_t) {
        state.frameReceived = true;
        state.shouldExit    = true;
    });
    state.frame->setFailed([&state](CCHyprlandToplevelExportFrameV1*) {
        std::println(stderr, "capture failed (server sent 'failed')");
        state.shouldExit = true;
    });
    state.frame->setLinuxDmabuf([](CCHyprlandToplevelExportFrameV1*, uint32_t, uint32_t, uint32_t) {});
    state.frame->setBufferDone([&state](CCHyprlandToplevelExportFrameV1*) {
        if (!createCaptureBuffer(state)) {
            std::println(stderr, "failed to allocate capture buffer");
            state.shouldExit = true;
            return;
        }
        state.frame->sendCopy(rc<wl_proxy*>(state.buffer->resource()), 1 /*ignore_damage*/);
    });

    return true;
}

static bool dispatchUntilDone(SState& state, std::chrono::steady_clock::time_point deadline) {
    while (!state.shouldExit) {
        while (wl_display_prepare_read(state.display) != 0) {
            if (wl_display_dispatch_pending(state.display) < 0)
                return false;
            if (state.shouldExit)
                return true;
        }

        if (wl_display_flush(state.display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(state.display);
            return false;
        }

        const auto NOW = std::chrono::steady_clock::now();
        if (NOW >= deadline) {
            wl_display_cancel_read(state.display);
            return false;
        }

        const auto REMAINING_MS = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - NOW).count();
        pollfd     pfd          = {.fd = wl_display_get_fd(state.display), .events = POLLIN, .revents = 0};
        const int  POLL_RET     = poll(&pfd, 1, sc<int>(REMAINING_MS));

        if (POLL_RET <= 0) {
            wl_display_cancel_read(state.display);
            if (POLL_RET < 0 && errno == EINTR)
                continue;
            return false;
        }

        if (wl_display_read_events(state.display) < 0)
            return false;
        if (wl_display_dispatch_pending(state.display) < 0)
            return false;
    }
    return true;
}

static void disconnect(SState& state) {
    const auto DISPLAY = state.display;
    if (!DISPLAY)
        return;

    state.frame.reset();
    state.monitorFrame.reset();
    state.buffer.reset();
    state.pool.reset();
    state.target.reset();
    state.handles.clear();
    state.toplevelMgr.reset();
    state.exportMgr.reset();
    state.screencopyMgr.reset();
    state.monitor.reset();
    state.outputs.clear();
    state.shm.reset();
    state.registry.reset();

    if (state.bufferFD >= 0)
        close(state.bufferFD);

    state.display = nullptr;
    wl_display_flush(DISPLAY);
    wl_display_disconnect(DISPLAY);
}

int main(int argc, char** argv) {
    const bool MONITOR_CAPTURE = (argc == 3 || (argc == 4 && (std::string_view{argv[3]} == "--overlay-cursor" || std::string_view{argv[3]} == "--cursor-check"))) &&
        std::string_view{argv[1]} == "--monitor";
    if (argc != 2 && !MONITOR_CAPTURE) {
        std::println(stderr, "usage: toplevel-capture <app-id> | --monitor <output-name> [--overlay-cursor|--cursor-check]");
        return 1;
    }

    SState state;
    if (MONITOR_CAPTURE) {
        state.monitorName   = argv[2];
        state.overlayCursor = argc == 4;
        state.cursorCheck   = argc == 4 && std::string_view{argv[3]} == "--cursor-check";
    } else
        state.targetAppID = argv[1];
    state.display = wl_display_connect(nullptr);
    if (!state.display) {
        std::println(stderr, "failed to connect to Wayland display");
        return 1;
    }

    if (!bindGlobals(state)) {
        std::println(stderr, "wl_shm, zwlr_foreign_toplevel_manager_v1, or hyprland_toplevel_export_manager_v1 unavailable");
        disconnect(state);
        return 1;
    }

    if (!MONITOR_CAPTURE && !findTarget(state)) {
        std::println(stderr, "no foreign toplevel found for app ID '{}'", state.targetAppID);
        disconnect(state);
        return 1;
    }

    if (MONITOR_CAPTURE ? !requestMonitorCapture(state) : !requestCapture(state)) {
        std::println(stderr, "failed to request toplevel capture");
        disconnect(state);
        return 1;
    }

    const auto DEADLINE = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    dispatchUntilDone(state, DEADLINE);

    if (!state.frameReceived)
        std::println(stderr, "did not receive a captured frame");

    const bool RESULT = state.frameReceived && (!MONITOR_CAPTURE || printMonitorChecksum(state));
    disconnect(state);
    return RESULT ? 0 : 1;
}
