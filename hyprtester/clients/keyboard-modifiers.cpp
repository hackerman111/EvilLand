#include <cstring>
#include <sys/poll.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <unistd.h>
#include <print>
#include <format>
#include <string>
#include <fstream>
#include <utility>
#include <algorithm>

#include <wayland-client.h>
#include <wayland.hpp>
#include <xdg-shell.hpp>
#include <ext-idle-notify-v1.hpp>
#include <ext-foreign-toplevel-list-v1.hpp>
#include <wlr-foreign-toplevel-management-unstable-v1.hpp>
#include <pointer-constraints-unstable-v1.hpp>
#include <vector>
#include <unordered_map>

#include <hyprutils/memory/SharedPtr.hpp>
#include <hyprutils/math/Vector2D.hpp>
#include <hyprutils/os/FileDescriptor.hpp>

using Hyprutils::Math::Vector2D;
using namespace Hyprutils::Memory;

struct SForeignHandleWlr {
    CSharedPointer<CCZwlrForeignToplevelHandleV1> handle;
    std::string                                   appID;
    bool                                          closed = false;
};

struct SForeignHandleExt {
    CSharedPointer<CCExtForeignToplevelHandleV1> handle;
    std::string                                  appID;
    bool                                         closed = false;
};

struct SWlState {
    wl_display*                                    display;
    CSharedPointer<CCWlRegistry>                   registry;

    CSharedPointer<CCWlCompositor>                 wlCompositor;
    CSharedPointer<CCWlSeat>                       wlSeat;
    CSharedPointer<CCWlShm>                        wlShm;
    CSharedPointer<CCXdgWmBase>                    xdgShell;
    CSharedPointer<CCWlDataDeviceManager>          dataDeviceMgr;
    CSharedPointer<CCWlDataDevice>                 dataDevice;
    CSharedPointer<CCWlDataSource>                 dataSource;
    CSharedPointer<CCWlDataOffer>                  currentOffer;
    std::vector<CSharedPointer<CCWlDataOffer>>     pendingOffers;
    CSharedPointer<CCExtIdleNotifierV1>            idleNotifier;
    CSharedPointer<CCExtIdleNotificationV1>        idleNotification;
    CSharedPointer<CCZwlrForeignToplevelManagerV1> foreignWlr;
    CSharedPointer<CCExtForeignToplevelListV1>     foreignExt;
    CSharedPointer<CCZwpPointerConstraintsV1>      pointerConstraints;
    CSharedPointer<CCZwpLockedPointerV1>           lockedPointer;
    std::vector<CSharedPointer<SForeignHandleWlr>> wlrHandles;
    std::vector<CSharedPointer<SForeignHandleExt>> extHandles;

    CSharedPointer<CCWlShmPool>                    shmPool;
    CSharedPointer<CCWlBuffer>                     shmBuf;
    int                                            shmFd            = -1;
    size_t                                         shmBufSize       = 0;
    bool                                           xrgb8888_support = false;

    CSharedPointer<CCWlSurface>                    cursorSurf;
    CSharedPointer<CCWlShmPool>                    cursorPool;
    CSharedPointer<CCWlBuffer>                     cursorBuf;
    int                                            cursorFd = -1;

    CSharedPointer<CCWlSurface>                    surf;
    CSharedPointer<CCXdgSurface>                   xdgSurf;
    CSharedPointer<CCXdgToplevel>                  xdgToplevel;
    Vector2D                                       geom = {1280, 720};

    CSharedPointer<CCWlKeyboard>                   keyboard;
    CSharedPointer<CCWlPointer>                    pointer;
    uint32_t                                       lastLocked = 0, lastGroup = 0, modEvents = 0;
    uint32_t                                       lastSeatSerial = 0, lastPtrEnterSerial = 0;
    uint32_t                                       enters = 0, leaves = 0, presses = 0, releases = 0;
    uint32_t                                       ptrEnters = 0, ptrLeaves = 0, ptrMotions = 0, ptrUnlocked = 0;
    uint32_t                                       selectionEvents = 0, offerEvents = 0;
    uint32_t                                       idledCount = 0, resumedCount = 0;
    bool                                           focused = false, active = false, suspended = false;
    bool                                           ptrFocused = false, ptrLocked = false;
    bool                                           unmapped = false;
    std::string                                    copyText;
    std::string                                    appID = "keyboard-modifiers";
};

