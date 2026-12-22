#include "../../hyprctlCompat.hpp"
#include "../shared.hpp"
#include "tests.hpp"
#include "build.hpp"

#include <hyprutils/os/FileDescriptor.hpp>
#include <hyprutils/os/Process.hpp>
#include <csignal>
#include <chrono>
#include <functional>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <thread>

struct SFocusStats {
    bool     focused = false, active = false;
    uint32_t enters = 0, leaves = 0, presses = 0, releases = 0;
};

struct SPointerStats {
    bool     focused = false, locked = false;
    uint32_t enters = 0, leaves = 0, motions = 0, unlocked = 0;
};

struct SClipboardStats {
    uint32_t selectionEvents = 0, offerEvents = 0;
};

struct SModStats {
    uint32_t events = 0, group = 0, locked = 0;
};

struct SIdleStats {
    uint32_t idled = 0, resumed = 0;
};

class CFocusClient {
  public:
    CFocusClient(const std::string& appID) {
        int input[2]{}, output[2]{};
        if (pipe(input) != 0 || pipe(output) != 0)
            throw std::runtime_error("focus client pipes failed");

        m_input   = Hyprutils::OS::CFileDescriptor(input[1]);
        m_output  = Hyprutils::OS::CFileDescriptor(output[0]);
        m_process = Hyprutils::Memory::makeShared<Hyprutils::OS::CProcess>(binaryDir + "/keyboard-modifiers", std::vector<std::string>{appID});
        m_process->addEnv("WAYLAND_DISPLAY", WLDISPLAY);
        m_process->setStdinFD(input[0]);
        m_process->setStdoutFD(output[1]);
        const bool STARTED = m_process->runAsync();
        close(input[0]);
        close(output[1]);
        if (!STARTED || receive() != "started\n")
            throw std::runtime_error("focus client failed to start");
    }

    ~CFocusClient() {
        kill(m_process->pid(), SIGTERM);
    }

    std::string selector() {
        return std::format("pid:{}", m_process->pid());
    }

    void focus() {
        if (getFromSocket(std::format("/dispatch hl.dsp.focus({{ window = '{}' }})", selector())) != "ok")
            throw std::runtime_error("focus dispatcher failed");
    }

    void setProp(const std::string& prop, bool value) {
        if (getFromSocket(std::format("/dispatch hl.dsp.window.set_prop({{ window = '{}', prop = '{}', value = '{}' }})", selector(), prop, value ? "on" : "off")) != "ok")
            throw std::runtime_error("focus property failed");
    }

