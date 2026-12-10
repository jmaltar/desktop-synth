// The terminal: raw input (keys with press and release where the terminal
// reports them, mouse), and a canvas of colored cells that is written to the
// screen row by row, only where it changed.
#ifndef SYNTH_TUI_TERM_H
#define SYNTH_TUI_TERM_H

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <poll.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace term {

struct Rgb {
    uint8_t r{}, g{}, b{};
    bool operator==(const Rgb&) const = default;
};

inline Rgb mix(Rgb a, Rgb b, float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const auto channel = [t](uint8_t x, uint8_t y) { return static_cast<uint8_t>(x + (y - x) * t + 0.5f); };
    return {channel(a.r, b.r), channel(a.g, b.g), channel(a.b, b.b)};
}

// Color along a list of stops, t in [0, 1].
inline Rgb gradient(const Rgb* stops, int n, float t) {
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const float position{t * static_cast<float>(n - 1)};
    const int i{position >= static_cast<float>(n - 1) ? n - 2 : static_cast<int>(position)};
    return mix(stops[i], stops[i + 1], position - static_cast<float>(i));
}

struct Event {
    enum Type { key, mouse } type{key};

    // Keys.
    enum Code { character, up, down, left, right, enter, escape, tab, backspace, page_up, page_down, home, end, del, other };
    enum Action { press, repeat, release };
    Code code{other};
    char32_t ch{0};             // for `character`: the character that the key produces
    char32_t base{0};           // the key without modifiers, also known when the key is released
    Action action{press};
    bool shift{false}, alt{false}, ctrl{false};

    // Mouse, cell coordinates from 0.
    enum Button { left_button, middle_button, right_button, wheel_up, wheel_down, no_button };
    Button button{no_button};
    bool motion{false};
    int x{0}, y{0};
};

inline std::atomic<bool> resized{true};
inline std::atomic<bool> terminated{false};

class Terminal {
public:
    int cols{80}, rows{24};
    bool truecolor{true};
    bool key_releases{false};       // the terminal reports when a key is released

    bool start() {
        if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
            return false;
        tcgetattr(STDIN_FILENO, &saved_);
        termios raw{saved_};
        raw.c_iflag &= ~static_cast<tcflag_t>(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
        raw.c_lflag &= ~static_cast<tcflag_t>(ECHO | ICANON | IEXTEN | ISIG);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &raw);
        started_ = true;

        const char* colorterm{std::getenv("COLORTERM")};
        truecolor = colorterm && (std::strstr(colorterm, "truecolor") || std::strstr(colorterm, "24bit"));

        std::signal(SIGWINCH, [](int) { resized.store(true); });
        for (int s : {SIGTERM, SIGHUP, SIGINT})
            std::signal(s, [](int) { terminated.store(true); });

        // Does the terminal report key releases (the keyboard protocol of
        // kitty)? It answers the first question only if it does, and the
        // second one always.
        put("\x1b[?u\x1b[c");
        const auto deadline{std::chrono::steady_clock::now() + std::chrono::milliseconds(400)};
        bool answered{false};
        while (!answered && std::chrono::steady_clock::now() < deadline) {
            for (const Event& e : read(20))
                (void)e;
            answered = device_attributes_seen_;
        }

        put("\x1b[?1049h\x1b[?25l\x1b[?1000h\x1b[?1002h\x1b[?1006h");   // other screen, no cursor, mouse
        report_releases(true);
        update_size();
        return true;
    }

    void stop() {
        if (!started_)
            return;
        report_releases(false);
        put("\x1b[?1006l\x1b[?1002l\x1b[?1000l\x1b[0m\x1b[?25h\x1b[?1049l");
        tcsetattr(STDIN_FILENO, TCSANOW, &saved_);
        started_ = false;
    }

    // While text is typed, the keys arrive as ordinary characters; while notes
    // are played, every key arrives with its press and its release.
    void report_releases(bool on) {
        if (!key_releases || on == reporting_)
            return;
        put(on ? "\x1b[>27u" : "\x1b[<u");      // all keys as sequences, with press, release and text
        reporting_ = on;
    }

    void update_size() {
        winsize size{};
        if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col > 0 && size.ws_row > 0) {
            cols = size.ws_col;
            rows = size.ws_row;
        }
    }

    void put(std::string_view text) {
        std::size_t done{0};
        while (done < text.size()) {
            const ssize_t n{::write(STDOUT_FILENO, text.data() + done, text.size() - done)};
            if (n > 0) {
                done += static_cast<std::size_t>(n);
            } else if (n < 0 && errno != EINTR && errno != EAGAIN) {
                break;
            } else if (n < 0 && errno == EAGAIN) {
                pollfd wait{STDOUT_FILENO, POLLOUT, 0};
                poll(&wait, 1, 50);
            }
        }
    }

    // Waits up to timeout_ms for input and returns the events that are complete.
    std::vector<Event> read(int timeout_ms) {
        std::vector<Event> events;
        pollfd wait{STDIN_FILENO, POLLIN, 0};
        if (poll(&wait, 1, timeout_ms) > 0) {
            char chunk[1024];
            const ssize_t n{::read(STDIN_FILENO, chunk, sizeof chunk)};
            if (n > 0)
                input_.append(chunk, static_cast<std::size_t>(n));
            else if (n == 0)
                terminated.store(true);         // the terminal is gone
        }
        parse(events);
        return events;
    }

private:
    termios saved_{};
    bool started_{false};
    bool reporting_{false};
    bool device_attributes_seen_{false};
    std::string input_;

    static void modifiers(Event& e, int m) {
        m = m > 0 ? m - 1 : 0;
        e.shift = m & 1;
        e.alt = m & 2;
        e.ctrl = m & 4;
    }

    static void key_code(Event& e, int code) {
        switch (code) {
        case 13: e.code = Event::enter; break;
        case 27: e.code = Event::escape; break;
        case 9: e.code = Event::tab; break;
        case 127: case 8: e.code = Event::backspace; break;
        default:
            if (code >= 32 && code < 57344) {
                e.code = Event::character;
                e.ch = static_cast<char32_t>(code);
            } else {
                e.code = Event::other;          // modifier keys and other keys without a character
            }
        }
    }

    // One control sequence: ESC [ parameters final.
    void sequence(std::string_view body, char final, std::vector<Event>& events) {
        const bool query{!body.empty() && body[0] == '?'};
        const bool sgr_mouse{!body.empty() && body[0] == '<'};
        if (query || sgr_mouse)
            body.remove_prefix(1);

        // Parameters separated by ';', each with sub-parameters separated by ':'.
        int p[4][3]{};
        int n_p{0};
        {
            int field{0}, sub{0};
            bool any{false};
            for (char c : body) {
                if (c >= '0' && c <= '9') {
                    if (field < 4 && sub < 3)
                        p[field][sub] = p[field][sub] * 10 + (c - '0');
                    any = true;
                } else if (c == ';') {
                    ++field;
                    sub = 0;
                } else if (c == ':') {
                    ++sub;
                }
            }
            n_p = any ? std::min(field + 1, 4) : 0;
        }

        if (query) {
            if (final == 'u')
                key_releases = true;
            else if (final == 'c')
                device_attributes_seen_ = true;
            return;
        }

        Event e;
        if (sgr_mouse && (final == 'M' || final == 'm')) {
            e.type = Event::mouse;
            const int b{p[0][0]};
            e.x = p[1][0] - 1;
            e.y = p[2][0] - 1;
            e.motion = b & 32;
            e.action = final == 'M' ? Event::press : Event::release;
            if (b & 64)
                e.button = (b & 1) ? Event::wheel_down : Event::wheel_up;
            else
                e.button = (b & 3) == 0 ? Event::left_button : (b & 3) == 1 ? Event::middle_button
                         : (b & 3) == 2 ? Event::right_button : Event::no_button;
            events.push_back(e);
            return;
        }

        const int action{n_p >= 2 ? p[1][1] : 0};
        e.action = action == 2 ? Event::repeat : action == 3 ? Event::release : Event::press;
        if (n_p >= 2)
            modifiers(e, p[1][0]);

        switch (final) {
        case 'u':
            key_code(e, p[0][0]);
            e.base = e.ch;
            if (n_p >= 3 && p[2][0] >= 32) {            // the text that the key produces
                e.code = Event::character;
                e.ch = static_cast<char32_t>(p[2][0]);
            }
            break;
        case 'A': e.code = Event::up; break;
        case 'B': e.code = Event::down; break;
        case 'C': e.code = Event::right; break;
        case 'D': e.code = Event::left; break;
        case 'H': e.code = Event::home; break;
        case 'F': e.code = Event::end; break;
        case 'Z': e.code = Event::tab; e.shift = true; break;
        case '~':
            switch (p[0][0]) {
            case 1: case 7: e.code = Event::home; break;
            case 4: case 8: e.code = Event::end; break;
            case 3: e.code = Event::del; break;
            case 5: e.code = Event::page_up; break;
            case 6: e.code = Event::page_down; break;
            default: return;
            }
            break;
        default: return;
        }
        events.push_back(e);
    }

    void parse(std::vector<Event>& events) {
        std::size_t i{0};
        const std::size_t n{input_.size()};
        while (i < n) {
            const unsigned char c{static_cast<unsigned char>(input_[i])};
            Event e;

            if (c == 0x1b) {
                if (i + 1 >= n) {                       // a single ESC at the end: the key
                    e.code = Event::escape;
                    events.push_back(e);
                    ++i;
                    break;
                }
                const char next{input_[i + 1]};
                if (next == '[' || next == 'O') {
                    std::size_t j{i + 2};
                    while (j < n && !(input_[j] >= 0x40 && input_[j] <= 0x7e))
                        ++j;
                    if (j >= n)
                        break;                          // incomplete, wait for the rest
                    sequence(std::string_view{input_}.substr(i + 2, j - i - 2), input_[j], events);
                    i = j + 1;
                    continue;
                }
                e.alt = true;                           // ESC + key
                ++i;
                continue;
            }

            if (c == '\r' || c == '\n') {
                e.code = Event::enter;
            } else if (c == '\t') {
                e.code = Event::tab;
            } else if (c == 0x7f || c == 0x08) {
                e.code = Event::backspace;
            } else if (c < 0x20) {
                e.code = Event::character;
                e.ch = e.base = static_cast<char32_t>(c + 0x60);    // ctrl-c arrives as 3
                e.ctrl = true;
            } else if (c < 0x80) {
                e.code = Event::character;
                e.ch = c;
                e.base = c >= 'A' && c <= 'Z' ? static_cast<char32_t>(c + 32) : static_cast<char32_t>(c);
            } else {
                // A character of several bytes.
                const int length{c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1};
                if (i + static_cast<std::size_t>(length) > n)
                    break;
                char32_t ch{static_cast<char32_t>(length == 4 ? c & 0x07 : length == 3 ? c & 0x0f : length == 2 ? c & 0x1f : c)};
                for (int k{1}; k < length; ++k)
                    ch = (ch << 6) | (static_cast<unsigned char>(input_[i + static_cast<std::size_t>(k)]) & 0x3f);
                e.code = Event::character;
                e.ch = e.base = ch;
                i += static_cast<std::size_t>(length) - 1;
            }
            events.push_back(e);
            ++i;
        }
        input_.erase(0, i);
    }
};