static std::ofstream logfile;
static bool          debug, started, shouldExit;

template <typename... Args>
static void clientLog(std::format_string<Args...> fmt, Args&&... args) {
    std::string text = std::format(fmt, std::forward<Args>(args)...);
    std::println("{}", text);
    logfile << text << std::endl;
    std::fflush(stdout);
}

template <typename... Args>
static void debugLog(std::format_string<Args...> fmt, Args&&... args) {
    std::string text = std::format(fmt, std::forward<Args>(args)...);
    logfile << text << std::endl;
    if (!debug)
        return;
    std::println("{}", text);
    std::fflush(stdout);
}

static bool bindRegistry(SWlState& state) {
    state.registry = makeShared<CCWlRegistry>((wl_proxy*)wl_display_get_registry(state.display));

    state.registry->setGlobal([&](CCWlRegistry* r, uint32_t id, const char* name, uint32_t version) {
        const std::string NAME = name;
        if (NAME == "wl_compositor") {
            debugLog("  > binding to global: {} (version {}) with id {}", name, version, id);
            state.wlCompositor = makeShared<CCWlCompositor>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &wl_compositor_interface, 6));
        } else if (NAME == "wl_shm") {
            debugLog("  > binding to global: {} (version {}) with id {}", name, version, id);
            state.wlShm = makeShared<CCWlShm>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &wl_shm_interface, 1));
        } else if (NAME == "wl_seat") {
            debugLog("  > binding to global: {} (version {}) with id {}", name, version, id);
            state.wlSeat = makeShared<CCWlSeat>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &wl_seat_interface, 9));
        } else if (NAME == "xdg_wm_base") {
            debugLog("  > binding to global: {} (version {}) with id {}", name, version, id);
            state.xdgShell = makeShared<CCXdgWmBase>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &xdg_wm_base_interface, std::min(version, 6U)));
        } else if (NAME == "wl_data_device_manager") {
            state.dataDeviceMgr = makeShared<CCWlDataDeviceManager>(
                (wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &wl_data_device_manager_interface, std::min(version, 3U)));
        } else if (NAME == "ext_idle_notifier_v1") {
            state.idleNotifier =
                makeShared<CCExtIdleNotifierV1>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &ext_idle_notifier_v1_interface, std::min(version, 2U)));
        } else if (NAME == "zwlr_foreign_toplevel_manager_v1") {
            state.foreignWlr = makeShared<CCZwlrForeignToplevelManagerV1>(
                (wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &zwlr_foreign_toplevel_manager_v1_interface, std::min(version, 3U)));
            state.foreignWlr->setToplevel([&](CCZwlrForeignToplevelManagerV1*, wl_proxy* res) {
                auto h    = makeShared<SForeignHandleWlr>();
                h->handle = makeShared<CCZwlrForeignToplevelHandleV1>(res);
                auto* raw = h.get();
                h->handle->setAppId([raw](CCZwlrForeignToplevelHandleV1*, const char* appId) { raw->appID = appId ? appId : ""; });
                h->handle->setClosed([raw](CCZwlrForeignToplevelHandleV1*) { raw->closed = true; });
                state.wlrHandles.emplace_back(std::move(h));
            });
        } else if (NAME == "ext_foreign_toplevel_list_v1") {
            state.foreignExt = makeShared<CCExtForeignToplevelListV1>(
                (wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &ext_foreign_toplevel_list_v1_interface, std::min(version, 1U)));
            state.foreignExt->setToplevel([&](CCExtForeignToplevelListV1*, wl_proxy* res) {
                auto h    = makeShared<SForeignHandleExt>();
                h->handle = makeShared<CCExtForeignToplevelHandleV1>(res);
                auto* raw = h.get();
                h->handle->setAppId([raw](CCExtForeignToplevelHandleV1*, const char* appId) { raw->appID = appId ? appId : ""; });
                h->handle->setClosed([raw](CCExtForeignToplevelHandleV1*) { raw->closed = true; });
                state.extHandles.emplace_back(std::move(h));
            });
        } else if (NAME == "zwp_pointer_constraints_v1") {
            state.pointerConstraints =
                makeShared<CCZwpPointerConstraintsV1>((wl_proxy*)wl_registry_bind((wl_registry*)state.registry->resource(), id, &zwp_pointer_constraints_v1_interface, 1));
        }
    });
    state.registry->setGlobalRemove([](CCWlRegistry* r, uint32_t id) { debugLog("Global {} removed", id); });

    wl_display_roundtrip(state.display);

    if (!state.wlCompositor || !state.wlShm || !state.wlSeat || !state.xdgShell) {
        clientLog("Failed to get protocols from Hyprland");
        return false;
    }

    return true;
}