    void moveToWorkspace(const std::string& workspace) {
        if (getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', workspace = '{}', follow = false }})", selector(), workspace)) != "ok")
            throw std::runtime_error("focus client workspace move failed");
    }

    void floating() {
        if (getFromSocket(std::format("/dispatch hl.dsp.window.float({{ window = '{}', action = 'enable' }})", selector())) != "ok")
            throw std::runtime_error("focus client floating failed");
    }

    bool activeWindow() {
        return Tests::getAttribute(getFromSocket("/activewindow"), "pid") == selector().substr(4);
    }

    std::string attribute(const std::string& name) {
        return Tests::getAttribute(getFromSocket("/activewindow"), name);
    }

    bool suspended() {
        if (write(m_input.get(), "suspended\n", 10) != 10)
            throw std::runtime_error("suspend query failed");
        return receive() == "true\n";
    }

    void unmap() {
        if (write(m_input.get(), "unmap\n", 6) != 6 || receive() != "unmapped\n")
            throw std::runtime_error("focus client unmap failed");
    }

    void setTitle(const std::string& title) {
        const auto COMMAND = "title " + title + "\n";
        if (write(m_input.get(), COMMAND.data(), COMMAND.size()) != static_cast<ssize_t>(COMMAND.size()) || receive() != "titled\n")
            throw std::runtime_error("focus client title update failed");
    }

    SFocusStats stats() {
        if (write(m_input.get(), "stats\n", 6) != 6)
            throw std::runtime_error("focus query failed");
        SFocusStats        stats;
        std::istringstream input(receive());
        if (!(input >> std::boolalpha >> stats.focused >> stats.active >> stats.enters >> stats.leaves >> stats.presses >> stats.releases))
            throw std::runtime_error("invalid focus statistics");
        return stats;
    }

    SPointerStats ptrStats() {
        if (write(m_input.get(), "ptrstats\n", 9) != 9)
            throw std::runtime_error("pointer query failed");
        SPointerStats      stats;
        std::istringstream input(receive());
        if (!(input >> std::boolalpha >> stats.focused >> stats.enters >> stats.leaves >> stats.motions >> stats.locked >> stats.unlocked))
            throw std::runtime_error("invalid pointer statistics");
        return stats;
    }

    void lockPointer() {
        if (write(m_input.get(), "lockptr\n", 8) != 8 || receive() != "locked\n")
            throw std::runtime_error("lock pointer failed");
    }

    SClipboardStats clipStats() {
        if (write(m_input.get(), "clipstats\n", 10) != 10)
            throw std::runtime_error("clipboard query failed");
        SClipboardStats    stats;
        std::istringstream input(receive());
        if (!(input >> stats.selectionEvents >> stats.offerEvents))
            throw std::runtime_error("invalid clipboard statistics");
        return stats;
    }

    void copy(const std::string& text) {
        const auto COMMAND = "copy " + text + "\n";
        if (write(m_input.get(), COMMAND.data(), COMMAND.size()) != static_cast<ssize_t>(COMMAND.size()) || receive() != "copied\n")
            throw std::runtime_error("copy failed");
    }

    std::string paste() {
        if (write(m_input.get(), "paste\n", 6) != 6)
            throw std::runtime_error("paste query failed");
        auto out = receive();
        if (!out.empty() && out.back() == '\n')
            out.pop_back();
        return out;
    }

    SModStats modStats() {
        if (write(m_input.get(), "modstats\n", 9) != 9)
            throw std::runtime_error("mod query failed");
        SModStats          stats;
        std::istringstream input(receive());
        if (!(input >> stats.events >> stats.group >> stats.locked))
            throw std::runtime_error("invalid mod statistics");
        return stats;
    }

    void watchIdle(uint32_t ms) {
        const auto COMMAND = std::format("idlewatch {}\n", ms);
        if (write(m_input.get(), COMMAND.data(), COMMAND.size()) != static_cast<ssize_t>(COMMAND.size()) || receive() != "watching\n")
            throw std::runtime_error("idlewatch failed");
    }

    SIdleStats idleStats() {
        if (write(m_input.get(), "idlestats\n", 10) != 10)
            throw std::runtime_error("idle query failed");
        SIdleStats         stats;
        std::istringstream input(receive());
        if (!(input >> stats.idled >> stats.resumed))
            throw std::runtime_error("invalid idle statistics");
        return stats;
    }

    std::string foreignToplevels() {
        if (write(m_input.get(), "foreign\n", 8) != 8)
            throw std::runtime_error("foreign query failed");
        auto out = receive();
        if (!out.empty() && out.back() == '\n')
            out.pop_back();
        return out;
    }

    void setCursorColor(const std::string& hexColor) {
        const auto COMMAND = "setcursor " + hexColor + "\n";
        if (write(m_input.get(), COMMAND.data(), COMMAND.size()) != static_cast<ssize_t>(COMMAND.size()) || receive() != "cursor\n")
            throw std::runtime_error("setcursor failed");
    }

  private:
    std::string receive() {
        pollfd fd{.fd = m_output.get(), .events = POLLIN};
        if (poll(&fd, 1, 3000) != 1 || !(fd.revents & POLLIN))
            throw std::runtime_error("focus client timed out");
        std::array<char, 256> buffer{};
        const auto            COUNT = read(fd.fd, buffer.data(), buffer.size());
        if (COUNT <= 0)
            throw std::runtime_error("focus client disconnected");
        return {buffer.data(), static_cast<size_t>(COUNT)};
    }

    Hyprutils::Memory::CSharedPointer<Hyprutils::OS::CProcess> m_process;
    Hyprutils::OS::CFileDescriptor                             m_input, m_output;
};

static void sendFocusTestKey(uint32_t key, bool pressed) {
    if (getFromSocket(std::format("/eval hl.plugin.test.keybind({}, 0, {})", pressed ? 1 : 0, key)) != "ok")
        throw std::runtime_error("focus test key failed");
}

class CFocusEvents {
  public:
    CFocusEvents() : m_socket(socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) {
        const auto  RUNTIME = getenv("XDG_RUNTIME_DIR");
        const auto  PATH    = std::format("{}/hypr/{}/.socket2.sock", RUNTIME ? RUNTIME : std::format("/run/user/{}", getuid()), HIS);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        if (PATH.size() >= sizeof(address.sun_path))
            throw std::runtime_error("focus event socket path too long");

        std::ranges::copy(PATH, address.sun_path);
        if (connect(m_socket.get(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
            throw std::runtime_error("focus event socket connection failed");
    }

    std::string receive() {
        std::string            events;
        std::array<char, 4096> buffer{};
        pollfd                 fd{.fd = m_socket.get(), .events = POLLIN};
        while (poll(&fd, 1, 100) == 1) {
            const auto COUNT = read(fd.fd, buffer.data(), buffer.size());
            if (COUNT <= 0)
                throw std::runtime_error("focus event socket disconnected");

            events.append(buffer.data(), COUNT);
        }
        return events;
    }

  private:
    Hyprutils::OS::CFileDescriptor m_socket;
};

TEST_CASE(captureHiddenFocusPreservesActiveWindow) {
    CFocusClient browser("public-browser"), hidden("public-private"), other("public-other");
    hidden.setProp("hide_from_screen_share", true);
    browser.focus();
    const auto   HISTORY = browser.attribute("focusHistoryID");
    CFocusEvents events;
    hidden.focus();
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.attribute("focusHistoryID"), HISTORY);
    EXPECT(hidden.stats().focused, true);
    EXPECT(browser.stats().focused, false);
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    EXPECT(hidden.stats().presses, 1U);
    EXPECT(events.receive().contains("activewindow"), false);
    hidden.setTitle("private title");
    EXPECT(browser.attribute("title"), std::string("keyboard-modifiers test client"));
    EXPECT(events.receive().contains("activewindow"), false);
    browser.setTitle("public title");
    EXPECT(browser.attribute("title"), std::string("public title"));
    EXPECT_CONTAINS(events.receive(), "activewindow>>public-browser,public title");
    browser.focus();
    EXPECT(browser.activeWindow(), true);
    EXPECT(events.receive().contains("activewindow"), false);
    other.focus();
    EXPECT(other.activeWindow(), true);
    EXPECT_CONTAINS(events.receive(), "activewindow>>public-other,");
}

TEST_CASE(captureHiddenFocusSurvivesPrivateChainAndUnmap) {
    CFocusClient browser("public-browser"), first("public-first"), second("public-second");
    first.setProp("hide_from_screen_share", true);
    second.setProp("hide_from_screen_share", true);
    browser.focus();
    CFocusEvents events;
    first.focus();
    second.focus();
    EXPECT(browser.activeWindow(), true);
    EXPECT(second.stats().focused, true);
    second.unmap();
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().focused, true);
    EXPECT(events.receive().contains("activewindow"), false);
}

TEST_CASE(captureHiddenFocusReleasedWhenDisabled) {
    CFocusClient browser("public-browser"), hidden("public-private");
    hidden.setProp("hide_from_screen_share", true);
    browser.focus();
    hidden.focus();
    CFocusEvents events;
    hidden.setProp("hide_from_screen_share", false);
    EXPECT(hidden.activeWindow(), true);
    EXPECT_CONTAINS(events.receive(), "activewindow>>public-private,");
}

TEST_CASE(captureHiddenFocusReleasesAfterOriginalCloses) {
    CFocusClient browser("public-browser"), hidden("public-private"), other("public-other");
    hidden.setProp("hide_from_screen_share", true);
    browser.focus();
    hidden.focus();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.close({{ window = '{}' }})", browser.selector())));
    Tests::waitUntilWindowsN(2);
    other.focus();
    EXPECT(other.activeWindow(), true);
    EXPECT(other.stats().focused, true);
}

TEST_CASE(captureHiddenFocusKeepsActiveWindowOnKeyboardLeave) {
    CFocusClient browser("public-browser"), hidden("public-private");
    hidden.setProp("hide_from_screen_share", true);
    browser.focus();
    hidden.focus();
    CFocusEvents events;
    OK(getFromSocket("/eval hl.plugin.test.nullfocus()"));
    EXPECT(browser.activeWindow(), true);
    EXPECT(hidden.stats().focused, false);
    EXPECT(events.receive().contains("activewindow"), false);
}

TEST_CASE(captureHiddenFocusReleasedOnEmptyWorkspace) {
    CFocusClient browser("public-browser"), hidden("public-private");
    hidden.setProp("hide_from_screen_share", true);
    browser.focus();
    hidden.focus();
    CFocusEvents events;
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '3' })"));
    EXPECT(browser.activeWindow() || hidden.activeWindow(), false);
    EXPECT(hidden.stats().focused, false);
    EXPECT_CONTAINS(events.receive(), "activewindow>>,\n");
}