// ---------------------------------------------------------------------------

struct Cell {
    char32_t ch{U' '};
    Rgb fg{200, 200, 200};
    Rgb bg{};
    bool has_bg{false};
    bool bold{false};
    bool operator==(const Cell&) const = default;
};

class Canvas {
public:
    int w{0}, h{0};

    void resize(int width, int height) {
        w = width;
        h = height;
        cells_.assign(static_cast<std::size_t>(w * h), Cell{});
        shown_.clear();                                 // everything is written again
    }

    void clear() { std::fill(cells_.begin(), cells_.end(), Cell{}); }

    Cell* at(int x, int y) {
        return x >= 0 && y >= 0 && x < w && y < h ? &cells_[static_cast<std::size_t>(y * w + x)] : nullptr;
    }

    void set(int x, int y, char32_t ch, Rgb fg, bool bold = false) {
        if (Cell* c{at(x, y)}) {
            c->ch = ch;
            c->fg = fg;
            c->bold = bold;
        }
    }

    void set_bg(int x, int y, Rgb bg) {
        if (Cell* c{at(x, y)}) {
            c->bg = bg;
            c->has_bg = true;
        }
    }

    void fill(int x, int y, int width, int height, Rgb bg) {
        for (int row{y}; row < y + height; ++row)
            for (int col{x}; col < x + width; ++col)
                if (Cell* c{at(col, row)}) {
                    *c = Cell{};
                    c->bg = bg;
                    c->has_bg = true;
                }
    }

