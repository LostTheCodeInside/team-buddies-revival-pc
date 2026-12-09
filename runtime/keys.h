// keys.h - the keys and controller buttons the player can put on the PlayStation's buttons (teambuddies.ini,
// the launcher's Buttons tab), shared by the game and the launcher (no other dependencies). Keys are named as the ini
// writes them; each has its SDL keycode (Linux, macOS) and its Windows virtual-key code. Letters, digits and signs
// follow the keyboard's layout on both systems: "Z" is the key that types a Z.
#pragma once

// what a key or a controller button can do: the pad's buttons, then fast-forward (held)
enum BindAction { BA_UP, BA_DOWN, BA_LEFT, BA_RIGHT, BA_CROSS, BA_CIRCLE, BA_SQUARE, BA_TRIANGLE, BA_L1, BA_R1, BA_L2,
                  BA_R2, BA_START, BA_SELECT, BA_L3, BA_R3, BA_FAST, BA_COUNT };
const int BIND_KEYS = 2; // keys per action

struct BindActionInfo {
    const char* ini;      // key_<ini> / pad_<ini>
    const wchar_t* name;  // the PlayStation button
    const wchar_t* does;  // what it does in a battle, for the launcher
};
inline const BindActionInfo& bind_action(int a) {
    static const BindActionInfo k[BA_COUNT] = {
        {"up", L"Up", L"Move up"}, {"down", L"Down", L"Move down"}, {"left", L"Left", L"Move left"},
        {"right", L"Right", L"Move right"}, {"cross", L"Cross", L"Jump"}, {"circle", L"Circle", L"Action, taunt"},
        {"square", L"Square", L"Fire, pick up"}, {"triangle", L"Triangle", L"Next buddy"},
        {"l1", L"L1", L"Give orders"}, {"r1", L"R1", L"Lock on"}, {"l2", L"L2", L"Build"},
        {"r2", L"R2", L"Binoculars"}, {"start", L"Start", L"Pause"}, {"select", L"Select", L"Rotate view"},
        {"l3", L"L3", L"L3"}, {"r3", L"R3", L"R3"}, {"fast_forward", L"Fast-forward", L"Fast-forward"}};
    return k[a];
}