TEST_CASE(captureHiddenFocusReturnsInputOnOriginalClick) {
    CFocusClient browser("public-browser"), hidden("public-private");
    OK(getFromSocket("/eval hl.config({ input = { follow_mouse = 0 } })"));
    browser.focus();
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'set' })"));
    hidden.floating();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 200, y = 200 }})", hidden.selector())));
    hidden.setProp("hide_from_screen_share", true);
    hidden.focus();
    CFocusEvents events;
    EXPECT(hidden.stats().focused, true);
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 10, y = 10 })"));
    OK(getFromSocket("/eval hl.plugin.test.click(272, 1)"));
    OK(getFromSocket("/eval hl.plugin.test.click(272, 0)"));
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().focused, true);
    EXPECT(hidden.stats().focused, false);
    EXPECT(events.receive().contains("activewindow"), false);
}

TEST_CASE(captureHiddenFocusUsesNormalFocusAcrossWorkspaces) {
    CFocusClient browser("public-browser"), hidden("public-private");
    hidden.setProp("hide_from_screen_share", true);
    hidden.moveToWorkspace("2");
    browser.focus();
    hidden.focus();
    EXPECT(hidden.activeWindow(), true);
    EXPECT(hidden.stats().focused, true);
    EXPECT(browser.stats().focused, false);
}