    // Writes UTF-8 text and returns the column after it. At most max_width cells.
    int text(int x, int y, std::string_view utf8, Rgb fg, bool bold = false, int max_width = 1 << 20) {
        std::size_t i{0};
        const int limit{max_width == (1 << 20) ? w : std::min(w, x + max_width)};
        while (i < utf8.size()) {
            const unsigned char c{static_cast<unsigned char>(utf8[i])};
            const int length{c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc0 ? 2 : 1};
            char32_t ch{static_cast<char32_t>(length == 4 ? c & 0x07 : length == 3 ? c & 0x0f : length == 2 ? c & 0x1f : c)};
            for (int k{1}; k < length && i + static_cast<std::size_t>(k) < utf8.size(); ++k)
                ch = (ch << 6) | (static_cast<unsigned char>(utf8[i + static_cast<std::size_t>(k)]) & 0x3f);
            i += static_cast<std::size_t>(length);
            if (x < limit)
                set(x, y, ch, fg, bold);
            ++x;
        }
        return std::min(x, limit);
    }

    static int width_of(std::string_view utf8) {
        int n{0};
        for (char c : utf8)
            n += (static_cast<unsigned char>(c) & 0xc0) != 0x80;
        return n;
    }

    // A frame with round corners and a title in its upper edge.
    void box(int x, int y, int width, int height, std::string_view title, Rgb edge, Rgb title_color) {
        if (width < 2 || height < 2)
            return;
        for (int col{x + 1}; col < x + width - 1; ++col) {
            set(col, y, U'─', edge);
            set(col, y + height - 1, U'─', edge);
        }
        for (int row{y + 1}; row < y + height - 1; ++row) {
            set(x, row, U'│', edge);
            set(x + width - 1, row, U'│', edge);
        }
        set(x, y, U'╭', edge);
        set(x + width - 1, y, U'╮', edge);
        set(x, y + height - 1, U'╰', edge);
        set(x + width - 1, y + height - 1, U'╯', edge);
        if (!title.empty() && width > 6) {
            set(x + 2, y, U' ', edge);
            const int end{text(x + 3, y, title, title_color, true, width - 6)};
            set(end, y, U' ', edge);
        }
    }