static bool createShm(SWlState& state, Vector2D geom) {
    if (!state.xrgb8888_support)
        return false;

    size_t stride = geom.x * 4;
    size_t size   = geom.y * stride;
    if (!state.shmPool) {
        const char* name = "/wl-shm-kb-mods";
        state.shmFd      = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (state.shmFd < 0)
            return false;

        if (shm_unlink(name) < 0 || ftruncate(state.shmFd, size) < 0) {
            close(state.shmFd);
            return false;
        }

        state.shmPool = makeShared<CCWlShmPool>(state.wlShm->sendCreatePool(state.shmFd, size));
        if (!state.shmPool->resource()) {
            close(state.shmFd);
            state.shmFd = -1;
            state.shmPool.reset();
            return false;
        }
        state.shmBufSize = size;
    } else if (size > state.shmBufSize) {
        if (ftruncate(state.shmFd, size) < 0) {
            close(state.shmFd);
            state.shmFd = -1;
            state.shmPool.reset();
            return false;
        }

        state.shmPool->sendResize(size);
        state.shmBufSize = size;
    }

    auto buf = makeShared<CCWlBuffer>(state.shmPool->sendCreateBuffer(0, geom.x, geom.y, stride, WL_SHM_FORMAT_XRGB8888));
    if (!buf->resource())
        return false;

    if (state.shmBuf) {
        state.shmBuf->sendDestroy();
        state.shmBuf.reset();
    }

    state.shmBuf = buf;

    return true;
}

static bool setupToplevel(SWlState& state) {
    state.wlShm->setFormat([&](CCWlShm* p, uint32_t format) {
        if (format == WL_SHM_FORMAT_XRGB8888)
            state.xrgb8888_support = true;
    });

    state.xdgShell->setPing([&](CCXdgWmBase* p, uint32_t serial) { state.xdgShell->sendPong(serial); });

    state.surf = makeShared<CCWlSurface>(state.wlCompositor->sendCreateSurface());
    if (!state.surf->resource())
        return false;

    state.xdgSurf = makeShared<CCXdgSurface>(state.xdgShell->sendGetXdgSurface(state.surf->resource()));
    if (!state.xdgSurf->resource())
        return false;

    state.xdgToplevel = makeShared<CCXdgToplevel>(state.xdgSurf->sendGetToplevel());
    if (!state.xdgToplevel->resource())
        return false;

    state.xdgToplevel->setClose([&](CCXdgToplevel* p) { exit(0); });

    state.xdgToplevel->setConfigure([&](CCXdgToplevel* p, int32_t w, int32_t h, wl_array* arr) {
        state.active      = false;
        state.suspended   = false;
        const auto STATES = static_cast<const uint32_t*>(arr->data);
        for (size_t i = 0; i < arr->size / sizeof(uint32_t); ++i) {
            if (STATES[i] == XDG_TOPLEVEL_STATE_ACTIVATED)
                state.active = true;
            if (STATES[i] == XDG_TOPLEVEL_STATE_SUSPENDED)
                state.suspended = true;
        }
        const Vector2D GEOM = {w > 0 ? w : state.geom.x, h > 0 ? h : state.geom.y};
        if (!state.unmapped && (!state.shmBuf || GEOM != state.geom)) {
            state.geom = GEOM;
            if (!createShm(state, state.geom))
                exit(-1);
        }
    });

    state.xdgSurf->setConfigure([&](CCXdgSurface* p, uint32_t serial) {
        if (!state.shmBuf)
            debugLog("xdgSurf configure but no buf made yet?");

        state.xdgSurf->sendAckConfigure(serial);

        if (!state.unmapped) {
            state.xdgSurf->sendSetWindowGeometry(0, 0, state.geom.x, state.geom.y);
            state.surf->sendAttach(state.shmBuf.get(), 0, 0);
            state.surf->sendCommit();
        }

        if (!started) {
            started = true;
            clientLog("started");
        }
    });

    state.xdgToplevel->sendSetTitle("keyboard-modifiers test client");
    state.xdgToplevel->sendSetAppId(state.appID.c_str());

    state.surf->sendAttach(nullptr, 0, 0);
    state.surf->sendCommit();

    return true;
}