TEST_CASE(privateWindowPreservesPreviousFocus) {
    CFocusClient browser("focus-browser"), hidden("focus-private"), other("focus-other");
    OK(getFromSocket(
        "/eval hl.window_rule({ name = 'focus-private-rule', match = { class = '^focus-private$' }, hide_from_screen_share = true, preserve_previous_focus = true })"));
    browser.focus();
    sendFocusTestKey(38, true);
    const auto BEFORE = browser.stats();
    hidden.focus();
    const auto PRESERVED = browser.stats();
    EXPECT(PRESERVED.focused && PRESERVED.active, true);
    EXPECT(PRESERVED.leaves, BEFORE.leaves);
    EXPECT(PRESERVED.releases, BEFORE.releases + 1);
    EXPECT(hidden.stats().focused, true);
    sendFocusTestKey(38, false);
    sendFocusTestKey(56, true);
    sendFocusTestKey(56, false);
    EXPECT(hidden.stats().presses, 1U);
    EXPECT(browser.stats().presses, BEFORE.presses);
    browser.focus();
    const auto RETURNED = browser.stats();
    EXPECT(RETURNED.focused && RETURNED.active, true);
    EXPECT(RETURNED.enters, BEFORE.enters);
    EXPECT(RETURNED.leaves, BEFORE.leaves);
    EXPECT(hidden.stats().focused, false);
    other.focus();
    EXPECT(browser.stats().focused, false);
    EXPECT(browser.stats().active, false);
}

TEST_CASE(privateFocusReleasedForThirdWindow) {
    CFocusClient browser("focus-browser"), hidden("focus-private"), other("focus-other");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    browser.focus();
    hidden.focus();
    EXPECT(browser.stats().focused, true);
    other.focus();
    EXPECT(browser.stats().focused || browser.stats().active, false);
    EXPECT(hidden.stats().focused || hidden.stats().active, false);
    EXPECT(other.stats().focused && other.stats().active, true);
}

TEST_CASE(privateFocusReleasedWhenDisabled) {
    CFocusClient browser("focus-browser"), hidden("focus-private");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    browser.focus();
    hidden.focus();
    EXPECT(browser.stats().focused, true);
    hidden.setProp("preserve_previous_focus", false);
    EXPECT(browser.stats().focused || browser.stats().active, false);
    EXPECT(hidden.stats().focused && hidden.stats().active, true);
    browser.focus();
    hidden.focus();
    EXPECT(browser.stats().focused, false);
}

TEST_CASE(privateFocusRequiresCaptureHiding) {
    CFocusClient browser("focus-browser"), hidden("focus-private");
    hidden.setProp("preserve_previous_focus", true);
    browser.focus();
    hidden.focus();
    EXPECT(browser.stats().focused, false);
    hidden.setProp("hide_from_screen_share", true);
    browser.focus();
    hidden.focus();
    EXPECT(browser.stats().focused, true);
    hidden.setProp("hide_from_screen_share", false);
    EXPECT(browser.stats().focused || browser.stats().active, false);
}

TEST_CASE(privateFocusReleasedOnNullFocus) {
    CFocusClient browser("focus-browser"), hidden("focus-private");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    browser.focus();
    hidden.focus();
    EXPECT(browser.stats().focused, true);
    OK(getFromSocket("/eval hl.plugin.test.nullfocus()"));
    EXPECT(browser.stats().focused || browser.stats().active, false);
    EXPECT(hidden.stats().focused, false);
    browser.focus();
    EXPECT(browser.stats().focused && browser.stats().active, true);
}

TEST_CASE(privateFocusSurvivesPrivateWindowChain) {
    CFocusClient browser("focus-browser"), first("focus-first"), second("focus-second");
    for (auto client : {std::ref(first), std::ref(second)}) {
        client.get().setProp("hide_from_screen_share", true);
        client.get().setProp("preserve_previous_focus", true);
    }
    browser.focus();
    const auto BEFORE = browser.stats();
    first.focus();
    second.focus();
    EXPECT(first.stats().focused || first.stats().active, false);
    EXPECT(browser.stats().focused && browser.stats().active, true);
    browser.focus();
    EXPECT(browser.stats().enters, BEFORE.enters);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
}

TEST_CASE(privateFocusSurvivesClosingPrivateWindow) {
    CFocusClient browser("focus-browser"), hidden("focus-private");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    browser.focus();
    const auto BEFORE = browser.stats();
    hidden.focus();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.close({{ window = '{}' }})", hidden.selector())));
    for (int i = 0; i < 50 && Tests::windowCount() > 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    browser.focus();
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
}

TEST_CASE(privateFocusSurvivesWorkspaceSwitch) {
    CFocusClient browser("focus-browser"), hidden("focus-private"), other("focus-other");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.moveToWorkspace("2");
    other.moveToWorkspace("3");
    browser.focus();
    const auto BEFORE = browser.stats();
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(browser.suspended(), false);
    EXPECT(hidden.stats().focused, true);
    sendFocusTestKey(56, true);
    sendFocusTestKey(56, false);
    EXPECT(hidden.stats().presses, 1U);
    EXPECT(browser.stats().presses, BEFORE.presses);
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '1' })"));
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().enters, BEFORE.enters);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(browser.suspended(), false);
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '3' })"));
    EXPECT(browser.stats().focused || browser.stats().active, false);
    EXPECT(browser.suspended(), true);
    EXPECT(other.stats().focused && other.stats().active, true);
}

