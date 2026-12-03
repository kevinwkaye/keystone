#pragma once
// The Pi 5's own power button (0.6.18). Linux sees it as a keyboard called "pwr_button" that
// sends KEY_POWER. Keystone reads it itself, so a press shuts the Pi down cleanly with SHUTTING
// DOWN on the floor screen, whatever the Pi's own power-key setting says. keystone-maintain.sh
// also tells systemd-logind to power off on the key, so the button still works if Keystone
// isn't running. Needs the input group (keystone-maintain.sh and install.sh add it).
//
// Holding the button for several seconds is the Pi's own hard power off, which no software
// can stop. Press it again once the Pi is off to start it.

#include <juce_core/juce_core.h>

#if JUCE_LINUX
 #include <fcntl.h>
 #include <linux/input.h>
 #include <unistd.h>
#endif

class PowerKey
{
public:
    ~PowerKey() { close(); }

    // true once for each press of the button
    bool pressed (double now)
    {
       #if JUCE_LINUX
        if (fd < 0)
        {
            if (triedAt >= 0 && now - triedAt < 10.0) return false;   // look again every 10 s
            triedAt = now;
            open();
            if (fd < 0) return false;
        }
        bool hit = false;
        input_event ev {};
        for (;;)
        {
            const auto n = ::read (fd, &ev, sizeof (ev));
            if (n == (ssize_t) sizeof (ev))
            {
                if (ev.type == EV_KEY && ev.code == KEY_POWER && ev.value == 1) hit = true;
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            problem = "Lost the power button";
            close();
            break;
        }
        return hit;
       #else
        juce::ignoreUnused (now);
        return false;
       #endif
    }

    bool available() const { return fd >= 0; }
    juce::String problem;

private:
    int fd = -1;
    double triedAt = -1;

    void open()
    {
       #if JUCE_LINUX
        problem = "No power button found";
        for (const auto& dir : juce::File ("/sys/class/input").findChildFiles (juce::File::findDirectories, false, "event*"))
        {
            if (dir.getChildFile ("device/name").loadFileAsString().trim() != "pwr_button") continue;
            const auto dev = "/dev/input/" + dir.getFileName();
            fd = ::open (dev.toRawUTF8(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
            problem = fd >= 0 ? juce::String() : "Can't read " + dev + " (is Keystone in the input group?)";
            return;
        }
       #endif
    }

    void close()
    {
       #if JUCE_LINUX
        if (fd >= 0) ::close (fd);
       #endif
        fd = -1;
    }
};