static bool setupSeat(SWlState& state) {
    state.keyboard = makeShared<CCWlKeyboard>(state.wlSeat->sendGetKeyboard());
    if (!state.keyboard->resource())
        return false;

    state.keyboard->setModifiers([&](CCWlKeyboard* p, uint32_t serial, uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
        debugLog("modifiers: depressed={} latched={} locked={} group={}", depressed, latched, locked, group);
        state.lastLocked = locked;
        state.lastGroup  = group;
        ++state.modEvents;
    });

    state.keyboard->setEnter([&](CCWlKeyboard*, uint32_t serial, wl_proxy*, wl_array*) {
        state.lastSeatSerial = serial;
        state.focused        = true;
        ++state.enters;
    });
    state.keyboard->setLeave([&](CCWlKeyboard*, uint32_t, wl_proxy*) {
        state.focused = false;
        ++state.leaves;
    });
    state.keyboard->setKey([&](CCWlKeyboard*, uint32_t serial, uint32_t, uint32_t, uint32_t keyState) {
        state.lastSeatSerial = serial;
        if (keyState == WL_KEYBOARD_KEY_STATE_PRESSED)
            ++state.presses;
        else if (keyState == WL_KEYBOARD_KEY_STATE_RELEASED)
            ++state.releases;
    });

    state.pointer = makeShared<CCWlPointer>(state.wlSeat->sendGetPointer());
    if (state.pointer && state.pointer->resource()) {
        state.pointer->setEnter([&](CCWlPointer*, uint32_t serial, wl_proxy*, wl_fixed_t, wl_fixed_t) {
            state.lastSeatSerial     = serial;
            state.lastPtrEnterSerial = serial;
            state.ptrFocused         = true;
            ++state.ptrEnters;
        });
        state.pointer->setLeave([&](CCWlPointer*, uint32_t, wl_proxy*) {
            state.ptrFocused = false;
            ++state.ptrLeaves;
        });
        state.pointer->setMotion([&](CCWlPointer*, uint32_t, wl_fixed_t, wl_fixed_t) { ++state.ptrMotions; });
        state.pointer->setButton([&](CCWlPointer*, uint32_t serial, uint32_t, uint32_t, uint32_t) { state.lastSeatSerial = serial; });
    }

    if (state.dataDeviceMgr && state.dataDeviceMgr->resource()) {
        state.dataDevice = makeShared<CCWlDataDevice>(state.dataDeviceMgr->sendGetDataDevice(state.wlSeat.get()));
        if (state.dataDevice && state.dataDevice->resource()) {
            state.dataDevice->setDataOffer([&](CCWlDataDevice*, wl_proxy* id) {
                auto offer = makeShared<CCWlDataOffer>(id);
                state.pendingOffers.emplace_back(std::move(offer));
                ++state.offerEvents;
            });
            state.dataDevice->setSelection([&](CCWlDataDevice*, wl_proxy* id) {
                ++state.selectionEvents;
                state.currentOffer.reset();
                if (!id)
                    return;
                for (auto const& o : state.pendingOffers) {
                    if (o && o->resource() == id) {
                        state.currentOffer = o;
                        break;
                    }
                }
            });
        }
    }

    return true;
}