TEST_CASE(privateFocusReleasedOnInvisibleWorkspaceWhenDisabled) {
    CFocusClient browser("focus-browser"), hidden("focus-private");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.moveToWorkspace("2");
    browser.focus();
    const auto BEFORE = browser.stats();
    hidden.focus();
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(browser.suspended(), false);
    hidden.setProp("preserve_previous_focus", false);
    EXPECT(browser.stats().focused || browser.stats().active, false);
    EXPECT(browser.stats().leaves, BEFORE.leaves + 1);
    EXPECT(browser.suspended(), true);
}

TEST_CASE(privateFocusReleasedOnEmptyWorkspace) {
    CFocusClient browser("focus-browser"), hidden("focus-private");
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.moveToWorkspace("2");
    browser.focus();
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    EXPECT(browser.stats().focused, true);
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '3' })"));
    EXPECT(browser.stats().focused || browser.stats().active, false);
    EXPECT(browser.suspended(), true);
    EXPECT(hidden.stats().focused, false);
}

static void prepareGuardedFocus(CFocusClient& browser, CFocusClient& hidden) {
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.floating();
    browser.focus();
    browser.setProp("focus_guard", true);
}

TEST_CASE(guardedPrivateFocusKeepsActiveWindow) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    hidden.focus();
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(hidden.stats().focused, true);
    sendFocusTestKey(56, true);
    sendFocusTestKey(56, false);
    EXPECT(hidden.stats().presses, 1U);
    EXPECT(browser.stats().presses, BEFORE.presses);
    browser.focus();
    EXPECT(hidden.stats().focused, false);
    EXPECT(browser.stats().enters, BEFORE.enters);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    EXPECT(browser.stats().presses, BEFORE.presses + 1);
    browser.setProp("focus_guard", false);
}

TEST_CASE(guardedFocusReturnsInputOnBrowserClick) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    browser.focus();
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'set' })"));
    hidden.floating();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 200, y = 200 }})", hidden.selector())));
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    hidden.focus();
    EXPECT(hidden.stats().focused, true);
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 10, y = 10 })"));
    OK(getFromSocket("/eval hl.plugin.test.click(272, 1)"));
    OK(getFromSocket("/eval hl.plugin.test.click(272, 0)"));
    EXPECT(hidden.stats().focused, false);
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().enters, BEFORE.enters);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    EXPECT(browser.stats().presses, BEFORE.presses + 1);
    browser.setProp("focus_guard", false);
}

TEST_CASE(guardedFocusRejectsOrdinaryAndTiledWindows) {
    CFocusClient browser("guard-browser"), hidden("guard-private"), ordinary("guard-ordinary"), tiled("guard-tiled");
    tiled.setProp("hide_from_screen_share", true);
    tiled.setProp("preserve_previous_focus", true);
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    ordinary.focus();
    tiled.focus();
    OK(getFromSocket("/eval hl.plugin.test.nullfocus()"));
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(ordinary.stats().focused || tiled.stats().focused, false);
    hidden.focus();
    ordinary.focus();
    EXPECT(browser.activeWindow(), true);
    EXPECT(hidden.stats().focused, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    browser.setProp("focus_guard", false);
}

TEST_CASE(guardedFocusLocksWorkspace) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    prepareGuardedFocus(browser, hidden);
    const auto WORKSPACE = browser.attribute("workspace");
    const auto BEFORE    = browser.stats();
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = 'special:guard' })"));
    browser.moveToWorkspace("2");
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.attribute("workspace"), WORKSPACE);
    EXPECT(browser.suspended(), false);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    hidden.moveToWorkspace("2");
    hidden.focus();
    EXPECT(hidden.stats().focused, false);
    EXPECT(browser.activeWindow(), true);
    browser.setProp("focus_guard", false);
    OK(getFromSocket("/dispatch hl.dsp.focus({ workspace = '2' })"));
    EXPECT(hidden.stats().focused, true);
}

