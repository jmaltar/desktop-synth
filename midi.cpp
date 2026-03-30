#include "midi.h"

#include <csignal>
#include <ctime>
#include <chrono>
#include <iostream>
#include <string>

namespace midi {
namespace {

volatile bool g_running = true;

void handle_sigint(int) {
    g_running = false;
}

bool is_valid_input_device(int device_id) {
    if (device_id == pmNoDevice) return false;
    const PmDeviceInfo* info = Pm_GetDeviceInfo(device_id);
    return info && info->input;
}

bool is_midi_through_device(int device_id) {
    const PmDeviceInfo* info = Pm_GetDeviceInfo(device_id);
    if (!info || !info->name) return false;
    return std::string(info->name).find("Midi Through") != std::string::npos;
}

int device_priority(int device_id) {
    if (!is_valid_input_device(device_id)) return -1;
    // Ignore virtual "Midi Through" endpoints for connect/disconnect events.
    if (is_midi_through_device(device_id)) return -1;
    return 1;
}

int find_best_input_device() {
    int best = pmNoDevice;
    int best_priority = -1;

    const int def = Pm_GetDefaultInputDeviceID();
    const int def_prio = device_priority(def);
    if (def_prio > best_priority) {
        best = def;
        best_priority = def_prio;
    }

    const int num = Pm_CountDevices();
    for (int i = 0; i < num; ++i) {
        const int prio = device_priority(i);
        if (prio > best_priority) {
            best = i;
            best_priority = prio;
        }
    }
    return best;
}

bool refresh_device_catalog() {
    // PortMidi device enumeration is often static until re-init.
    Pm_Terminate();
    return Pm_Initialize() == pmNoError;
}

std::string device_name(int device_id) {
    const PmDeviceInfo* info = Pm_GetDeviceInfo(device_id);
    if (!info || !info->name) return "unknown";
    return std::string(info->name);
}

PortMidiStream* try_open_any_input(int& opened_device_id) {
    const int dev = find_best_input_device();
    if (dev == pmNoDevice) {
        opened_device_id = pmNoDevice;
        return nullptr;
    }

    PortMidiStream* stream = open_stream(dev);
    if (!stream) {
        opened_device_id = pmNoDevice;
        return nullptr;
    }

    opened_device_id = dev;
    return stream;
}

} // namespace

void init() {
    std::signal(SIGINT, handle_sigint);

    if (Pm_Initialize() != pmNoError) {
        std::cerr << "PortMidi init failed\n";
        std::exit(0);
    }
}

void list_devices() {
    int num = Pm_CountDevices();
    std::cout << "MIDI devices:\n";
    for (int i = 0; i < num; ++i) {
        const PmDeviceInfo* info = Pm_GetDeviceInfo(i);
        std::cout << "  [" << i << "] "
                  << (info->input ? "IN " : "   ")
                  << (info->output ? "OUT" : "   ")
                  << "  interface=" << info->interf
                  << "  name=" << info->name
                  << (Pm_GetDefaultInputDeviceID() == i ? "  (default in)" : "")
                  << (Pm_GetDefaultOutputDeviceID() == i ? "  (default out)" : "")
                  << "\n";
    }
}

PortMidiStream* open_stream(int device_id) {
    PortMidiStream* stream = nullptr;
    const int BUFFER_EVENTS = 256; // how many PmEvent entries PortMidi can queue
    if (Pm_OpenInput(&stream, device_id, nullptr, BUFFER_EVENTS, nullptr, nullptr) != pmNoError) {
        std::cerr << "Failed to open MIDI input device " << device_id << ".\n";
        return nullptr;
    }
    // Optional: filter out active sensing & clock spam (remove if you want everything)
    Pm_SetFilter(stream, PM_FILT_ACTIVE | PM_FILT_CLOCK);

    return stream;
}

void terminate(PortMidiStream* stream) {
    if (stream) Pm_Close(stream);
    Pm_Terminate();
}

void loop(PortMidiStream* stream,
          const std::function<void(const PmEvent&)>& cb,
          const KeyboardCallback& k_cb,
          const std::function<void(int, const std::string&)>& on_disconnect,
          const std::function<void(int, const std::string&)>& on_connect) {
    int active_device_id = pmNoDevice;
    std::string active_device_name = "unknown";
    auto last_device_scan = std::chrono::steady_clock::now();
    bool is_connected = (stream != nullptr);
    bool waiting_notice_printed = false;

    const auto print_waiting_notice = [&]() {
        if (waiting_notice_printed) return;
        std::cout << "No physical MIDI device found (ignoring virtual endpoints like Midi Through). "
                     "Waiting for controller...\n";
        waiting_notice_printed = true;
    };

    const auto notify_connected = [&](int device_id) {
        active_device_id = device_id;
        active_device_name = device_name(active_device_id);
        if (!is_connected && active_device_id != pmNoDevice) {
            if (on_connect) on_connect(active_device_id, active_device_name);
            else {
                std::cout << "MIDI connected: [" << active_device_id << "] \""
                          << active_device_name << "\"" << std::endl;
            }
        }
        is_connected = true;
        waiting_notice_printed = false;
    };

    const auto notify_disconnect = [&](int device_id) {
        if (!is_connected) return;
        std::string disconnected_device_name = active_device_name;
        if (disconnected_device_name == "unknown" || device_id != active_device_id) {
            disconnected_device_name = device_name(device_id);
        }
        is_connected = false;
        if (on_disconnect) on_disconnect(device_id, disconnected_device_name);
        else {
            std::cerr << "MIDI disconnected: [" << device_id << "] \""
                      << disconnected_device_name << "\"\n";
        }
    };

    if (!stream) {
        print_waiting_notice();
    } else {
        active_device_id = find_best_input_device();
        if (active_device_id != pmNoDevice) {
            active_device_name = device_name(active_device_id);
            if (on_connect) on_connect(active_device_id, active_device_name);
            else {
                std::cout << "MIDI connected: [" << active_device_id << "] \""
                          << active_device_name << "\"" << std::endl;
            }
        } else {
            Pm_Close(stream);
            stream = nullptr;
            is_connected = false;
            print_waiting_notice();
        }
    }

    while (g_running) {
        processKeyboard(k_cb);

        auto now = std::chrono::steady_clock::now();
        if (now - last_device_scan >= std::chrono::milliseconds(1000)) {
            last_device_scan = now;

            const int previous_device_id = active_device_id;

            if (stream) {
                Pm_Close(stream);
                stream = nullptr;
            }

            if (!refresh_device_catalog()) {
                std::cerr << "PortMidi re-init failed while scanning devices." << std::endl;
                if (previous_device_id != pmNoDevice) notify_disconnect(previous_device_id);
                active_device_id = pmNoDevice;
                continue;
            }

            const int best = find_best_input_device();
            if (best == pmNoDevice) {
                if (previous_device_id != pmNoDevice) notify_disconnect(previous_device_id);
                active_device_id = pmNoDevice;
                print_waiting_notice();
                continue;
            }

            stream = open_stream(best);
            if (!stream) {
                if (previous_device_id != pmNoDevice) notify_disconnect(previous_device_id);
                active_device_id = pmNoDevice;
                print_waiting_notice();
                continue;
            }

            if (previous_device_id == pmNoDevice) {
                notify_connected(best);
            } else if (best != previous_device_id) {
                notify_disconnect(previous_device_id);
                notify_connected(best);
            } else {
                active_device_id = best;
            }
        }

        if (!stream) {
            struct timespec ts{0, 50'000'000}; // 50 ms
            nanosleep(&ts, nullptr);
            continue;
        }

        PmError poll = Pm_Poll(stream);
        if (poll == TRUE) {
            PmEvent evbuf[64];
            int n = Pm_Read(stream, evbuf, 64);
            if (n > 0) {
                for (int i = 0; i < n; ++i) {
                    if (cb) cb(evbuf[i]);
                }
            } else if (n < 0) {
                const PmError read_err = static_cast<PmError>(n);
                std::cerr << "PortMidi read error: " << Pm_GetErrorText(read_err) << ". Reconnecting...\n";
                notify_disconnect(active_device_id);
                Pm_Close(stream);
                stream = nullptr;
                active_device_id = pmNoDevice;
            }
        } else if (poll < 0) {
            std::cerr << "PortMidi stream error: " << Pm_GetErrorText(poll)
                      << ". Reconnecting...\n";
            notify_disconnect(active_device_id);
            Pm_Close(stream);
            stream = nullptr;
            active_device_id = pmNoDevice;
        }
#ifdef _WIN32
        0; // Sleep(1);
#else
        struct timespec ts{0, 1'000'000}; // 1 ms
        nanosleep(&ts, nullptr);
#endif
    }
}

void log_event(const PmEvent& ev) {
    unsigned int m = ev.message;
    unsigned char st = m & 0xFF;
    unsigned char d1 = (m >> 8) & 0xFF;
    unsigned char d2 = (m >> 16) & 0xFF;
    std::cout << "[" << ev.timestamp << " ms] 0x" << std::hex << static_cast<int>(st)
              << " " << static_cast<int>(d1) << " " << static_cast<int>(d2)
              << std::dec << "\n";
}

PortMidiStream* factory() {
    init();
    int dev = pmNoDevice;
    return try_open_any_input(dev);
}

} // namespace midi
