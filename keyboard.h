#ifndef SYNTH_CPP_KEYBOARD_H
#define SYNTH_CPP_KEYBOARD_H

#include <functional>
#include <cctype>

#ifdef _WIN32
#include <windows.h>
#include <unordered_map>
#else
#include <termios.h>
#include <unistd.h>
#include <sys/select.h>
#include <cstdlib>
#include <vector>
#include <string>
#include <dirent.h>
#include <fcntl.h>
#include <cstring>
#include <linux/input.h>
#endif

#ifndef _WIN32
static struct termios g_orig_termios;
static bool g_raw_mode = false;

static void restore_terminal() {
    if (g_raw_mode) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
        g_raw_mode = false;
    }
}

static void enable_raw_mode() {
    if (g_raw_mode) return;
    tcgetattr(STDIN_FILENO, &g_orig_termios);
    std::atexit(restore_terminal);
    struct termios raw = g_orig_termios;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    g_raw_mode = true;
}

static inline int _kbhit() {
    enable_raw_mode();
    struct timeval tv = {0, 0};
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    return select(STDIN_FILENO + 1, &fds, nullptr, nullptr, &tv) > 0;
}

static inline int _getch() {
    enable_raw_mode();
    unsigned char ch = 0;
    read(STDIN_FILENO, &ch, 1);
    return static_cast<int>(ch);
}
#endif

enum class ArrowKey {
    Up,
    Down,
    Left,
    Right
};

struct KeyEvent {
    bool isArrow = false;
    ArrowKey arrow;
    int ch = 0;
    bool isPress = true;
    bool isRelease = false;
};

using KeyboardCallback = std::function<void(const KeyEvent&)>;

#ifdef _WIN32
static inline void poll_windows_keys(const KeyboardCallback& cb) {
    static std::unordered_map<int, bool> key_states;

    auto emit_key = [&](int vk, int ch) {
        const bool pressed = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool prev = key_states[vk];
        if (pressed == prev) return;
        key_states[vk] = pressed;

        KeyEvent ev;
        ev.isArrow = false;
        ev.ch = ch;
        ev.isPress = pressed;
        ev.isRelease = !pressed;
        cb(ev);
    };

    auto emit_arrow = [&](int vk, ArrowKey arrow) {
        const bool pressed = (GetAsyncKeyState(vk) & 0x8000) != 0;
        const bool prev = key_states[vk];
        if (pressed == prev) return;
        key_states[vk] = pressed;
        if (!pressed) return;

        KeyEvent ev;
        ev.isArrow = true;
        ev.arrow = arrow;
        ev.isPress = true;
        ev.isRelease = false;
        cb(ev);
    };

    emit_key('A', 'a');
    emit_key('W', 'w');
    emit_key('S', 's');
    emit_key('E', 'e');
    emit_key('D', 'd');
    emit_key('F', 'f');
    emit_key('T', 't');
    emit_key('G', 'g');
    emit_key('Z', 'z');
    emit_key('H', 'h');
    emit_key('U', 'u');
    emit_key('J', 'j');
    emit_key('K', 'k');
    emit_key('Y', 'y');
    emit_key('X', 'x');

    emit_arrow(VK_UP, ArrowKey::Up);
    emit_arrow(VK_DOWN, ArrowKey::Down);
    emit_arrow(VK_LEFT, ArrowKey::Left);
    emit_arrow(VK_RIGHT, ArrowKey::Right);

    const bool ctrl_down = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool c_down = (GetAsyncKeyState('C') & 0x8000) != 0;
    static bool prev_ctrl_c = false;
    const bool ctrl_c = ctrl_down && c_down;
    if (ctrl_c && !prev_ctrl_c) {
        KeyEvent ev;
        ev.isArrow = false;
        ev.ch = 3;
        ev.isPress = true;
        ev.isRelease = false;
        cb(ev);
    }
    prev_ctrl_c = ctrl_c;
}
#else
static std::vector<int> g_evdev_fds;
static bool g_evdev_scanned = false;
static bool g_ctrl_down = false;

static void close_evdev_fds() {
    for (int fd : g_evdev_fds) {
        if (fd >= 0) close(fd);
    }
    g_evdev_fds.clear();
}

static void ensure_evdev_scanned() {
    if (g_evdev_scanned) return;
    g_evdev_scanned = true;
    std::atexit(close_evdev_fds);

    DIR* dir = opendir("/dev/input");
    if (!dir) return;

    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        if (std::strncmp(ent->d_name, "event", 5) != 0) continue;
        const std::string path = std::string("/dev/input/") + ent->d_name;
        const int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd >= 0) g_evdev_fds.push_back(fd);
    }
    closedir(dir);
}