TEST_CASE(guardedFocusLocksFullscreen) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    browser.focus();
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'set' })"));
    prepareGuardedFocus(browser, hidden);
    const auto FULLSCREEN = browser.attribute("fullscreen");
    const auto SIZE       = browser.attribute("size");
    EXPECT(FULLSCREEN == "0", false);
    hidden.focus();
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'unset' })"));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.fullscreen({{ mode = 'fullscreen', action = 'set', window = '{}' }})", hidden.selector())));
    browser.floating();
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.attribute("fullscreen"), FULLSCREEN);
    EXPECT(browser.attribute("size"), SIZE);
    EXPECT(browser.stats().focused && browser.stats().active, true);
    browser.setProp("focus_guard", false);
    OK(getFromSocket("/dispatch hl.dsp.window.fullscreen({ mode = 'fullscreen', action = 'unset' })"));
    EXPECT(browser.attribute("fullscreen"), std::string("0"));
}

TEST_CASE(guardedFocusLocksFloatingGeometry) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    browser.floating();
    prepareGuardedFocus(browser, hidden);
    const auto SIZE = browser.attribute("size");
    const auto POS  = browser.attribute("at");
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 400, y = 300 })"));
    OK(getFromSocket("/dispatch hl.dsp.window.move({ x = 100, y = 100 })"));
    EXPECT(browser.attribute("size"), SIZE);
    EXPECT(browser.attribute("at"), POS);
    browser.setProp("focus_guard", false);
    OK(getFromSocket("/dispatch hl.dsp.window.resize({ x = 400, y = 300 })"));
    EXPECT(browser.attribute("size"), std::string("400,300"));
}

TEST_CASE(guardedFocusRestoresInputWhenPrivateDisabled) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    hidden.focus();
    hidden.setProp("hide_from_screen_share", false);
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(hidden.stats().focused, false);
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    EXPECT(browser.stats().presses, BEFORE.presses + 1);
    browser.setProp("focus_guard", false);
}

TEST_CASE(guardedFocusDisablesWithoutLosingBrowserFocus) {
    CFocusClient browser("guard-browser"), hidden("guard-private"), other("guard-other");
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    hidden.focus();
    browser.setProp("focus_guard", false);
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().enters, BEFORE.enters);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(hidden.stats().focused, false);
    other.focus();
    EXPECT(other.activeWindow(), true);
    EXPECT(browser.stats().focused || browser.stats().active, false);
}

TEST_CASE(guardedFocusSurvivesClosingPrivateWindow) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    hidden.focus();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.close({{ window = '{}' }})", hidden.selector())));
    Tests::waitUntilWindowsN(1);
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    EXPECT(browser.stats().presses, BEFORE.presses + 1);
    browser.setProp("focus_guard", false);
}

TEST_CASE(guardedFocusReleasesAfterBrowserCloses) {
    CFocusClient browser("guard-browser"), hidden("guard-private"), other("guard-other");
    prepareGuardedFocus(browser, hidden);
    hidden.focus();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.close({{ window = '{}' }})", browser.selector())));
    Tests::waitUntilWindowsN(2);
    other.focus();
    EXPECT(other.activeWindow(), true);
    EXPECT(other.stats().focused && other.stats().active, true);
}

TEST_CASE(guardedFocusSurvivesUnmappingPrivateWindow) {
    CFocusClient browser("guard-browser"), hidden("guard-private");
    prepareGuardedFocus(browser, hidden);
    const auto BEFORE = browser.stats();
    hidden.focus();
    hidden.unmap();
    EXPECT(browser.activeWindow(), true);
    EXPECT(browser.stats().focused && browser.stats().active, true);
    EXPECT(browser.stats().leaves, BEFORE.leaves);
    EXPECT(hidden.stats().focused, false);
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    EXPECT(browser.stats().presses, BEFORE.presses + 1);
    browser.setProp("focus_guard", false);
}

static std::string activeMonitorName() {
    const auto         OUT = getFromSocket("/monitors");
    std::istringstream ss(OUT);
    std::string        line, current, first;
    while (std::getline(ss, line)) {
        if (line.starts_with("Monitor ")) {
            const auto END = line.find(' ', 8);
            current        = line.substr(8, END == std::string::npos ? std::string::npos : END - 8);
            if (first.empty())
                first = current;
        } else if (line.contains("focused: yes") && !current.empty())
            return current;
    }
    return first.empty() ? "HEADLESS-1" : first;
}

static std::optional<std::string> monitorCursorCheck(const std::string& monitorName) {
    Hyprutils::OS::CProcess process(std::format("{}/toplevel-capture", binaryDir), {"--monitor", monitorName, "--cursor-check"});
    process.addEnv("WAYLAND_DISPLAY", WLDISPLAY);
    if (!process.runSync() || process.exitCode() != 0 || process.stdOut().empty())
        return std::nullopt;
    auto out = process.stdOut();
    if (!out.empty() && out.back() == '\n')
        out.pop_back();
    return out;
}