struct KeyInfo {
    const char* name;  // in the ini and the launcher
    const char* cap;   // on the in-game key cap (button prompts): at most 5 letters
    unsigned sdl;      // SDL_Keycode
    unsigned short vk; // Windows virtual-key code
};
const unsigned SDLK_SC = 0x40000000u; // SDL keycodes of keys without a character: their scancode with this bit
const unsigned MOUSE_KEY = 0x7E000000u; // in place of an SDL keycode: a mouse button (SDL's 1-5) or the wheel (6-8)
inline constexpr KeyInfo k_keys[] = {
    {"A", "A", 'a', 'A'}, {"B", "B", 'b', 'B'}, {"C", "C", 'c', 'C'}, {"D", "D", 'd', 'D'}, {"E", "E", 'e', 'E'},
    {"F", "F", 'f', 'F'}, {"G", "G", 'g', 'G'}, {"H", "H", 'h', 'H'}, {"I", "I", 'i', 'I'}, {"J", "J", 'j', 'J'},
    {"K", "K", 'k', 'K'}, {"L", "L", 'l', 'L'}, {"M", "M", 'm', 'M'}, {"N", "N", 'n', 'N'}, {"O", "O", 'o', 'O'},
    {"P", "P", 'p', 'P'}, {"Q", "Q", 'q', 'Q'}, {"R", "R", 'r', 'R'}, {"S", "S", 's', 'S'}, {"T", "T", 't', 'T'},
    {"U", "U", 'u', 'U'}, {"V", "V", 'v', 'V'}, {"W", "W", 'w', 'W'}, {"X", "X", 'x', 'X'}, {"Y", "Y", 'y', 'Y'},
    {"Z", "Z", 'z', 'Z'},
    {"0", "0", '0', '0'}, {"1", "1", '1', '1'}, {"2", "2", '2', '2'}, {"3", "3", '3', '3'}, {"4", "4", '4', '4'},
    {"5", "5", '5', '5'}, {"6", "6", '6', '6'}, {"7", "7", '7', '7'}, {"8", "8", '8', '8'}, {"9", "9", '9', '9'},
    {"Up", "UP", SDLK_SC | 82, 0x26}, {"Down", "DOWN", SDLK_SC | 81, 0x28}, {"Left", "LEFT", SDLK_SC | 80, 0x25},
    {"Right", "RIGHT", SDLK_SC | 79, 0x27},
    {"Enter", "ENTER", 0x0D, 0x0D}, {"Space", "SPACE", ' ', 0x20}, {"Backspace", "BKSP", 0x08, 0x08},
    {"Tab", "TAB", 0x09, 0x09},
    {"Left Shift", "SHIFT", SDLK_SC | 225, 0xA0}, {"Right Shift", "SHIFT", SDLK_SC | 229, 0xA1},
    {"Left Ctrl", "CTRL", SDLK_SC | 224, 0xA2}, {"Right Ctrl", "CTRL", SDLK_SC | 228, 0xA3},
    {"Left Alt", "ALT", SDLK_SC | 226, 0xA4}, {"Right Alt", "ALT", SDLK_SC | 230, 0xA5},
    {"Insert", "INS", SDLK_SC | 73, 0x2D}, {"Delete", "DEL", 0x7F, 0x2E}, {"Home", "HOME", SDLK_SC | 74, 0x24},
    {"End", "END", SDLK_SC | 77, 0x23}, {"Page Up", "PGUP", SDLK_SC | 75, 0x21},
    {"Page Down", "PGDN", SDLK_SC | 78, 0x22},
    {"Num 0", "0", SDLK_SC | 98, 0x60}, {"Num 1", "1", SDLK_SC | 89, 0x61}, {"Num 2", "2", SDLK_SC | 90, 0x62},
    {"Num 3", "3", SDLK_SC | 91, 0x63}, {"Num 4", "4", SDLK_SC | 92, 0x64}, {"Num 5", "5", SDLK_SC | 93, 0x65},
    {"Num 6", "6", SDLK_SC | 94, 0x66}, {"Num 7", "7", SDLK_SC | 95, 0x67}, {"Num 8", "8", SDLK_SC | 96, 0x68},
    {"Num 9", "9", SDLK_SC | 97, 0x69}, {"Num +", "+", SDLK_SC | 87, 0x6B}, {"Num -", "-", SDLK_SC | 86, 0x6D},
    {"Num *", "*", SDLK_SC | 85, 0x6A}, {"Num /", "/", SDLK_SC | 84, 0x6F}, {"Num .", ".", SDLK_SC | 99, 0x6E},
    {"Comma", ",", ',', 0xBC}, {"Period", ".", '.', 0xBE}, {"Slash", "/", '/', 0xBF}, {"Semicolon", ";", ';', 0xBA},
    {"Quote", "'", '\'', 0xDE}, {"Left Bracket", "[", '[', 0xDB}, {"Right Bracket", "]", ']', 0xDD},
    {"Minus", "-", '-', 0xBD}, {"Equals", "=", '=', 0xBB}, {"Backquote", "`", '`', 0xC0},
    {"Backslash", "\\", '\\', 0xDC}, {"Caps Lock", "CAPS", SDLK_SC | 57, 0x14}, {"Pause", "PAUSE", SDLK_SC | 72, 0x13},
    {"Menu", "MENU", SDLK_SC | 101, 0x5D}, {"Scroll Lock", "SCRL", SDLK_SC | 71, 0x91},
    {"Num Lock", "NUM", SDLK_SC | 83, 0x90}, {"Print Screen", "PRTSC", SDLK_SC | 70, 0x2C},
    {"Escape", "ESC", 0x1B, 0x1B},
    {"Mouse Left", "LMB", MOUSE_KEY | 1, 0x01}, {"Mouse Middle", "MMB", MOUSE_KEY | 2, 0x04},
    {"Mouse Right", "RMB", MOUSE_KEY | 3, 0x02}, {"Mouse 4", "MB4", MOUSE_KEY | 4, 0x05},
    {"Mouse 5", "MB5", MOUSE_KEY | 5, 0x06}, {"Wheel", "WHEEL", MOUSE_KEY | 6, 0},
    {"Wheel Up", "WHLUP", MOUSE_KEY | 7, 0}, {"Wheel Down", "WHLDN", MOUSE_KEY | 8, 0}};
const int KEY_COUNT = (int)(sizeof k_keys / sizeof k_keys[0]);
inline const KeyInfo& key_info(int k) { return k_keys[k]; }
// the key named s (any case), -1 if none
inline int key_by_name(const char* s) {
    for (int k = 0; k < KEY_COUNT; k++) {
        const char* a = key_info(k).name;
        const char* b = s;
        while (*a && *b && (*a | 32) == (*b | 32)) a++, b++;
        if (!*a && !*b) return k;
    }
    return -1;
}
// the mouse: 1-5 its buttons (SDL's numbers: left, middle, right, back, forward), 6 the wheel either way, 7 up,
// 8 down; 0 for a key
inline int key_mouse(int k) {
    return k >= 0 && k < KEY_COUNT && (key_info(k).sdl & 0xFF000000u) == MOUSE_KEY ? (int)(key_info(k).sdl & 0xFF) : 0;
}
inline int key_by_mouse(int m) { // m as key_mouse gives it, -1 if none
    for (int k = 0; k < KEY_COUNT; k++)
        if (key_mouse(k) == m) return k;
    return -1;
}
inline int key_by_sdl(unsigned code) {
    for (int k = 0; k < KEY_COUNT; k++)
        if (key_info(k).sdl == code) return k;
    return -1;
}
inline int key_by_vk(unsigned vk) {
    for (int k = 0; k < KEY_COUNT; k++)
        if (key_info(k).vk == vk && !key_mouse(k)) return k;
    return -1;
}