static bool setSolidCursor(SWlState& state, uint32_t color) {
    if (!state.pointer || !state.wlCompositor || !state.wlShm)
        return false;

    const int    W = 16, H = 16;
    const size_t SIZE = W * H * 4;
    if (!state.cursorSurf)
        state.cursorSurf = makeShared<CCWlSurface>(state.wlCompositor->sendCreateSurface());

    if (!state.cursorPool) {
        const std::string NAME = std::format("/wl-shm-cursor-{}", getpid());
        state.cursorFd         = shm_open(NAME.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
        if (state.cursorFd < 0)
            return false;
        shm_unlink(NAME.c_str());
        if (ftruncate(state.cursorFd, SIZE) < 0)
            return false;
        state.cursorPool = makeShared<CCWlShmPool>(state.wlShm->sendCreatePool(state.cursorFd, SIZE));
    }

    auto* mem = static_cast<uint32_t*>(mmap(nullptr, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, state.cursorFd, 0));
    if (mem == MAP_FAILED)
        return false;
    for (int i = 0; i < W * H; ++i) {
        mem[i] = color;
    }
    munmap(mem, SIZE);

    state.cursorBuf = makeShared<CCWlBuffer>(state.cursorPool->sendCreateBuffer(0, W, H, W * 4, WL_SHM_FORMAT_ARGB8888));
    state.cursorSurf->sendAttach(state.cursorBuf.get(), 0, 0);
    state.cursorSurf->sendDamageBuffer(0, 0, W, H);
    state.cursorSurf->sendCommit();
    state.pointer->sendSetCursor(state.lastPtrEnterSerial, state.cursorSurf.get(), 0, 0);
    wl_display_roundtrip(state.display);
    return true;
}

static void parseRequest(SWlState& state, std::string req) {
    if (req.starts_with("get"))
        clientLog("{}", state.lastLocked);
    else if (req.starts_with("stats")) {
        wl_display_roundtrip(state.display);
        clientLog("{} {} {} {} {} {}", state.focused, state.active, state.enters, state.leaves, state.presses, state.releases);
    } else if (req.starts_with("ptrstats")) {
        wl_display_roundtrip(state.display);
        clientLog("{} {} {} {} {} {}", state.ptrFocused, state.ptrEnters, state.ptrLeaves, state.ptrMotions, state.ptrLocked, state.ptrUnlocked);
    } else if (req.starts_with("lockptr")) {
        if (state.pointerConstraints && state.surf && state.pointer) {
            state.lockedPointer = makeShared<CCZwpLockedPointerV1>(
                state.pointerConstraints->sendLockPointer(state.surf->resource(), state.pointer->resource(), nullptr, ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT));
            state.lockedPointer->setLocked([&](CCZwpLockedPointerV1*) { state.ptrLocked = true; });
            state.lockedPointer->setUnlocked([&](CCZwpLockedPointerV1*) {
                state.ptrLocked = false;
                ++state.ptrUnlocked;
            });
            wl_display_roundtrip(state.display);
        }
        clientLog("locked");
    } else if (req.starts_with("clipstats")) {
        wl_display_roundtrip(state.display);
        clientLog("{} {}", state.selectionEvents, state.offerEvents);
    } else if (req.starts_with("copy ")) {
        state.copyText = req.substr(5, req.find('\n') - 5);
        if (state.dataDeviceMgr && state.dataDevice) {
            state.dataSource = makeShared<CCWlDataSource>(state.dataDeviceMgr->sendCreateDataSource());
            state.dataSource->sendOffer("text/plain");
            state.dataSource->setSend([&](CCWlDataSource*, const char*, int32_t fd) {
                (void)write(fd, state.copyText.data(), state.copyText.size());
                close(fd);
            });
            state.dataSource->setCancelled([&](CCWlDataSource*) { state.dataSource.reset(); });
            state.dataDevice->sendSetSelection(state.dataSource.get(), state.lastSeatSerial);
            wl_display_roundtrip(state.display);
        }
        clientLog("copied");
    } else if (req.starts_with("paste")) {
        wl_display_roundtrip(state.display);
        std::string result = "<none>";
        if (state.currentOffer) {
            int fds[2]{-1, -1};
            if (pipe(fds) == 0) {
                state.currentOffer->sendReceive("text/plain", fds[1]);
                close(fds[1]);
                wl_display_flush(state.display);
                pollfd pfd{.fd = fds[0], .events = POLLIN};
                if (poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLIN)) {
                    std::array<char, 256> buf{};
                    const auto            N = read(fds[0], buf.data(), buf.size());
                    if (N > 0)
                        result.assign(buf.data(), static_cast<size_t>(N));
                }
                close(fds[0]);
            }
        }
        clientLog("{}", result);
    } else if (req.starts_with("modstats")) {
        wl_display_roundtrip(state.display);
        clientLog("{} {} {}", state.modEvents, state.lastGroup, state.lastLocked);
    } else if (req.starts_with("idlewatch ")) {
        const auto MS = static_cast<uint32_t>(std::stoul(req.substr(10)));
        if (state.idleNotifier && state.wlSeat) {
            state.idleNotification = makeShared<CCExtIdleNotificationV1>(state.idleNotifier->sendGetIdleNotification(MS, state.wlSeat->resource()));
            state.idleNotification->setIdled([&](CCExtIdleNotificationV1*) { ++state.idledCount; });
            state.idleNotification->setResumed([&](CCExtIdleNotificationV1*) { ++state.resumedCount; });
            wl_display_roundtrip(state.display);
        }
        clientLog("watching");
    } else if (req.starts_with("idlestats")) {
        wl_display_roundtrip(state.display);
        clientLog("{} {}", state.idledCount, state.resumedCount);
    } else if (req.starts_with("foreign")) {
        wl_display_roundtrip(state.display);
        std::string wlrList, extList;
        for (auto const& h : state.wlrHandles) {
            if (h->closed || h->appID.empty())
                continue;
            if (!wlrList.empty())
                wlrList += ',';
            wlrList += h->appID;
        }
        for (auto const& h : state.extHandles) {
            if (h->closed || h->appID.empty())
                continue;
            if (!extList.empty())
                extList += ',';
            extList += h->appID;
        }
        clientLog("wlr:{} ext:{}", wlrList, extList);
    } else if (req.starts_with("setcursor ")) {
        const auto COLOR = static_cast<uint32_t>(std::stoul(req.substr(10), nullptr, 16));
        setSolidCursor(state, COLOR);
        clientLog("cursor");
    } else if (req.starts_with("suspended")) {
        wl_display_roundtrip(state.display);
        clientLog("{}", state.suspended);
    } else if (req.starts_with("unmap")) {
        state.unmapped = true;
        state.surf->sendAttach(nullptr, 0, 0);
        state.surf->sendCommit();
        wl_display_roundtrip(state.display);
        clientLog("unmapped");
    } else if (req.starts_with("title ")) {
        state.xdgToplevel->sendSetTitle(req.substr(6, req.find('\n') - 6).c_str());
        wl_display_roundtrip(state.display);
        clientLog("titled");
    } else if (req.starts_with("exit"))
        shouldExit = true;
}