TEST_CASE(privatePointerPreservesFocusAndConstraint) {
    OK(getFromSocket("/eval hl.config({ animations = { enabled = false }, input = { follow_mouse = 1 } })"));
    CFocusClient browser("ptr-browser"), hidden("ptr-hidden"), other("ptr-other");
    hidden.floating();
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ window = '{}', x = 300, y = 200, exact = true }})", hidden.selector())));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 400, y = 250, exact = true }})", hidden.selector())));
    other.floating();
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ window = '{}', x = 200, y = 150, exact = true }})", other.selector())));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 800, y = 250, exact = true }})", other.selector())));
    browser.focus();
    (void)browser.stats();
    (void)hidden.stats();
    (void)other.stats();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 100, y = 100 })"));
    const auto BEFORE = browser.ptrStats();
    EXPECT(BEFORE.focused, true);
    EXPECT(BEFORE.enters >= 1, true);

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 500, y = 320 })"));
    const auto DURING_BROWSER = browser.ptrStats();
    const auto DURING_HIDDEN  = hidden.ptrStats();
    EXPECT(DURING_HIDDEN.focused, true);
    EXPECT(DURING_BROWSER.focused, true);
    EXPECT(DURING_BROWSER.leaves, BEFORE.leaves);

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 120, y = 120 })"));
    const auto RETURNED = browser.ptrStats();
    EXPECT(RETURNED.focused, true);
    EXPECT(RETURNED.enters, BEFORE.enters);
    EXPECT(RETURNED.leaves, BEFORE.leaves);
    EXPECT(hidden.ptrStats().focused, false);

    // PointerLock constraint stays locked across hidden focus and unlocks when ordinary window takes focus
    browser.lockPointer();
    EXPECT(browser.ptrStats().locked, true);
    hidden.focus();
    EXPECT(browser.ptrStats().locked, true);
    EXPECT(browser.ptrStats().unlocked, 0U);
    other.focus();
    EXPECT(browser.ptrStats().unlocked >= 1, true);

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 850, y = 300 })"));
    const auto LEFT = browser.ptrStats();
    EXPECT(LEFT.focused, false);
    EXPECT(LEFT.leaves, BEFORE.leaves + 1);
}

TEST_CASE(privatePointerSurvivesClosingHiddenWindow) {
    OK(getFromSocket("/eval hl.config({ animations = { enabled = false }, input = { follow_mouse = 1 } })"));
    CFocusClient browser("ptr-close-browser"), hidden("ptr-close-hidden");
    hidden.floating();
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ window = '{}', x = 300, y = 200, exact = true }})", hidden.selector())));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 400, y = 250, exact = true }})", hidden.selector())));
    browser.focus();
    (void)browser.stats();
    (void)hidden.stats();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 100, y = 100 })"));
    const auto BEFORE = browser.ptrStats();
    EXPECT(BEFORE.focused, true);

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 500, y = 320 })"));
    EXPECT(hidden.ptrStats().focused, true);

    OK(getFromSocket(std::format("/dispatch hl.dsp.window.close({{ window = '{}' }})", hidden.selector())));
    Tests::waitUntilWindowsN(1);

    const auto AFTER = browser.ptrStats();
    EXPECT(AFTER.focused, true);
    EXPECT(AFTER.enters, BEFORE.enters);
    EXPECT(AFTER.leaves, BEFORE.leaves);
}

TEST_CASE(privatePointerReleasedWhenRuleDisabled) {
    OK(getFromSocket("/eval hl.config({ animations = { enabled = false }, input = { follow_mouse = 1 } })"));
    CFocusClient browser("ptr-dis-browser"), hidden("ptr-dis-hidden");
    hidden.floating();
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ window = '{}', x = 300, y = 200, exact = true }})", hidden.selector())));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 400, y = 250, exact = true }})", hidden.selector())));
    browser.focus();
    (void)browser.stats();
    (void)hidden.stats();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 100, y = 100 })"));
    const auto BEFORE = browser.ptrStats();
    EXPECT(BEFORE.focused, true);
    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 500, y = 320 })"));
    EXPECT(hidden.ptrStats().focused, true);
    EXPECT(browser.ptrStats().leaves, BEFORE.leaves);

    hidden.setProp("preserve_previous_focus", false);
    const auto AFTER = browser.ptrStats();
    EXPECT(AFTER.focused, false);
    EXPECT(AFTER.leaves, BEFORE.leaves + 1);
}

TEST_CASE(privateFocusPreservesClipboardWithoutChurn) {
    CFocusClient browser("clip-browser"), hidden("clip-hidden");
    browser.focus();
    browser.copy("initial-clip");
    const auto BEFORE = browser.clipStats();

    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.focus();
    EXPECT(hidden.paste(), std::string("initial-clip"));

    browser.focus();
    const auto AFTER_BOUNCE = browser.clipStats();
    EXPECT(AFTER_BOUNCE.selectionEvents, BEFORE.selectionEvents);
    EXPECT(AFTER_BOUNCE.offerEvents, BEFORE.offerEvents);

    hidden.focus();
    hidden.copy("from-hidden");
    browser.focus();
    const auto AFTER_NEW_COPY = browser.clipStats();
    EXPECT(AFTER_NEW_COPY.selectionEvents, BEFORE.selectionEvents + 1);
    EXPECT(browser.paste(), std::string("from-hidden"));
}

