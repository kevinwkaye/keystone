#pragma once
// The Pi's two outer watchdogs (0.6.15).
//
// Inside Keystone, the Watchdog thread in Main.cpp already starts Keystone again if the main
// thread stops answering. That can't help if the whole program wedges (the watchdog thread
// stuck too) or if the Pi itself locks up. So, on the Pi:
//   1. systemd: Keystone tells systemd it's alive once a second. If those stop for 30 s,
//      systemd ends Keystone and starts it again. Keystone switches this on itself
//      (WATCHDOG_USEC), so going back to an older version that never says it's alive can't
//      get it killed every 30 s.
//   2. the Pi's hardware watchdog: systemd itself keeps the chip's timer going
//      (pi/keystone-watchdog.conf). If the Pi locks up, the chip reboots it, and Keystone
//      starts by itself again.
// On the laptop this does nothing.

#include <juce_core/juce_core.h>
#include <cstddef>
#include <cstdlib>
#include <cstring>

#if JUCE_LINUX
 #include <sys/socket.h>
 #include <sys/un.h>
 #include <unistd.h>
#endif

class SystemdWatchdog
{
public:
    static constexpr int timeoutSec = 30;

    // Call once at start: asks systemd to watch Keystone. False when not run by systemd.
    bool begin()
    {
        enabled = send ("WATCHDOG_USEC=" + juce::String ((juce::int64) timeoutSec * 1000000) + "\nWATCHDOG=1");
        return enabled;
    }

    // Once a second from the Watchdog thread, only while the main thread is answering.
    void alive() { if (enabled) send ("WATCHDOG=1"); }

    // When Keystone is quitting on purpose, so systemd doesn't wait for the next "alive".
    void stopping() { if (enabled) send ("STOPPING=1"); }

    bool on() const { return enabled; }

    // The hardware watchdog as Linux reports it: "on (14 s)", "off" or "none".
    static juce::String hardwareState()
    {
       #if JUCE_LINUX
        const juce::File dir ("/sys/class/watchdog/watchdog0");
        if (! dir.isDirectory()) return "none";
        const auto state = dir.getChildFile ("state").loadFileAsString().trim();
        const auto secs = dir.getChildFile ("timeout").loadFileAsString().trim();
        if (state == "active") return "on" + (secs.isNotEmpty() ? " (" + secs + " s)" : juce::String());
        return state.isEmpty() ? "unknown" : "off";
       #else
        return "none";
       #endif
    }

private:
    bool enabled = false;

    static bool send (const juce::String& message)
    {
       #if JUCE_LINUX
        const char* path = std::getenv ("NOTIFY_SOCKET");
        if (path == nullptr || path[0] == 0) return false;
        sockaddr_un addr {};
        addr.sun_family = AF_UNIX;
        const size_t len = std::strlen (path);
        if (len >= sizeof (addr.sun_path)) return false;
        std::memcpy (addr.sun_path, path, len);
        if (addr.sun_path[0] == '@') addr.sun_path[0] = 0;   // an abstract socket
        const int fd = ::socket (AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        const auto text = message.toStdString();
        const auto sent = ::sendto (fd, text.data(), text.size(), MSG_NOSIGNAL,
                                    reinterpret_cast<sockaddr*> (&addr),
                                    (socklen_t) (offsetof (sockaddr_un, sun_path) + len));
        ::close (fd);
        return sent == (ssize_t) text.size();
       #else
        juce::ignoreUnused (message);
        return false;
       #endif
    }
};