// controller buttons (SDL_GamepadButton numbers), then the two triggers
enum PadInput { PI_SOUTH, PI_EAST, PI_WEST, PI_NORTH, PI_BACK, PI_GUIDE, PI_START, PI_LEFT_STICK, PI_RIGHT_STICK,
                PI_LEFT_SHOULDER, PI_RIGHT_SHOULDER, PI_DPAD_UP, PI_DPAD_DOWN, PI_DPAD_LEFT, PI_DPAD_RIGHT,
                PI_BUTTONS, PI_LEFT_TRIGGER = PI_BUTTONS, PI_RIGHT_TRIGGER, PI_COUNT };
struct PadInfo {
    const char* ini;
    const wchar_t* name; // PlayStation / Xbox, for the launcher
};
inline const PadInfo& pad_info(int p) {
    static const PadInfo t[PI_COUNT] = {
        {"south", L"Cross / A"}, {"east", L"Circle / B"}, {"west", L"Square / X"}, {"north", L"Triangle / Y"},
        {"back", L"Select / View"}, {"guide", L"PS / Guide"}, {"start", L"Start / Menu"}, {"left_stick", L"L3 / LS"},
        {"right_stick", L"R3 / RS"}, {"left_shoulder", L"L1 / LB"}, {"right_shoulder", L"R1 / RB"},
        {"dpad_up", L"D-pad up"}, {"dpad_down", L"D-pad down"}, {"dpad_left", L"D-pad left"},
        {"dpad_right", L"D-pad right"}, {"left_trigger", L"L2 / LT"}, {"right_trigger", L"R2 / RT"}};
    return t[p];
}

// the keys of each action: Modern (the defaults: WASD and the mouse, as PC games have them) and Classic (the keys the
// game had first, close to the pad's layout); the controller's buttons are the same for both
inline void bind_keys_preset(int (&keys)[BA_COUNT][BIND_KEYS], bool classic) {
    static const char* const modern[BA_COUNT][BIND_KEYS] = {
        {"W", "Up"}, {"S", "Down"}, {"A", "Left"}, {"D", "Right"}, {"Space", nullptr}, {"E", nullptr},
        {"F", "Mouse Left"}, {"Q", "Wheel"}, {"R", "Mouse Middle"}, {"Left Shift", "Mouse Right"}, {"B", "Mouse 4"},
        {"V", "Mouse 5"}, {"Escape", "Enter"}, {"C", nullptr}, {nullptr, nullptr}, {nullptr, nullptr}, {"Tab", nullptr}};
    static const char* const old[BA_COUNT][BIND_KEYS] = {
        {"Up", nullptr}, {"Down", nullptr}, {"Left", nullptr}, {"Right", nullptr}, {"Z", nullptr}, {"X", nullptr},
        {"A", nullptr}, {"S", nullptr}, {"Q", nullptr}, {"W", nullptr}, {"E", nullptr}, {"R", nullptr},
        {"Enter", nullptr}, {"Backspace", "Right Shift"}, {nullptr, nullptr}, {nullptr, nullptr}, {"Tab", nullptr}};
    const auto& k = classic ? old : modern;
    for (int a = 0; a < BA_COUNT; a++)
        for (int i = 0; i < BIND_KEYS; i++) keys[a][i] = k[a][i] ? key_by_name(k[a][i]) : -1;
}

// the defaults: the Modern keys and the controller buttons the game has always used
inline void bind_defaults(int (&keys)[BA_COUNT][BIND_KEYS], int (&pad)[BA_COUNT]) {
    static const int p[BA_COUNT] = {PI_DPAD_UP, PI_DPAD_DOWN, PI_DPAD_LEFT, PI_DPAD_RIGHT, PI_SOUTH, PI_EAST, PI_WEST,
                                    PI_NORTH, PI_LEFT_SHOULDER, PI_RIGHT_SHOULDER, PI_LEFT_TRIGGER, PI_RIGHT_TRIGGER,
                                    PI_START, PI_BACK, PI_LEFT_STICK, PI_RIGHT_STICK, -1};
    bind_keys_preset(keys, false);
    for (int a = 0; a < BA_COUNT; a++) pad[a] = p[a];
}