TEST_CASE(privateFocusRestoresLayoutAndAvoidsRedundantMods) {
    OK(getFromSocket("/eval hl.config({ input = { kb_layout = 'us,ru' } })"));
    OK(getFromSocket("/switchxkblayout all 0"));

    CFocusClient browser("mod-browser"), hidden("mod-hidden");
    browser.focus();
    const auto BEFORE = browser.modStats();
    EXPECT(BEFORE.group, 0U);

    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.focus();
    OK(getFromSocket("/switchxkblayout all 1"));
    EXPECT(hidden.modStats().group, 1U);

    browser.focus();
    const auto AFTER = browser.modStats();
    EXPECT(AFTER.group, 0U);
    EXPECT(AFTER.events, BEFORE.events);
}

TEST_CASE(privateFocusFiltersIdleNotifyForPreservedClient) {
    CFocusClient browser("idle-browser"), hidden("idle-hidden");
    browser.focus();
    browser.watchIdle(250);

    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    hidden.focus();

    for (int i = 0; i < 6; ++i) {
        sendFocusTestKey(38, true);
        sendFocusTestKey(38, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(70));
    }

    const auto AFTER_HIDDEN_INPUT = browser.idleStats();
    EXPECT(AFTER_HIDDEN_INPUT.idled >= 1, true);

    browser.focus();
    sendFocusTestKey(38, true);
    sendFocusTestKey(38, false);
    const auto AFTER_BROWSER_INPUT = browser.idleStats();
    EXPECT(AFTER_BROWSER_INPUT.resumed >= 1, true);
}

TEST_CASE(hideFromScreenShareHidesFromForeignToplevelsDynamically) {
    CFocusClient browser("ft-browser"), hidden("ft-hidden");
    const auto   INITIAL = browser.foreignToplevels();
    EXPECT(INITIAL.contains("ft-browser"), true);
    EXPECT(INITIAL.contains("ft-hidden"), true);

    hidden.setProp("hide_from_screen_share", true);
    const auto HIDDEN_LIST = browser.foreignToplevels();
    EXPECT(HIDDEN_LIST.contains("ft-browser"), true);
    EXPECT(HIDDEN_LIST.contains("ft-hidden"), false);

    hidden.setProp("hide_from_screen_share", false);
    const auto RESTORED = browser.foreignToplevels();
    EXPECT(RESTORED.contains("ft-browser"), true);
    EXPECT(RESTORED.contains("ft-hidden"), true);
}

TEST_CASE(screenshareFreezesCursorOverHiddenWindow) {
    OK(getFromSocket("/eval hl.config({ animations = { enabled = false }, ecosystem = { enforce_permissions = false }, input = { follow_mouse = 1 }, "
                     "general = { gaps_in = 0, gaps_out = 0, border_size = 0 }, decoration = { rounding = 0, shadow = { enabled = false }, blur = { enabled = false } }, "
                     "misc = { force_default_wallpaper = 0, disable_hyprland_logo = true, disable_splash_rendering = true } })"));
    const auto   MONITOR = activeMonitorName();

    CFocusClient browser("sc-browser"), hidden("sc-hidden");
    hidden.floating();
    hidden.setProp("hide_from_screen_share", true);
    hidden.setProp("preserve_previous_focus", true);
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.resize({{ window = '{}', x = 300, y = 200, exact = true }})", hidden.selector())));
    OK(getFromSocket(std::format("/dispatch hl.dsp.window.move({{ window = '{}', x = 400, y = 250, exact = true }})", hidden.selector())));
    browser.focus();
    (void)browser.stats();
    (void)hidden.stats();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 100, y = 100 })"));
    EXPECT(browser.ptrStats().focused, true);
    browser.setCursorColor("ffff0000");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto BASELINE = monitorCursorCheck(MONITOR);
    ASSERT(BASELINE.has_value(), true);
    EXPECT(*BASELINE, std::string("red=256@100,100 green=0@0,0"));

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 500, y = 320 })"));
    EXPECT(hidden.ptrStats().focused, true);
    hidden.setCursorColor("ff00ff00");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto OVER_HIDDEN = monitorCursorCheck(MONITOR);
    ASSERT(OVER_HIDDEN.has_value(), true);
    EXPECT(*OVER_HIDDEN, std::string("red=256@100,100 green=0@0,0"));

    OK(getFromSocket("/dispatch hl.dsp.cursor.move({ x = 200, y = 150 })"));
    browser.setCursorColor("ffff0000");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    const auto MOVED_BROWSER = monitorCursorCheck(MONITOR);
    ASSERT(MOVED_BROWSER.has_value(), true);
    EXPECT(*MOVED_BROWSER, std::string("red=256@200,150 green=0@0,0"));
}