    // The escape sequences that turn the screen into this canvas.
    std::string render(bool truecolor) {
        std::string out{"\x1b[?2026h"};                 // the terminal shows the frame at once
        const bool all{shown_.size() != cells_.size()};
        for (int y{0}; y < h; ++y) {
            const auto row{cells_.begin() + y * w};
            if (!all && std::equal(row, row + w, shown_.begin() + y * w))
                continue;
            out += "\x1b[" + std::to_string(y + 1) + ";1H\x1b[0m";
            Cell pen{};
            bool pen_set{false};
            for (int x{0}; x < w; ++x) {
                const Cell& c{row[x]};
                if (!pen_set || c.fg != pen.fg || c.bg != pen.bg || c.has_bg != pen.has_bg || c.bold != pen.bold) {
                    out += "\x1b[0";
                    if (c.bold)
                        out += ";1";
                    color(out, c.fg, true, truecolor);
                    if (c.has_bg)
                        color(out, c.bg, false, truecolor);
                    out += 'm';
                    pen = c;
                    pen_set = true;
                }
                utf8(out, c.ch);
            }
        }
        out += "\x1b[0m\x1b[?2026l";
        shown_ = cells_;
        return out;
    }

private:
    std::vector<Cell> cells_, shown_;

    static void color(std::string& out, Rgb c, bool foreground, bool truecolor) {
        if (truecolor) {
            out += foreground ? ";38;2;" : ";48;2;";
            out += std::to_string(c.r) + ';' + std::to_string(c.g) + ';' + std::to_string(c.b);
        } else {
            // The 6 x 6 x 6 cube of the 256 colors.
            const auto level = [](uint8_t v) { return v < 48 ? 0 : v < 115 ? 1 : (v - 35) / 40; };
            out += foreground ? ";38;5;" : ";48;5;";
            out += std::to_string(16 + 36 * level(c.r) + 6 * level(c.g) + level(c.b));
        }
    }

    static void utf8(std::string& out, char32_t ch) {
        if (ch < 0x80) {
            out += static_cast<char>(ch);
        } else if (ch < 0x800) {
            out += static_cast<char>(0xc0 | (ch >> 6));
            out += static_cast<char>(0x80 | (ch & 0x3f));
        } else if (ch < 0x10000) {
            out += static_cast<char>(0xe0 | (ch >> 12));
            out += static_cast<char>(0x80 | ((ch >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (ch & 0x3f));
        } else {
            out += static_cast<char>(0xf0 | (ch >> 18));
            out += static_cast<char>(0x80 | ((ch >> 12) & 0x3f));
            out += static_cast<char>(0x80 | ((ch >> 6) & 0x3f));
            out += static_cast<char>(0x80 | (ch & 0x3f));
        }
    }
};

}   // namespace term

#endif