static inline int evdev_code_to_char(int code) {
    switch (code) {
        case KEY_A: return 'a'; case KEY_W: return 'w'; case KEY_S: return 's';
        case KEY_E: return 'e'; case KEY_D: return 'd'; case KEY_F: return 'f';
        case KEY_T: return 't'; case KEY_G: return 'g'; case KEY_Z: return 'y';
        case KEY_H: return 'h'; case KEY_U: return 'u'; case KEY_J: return 'j';
        case KEY_K: return 'k'; case KEY_Y: return 'z'; case KEY_X: return 'x';
        default: return -1;
    }
}

static inline bool evdev_code_to_arrow(int code, ArrowKey& arrow) {
    switch (code) {
        case KEY_UP: arrow = ArrowKey::Up; return true;
        case KEY_DOWN: arrow = ArrowKey::Down; return true;
        case KEY_LEFT: arrow = ArrowKey::Left; return true;
        case KEY_RIGHT: arrow = ArrowKey::Right; return true;
        default: return false;
    }
}

static inline void poll_linux_evdev(const KeyboardCallback& cb) {
    ensure_evdev_scanned();
    for (int fd : g_evdev_fds) {
        if (fd < 0) continue;
        struct input_event ev{};
        ssize_t n = 0;
        while ((n = read(fd, &ev, sizeof(ev))) == static_cast<ssize_t>(sizeof(ev))) {
            if (ev.type != EV_KEY) continue;
            if (ev.value == 2) continue;

            const bool pressed = (ev.value == 1);
            const bool released = (ev.value == 0);

            if (ev.code == KEY_LEFTCTRL || ev.code == KEY_RIGHTCTRL) {
                g_ctrl_down = pressed;
                continue;
            }

            if (ev.code == KEY_C && pressed && g_ctrl_down) {
                KeyEvent key_ev;
                key_ev.isArrow = false;
                key_ev.ch = 3;
                key_ev.isPress = true;
                key_ev.isRelease = false;
                cb(key_ev);
                continue;
            }

            const int ch = evdev_code_to_char(ev.code);
            if (ch != -1) {
                KeyEvent key_ev;
                key_ev.isArrow = false;
                key_ev.ch = ch;
                key_ev.isPress = pressed;
                key_ev.isRelease = released;
                cb(key_ev);
                continue;
            }

            ArrowKey arrow;
            if (evdev_code_to_arrow(ev.code, arrow) && pressed) {
                KeyEvent key_ev;
                key_ev.isArrow = true;
                key_ev.arrow = arrow;
                key_ev.isPress = true;
                key_ev.isRelease = false;
                cb(key_ev);
            }
        }
    }
}

static inline void poll_linux_keyboard(const KeyboardCallback& cb) {
    static bool first_call = true;
    if (first_call) {
        first_call = false;
        enable_raw_mode();
        ensure_evdev_scanned();
    }

    if (!g_evdev_fds.empty()) {
        poll_linux_evdev(cb);
        return;
    }

    while (_kbhit()) {
        int ch = _getch();

        if (ch == 3) {
            KeyEvent ev;
            ev.isArrow = false;
            ev.ch = 3;
            ev.isPress = true;
            ev.isRelease = false;
            cb(ev);
            continue;
        }

        if (ch == 27) {
            if (!_kbhit()) {
                KeyEvent ev{false, ArrowKey::Up, 27, true, false};
                cb(ev);
                continue;
            }

            int ch1 = _getch();
            if (ch1 == '[' && _kbhit()) {
                int ch2 = _getch();
                KeyEvent ev;
                ev.isArrow = true;
                switch (ch2) {
                    case 'A': ev.arrow = ArrowKey::Up; break;
                    case 'B': ev.arrow = ArrowKey::Down; break;
                    case 'C': ev.arrow = ArrowKey::Right; break;
                    case 'D': ev.arrow = ArrowKey::Left; break;
                    default: continue;
                }
                cb(ev);
                continue;
            }
        }

        KeyEvent ev;
        ev.isArrow = false;
        ev.ch = std::tolower(static_cast<unsigned char>(ch));
        ev.isPress = true;
        ev.isRelease = false;
        cb(ev);
    }
}
#endif

inline void processKeyboard(const KeyboardCallback& cb)
{
#ifdef _WIN32
    poll_windows_keys(cb);
#else
    poll_linux_keyboard(cb);
#endif
}

#endif // SYNTH_CPP_KEYBOARD_H