int main(int argc, char** argv) {
    logfile.open("keyboard-modifiers.txt", std::ios::trunc);

    if (argc == 2 && std::string{argv[1]} == "--debug")
        debug = true;

    SWlState state;
    if (argc == 2 && !debug)
        state.appID = argv[1];

    state.display = wl_display_connect(nullptr);
    if (!state.display) {
        clientLog("Failed to connect to wayland display");
        return -1;
    }

    if (!bindRegistry(state) || !setupSeat(state) || !setupToplevel(state))
        return -1;

    std::array<char, 1024> readBuf;
    readBuf.fill(0);

    wl_display_flush(state.display);

    struct pollfd fds[2] = {{.fd = wl_display_get_fd(state.display), .events = POLLIN | POLLOUT}, {.fd = STDIN_FILENO, .events = POLLIN}};
    while (!shouldExit && poll(fds, 2, 0) != -1) {
        if (fds[0].revents & POLLIN) {
            wl_display_flush(state.display);

            if (wl_display_prepare_read(state.display) == 0) {
                wl_display_read_events(state.display);
                wl_display_dispatch_pending(state.display);
            } else
                wl_display_dispatch(state.display);

            int ret = 0;
            do {
                ret = wl_display_dispatch_pending(state.display);
                wl_display_flush(state.display);
            } while (ret > 0);
        }

        if (fds[1].revents & POLLIN) {
            ssize_t bytesRead = read(fds[1].fd, readBuf.data(), 1023);
            if (bytesRead == -1)
                continue;
            readBuf[bytesRead] = 0;

            parseRequest(state, std::string{readBuf.data()});
        }
    }

    wl_display* display = state.display;
    state               = {};

    wl_display_disconnect(display);
    logfile.flush();
    logfile.close();
    return 0;
}
