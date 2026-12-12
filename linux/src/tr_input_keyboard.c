#include "tr_input_wayland_internal.h"

/*
 * US/evdev XKB keymap (xkb_keycode = evdev_keycode + 8),
 * uploaded via memfd_create on virtual keyboard creation.
 */
static const char k_us_evdev_keymap[] =
"xkb_keymap {\n"
"xkb_keycodes \"evdev+aliases(qwerty)\" {\n"
"    minimum = 8;\n"
"    maximum = 255;\n"
"    <ESC>  = 9;\n"
"    <AE01> = 10; <AE02> = 11; <AE03> = 12; <AE04> = 13; <AE05> = 14;\n"
"    <AE06> = 15; <AE07> = 16; <AE08> = 17; <AE09> = 18; <AE10> = 19;\n"
"    <AE11> = 20; <AE12> = 21; <BKSP> = 22; <TAB>  = 23;\n"
"    <AD01> = 24; <AD02> = 25; <AD03> = 26; <AD04> = 27; <AD05> = 28;\n"
"    <AD06> = 29; <AD07> = 30; <AD08> = 31; <AD09> = 32; <AD10> = 33;\n"
"    <AD11> = 34; <AD12> = 35; <RTRN> = 36; <LCTL> = 37;\n"
"    <AC01> = 38; <AC02> = 39; <AC03> = 40; <AC04> = 41; <AC05> = 42;\n"
"    <AC06> = 43; <AC07> = 44; <AC08> = 45; <AC09> = 46; <AC10> = 47;\n"
"    <AC11> = 48; <TLDE> = 49; <LFSH> = 50; <BKSL> = 51;\n"
"    <AB01> = 52; <AB02> = 53; <AB03> = 54; <AB04> = 55; <AB05> = 56;\n"
"    <AB06> = 57; <AB07> = 58; <AB08> = 59; <AB09> = 60; <AB10> = 61;\n"
"    <RTSH> = 62; <KPMU> = 63; <LALT> = 64; <SPCE> = 65; <CAPS> = 66;\n"
"    <FK01> = 67; <FK02> = 68; <FK03> = 69; <FK04> = 70; <FK05> = 71;\n"
"    <FK06> = 72; <FK07> = 73; <FK08> = 74; <FK09> = 75; <FK10> = 76;\n"
"    <NMLK> = 77; <SCLK> = 78;\n"
"    <KP7>  = 79; <KP8>  = 80; <KP9>  = 81; <KPSU> = 82;\n"
"    <KP4>  = 83; <KP5>  = 84; <KP6>  = 85; <KPAD> = 86;\n"
"    <KP1>  = 87; <KP2>  = 88; <KP3>  = 89; <KP0>  = 90; <KPDL> = 91;\n"
"    <LSGT> = 94; <FK11> = 95; <FK12> = 96;\n"
"    <KPEN> = 104; <RCTL> = 105; <KPDV> = 106; <PRSC> = 107; <RALT> = 108;\n"
"    <HOME> = 110; <UP>   = 111; <PGUP> = 112; <LEFT> = 113; <RGHT> = 114;\n"
"    <END>  = 115; <DOWN> = 116; <PGDN> = 117; <INS>  = 118; <DELE> = 119;\n"
"    <MUTE> = 121; <VOL-> = 122; <VOL+> = 123; <KPEQ> = 125; <PAUS> = 127;\n"
"    <KPCO> = 129;\n"
"    <LWIN> = 133; <RWIN> = 134; <COMP> = 135;\n"
"    <FK13> = 191; <FK14> = 192; <FK15> = 193; <FK16> = 194;\n"
"    <FK17> = 195; <FK18> = 196; <FK19> = 197; <FK20> = 198;\n"
"    <FK21> = 199; <FK22> = 200; <FK23> = 201; <FK24> = 202;\n"
"};\n"
"xkb_types \"complete\" {\n"
"    virtual_modifiers NumLock,Alt,Super;\n"
"    type \"ONE_LEVEL\" {\n"
"        modifiers= none;\n"
"        level_name[Level1]= \"Any\";\n"
"    };\n"
"    type \"TWO_LEVEL\" {\n"
"        modifiers= Shift;\n"
"        map[Shift]= Level2;\n"
"        level_name[Level1]= \"Base\";\n"
"        level_name[Level2]= \"Shift\";\n"
"    };\n"
"    type \"ALPHABETIC\" {\n"
"        modifiers= Shift+Lock;\n"
"        map[Shift]= Level2;\n"
"        map[Lock]= Level2;\n"
"        level_name[Level1]= \"Base\";\n"
"        level_name[Level2]= \"Caps\";\n"
"    };\n"
"    type \"KEYPAD\" {\n"
"        modifiers= Shift+NumLock;\n"
"        map[Shift]= Level2;\n"
"        map[NumLock]= Level2;\n"
"        level_name[Level1]= \"Base\";\n"
"        level_name[Level2]= \"Number\";\n"
"    };\n"
"};\n"
"xkb_compatibility \"complete\" {\n"
"    virtual_modifiers NumLock,Alt,Super;\n"
"    interpret Shift_L+AnyOf(all) { action= SetMods(modifiers=Shift); };\n"
"    interpret Shift_R+AnyOf(all) { action= SetMods(modifiers=Shift); };\n"
"    interpret Control_L+AnyOf(all) { action= SetMods(modifiers=Control); };\n"
"    interpret Control_R+AnyOf(all) { action= SetMods(modifiers=Control); };\n"
"    interpret Alt_L+AnyOf(all) { action= SetMods(modifiers=Mod1); };\n"
"    interpret Alt_R+AnyOf(all) { action= SetMods(modifiers=Mod1); };\n"
"    interpret Super_L+AnyOf(all) { action= SetMods(modifiers=Mod4); };\n"
"    interpret Super_R+AnyOf(all) { action= SetMods(modifiers=Mod4); };\n"
"    interpret Caps_Lock+AnyOf(all) { action= LockMods(modifiers=Lock); };\n"
"    interpret Num_Lock+AnyOf(all) { action= LockMods(modifiers=Mod2); };\n"
"};\n"
"xkb_symbols \"pc+us+inet(evdev)\" {\n"
"    name[group1]=\"English (US)\";\n"
"    key <ESC>  { [ Escape ] };\n"
"    key <AE01> { [ 1, exclam ] };\n"
"    key <AE02> { [ 2, at ] };\n"
"    key <AE03> { [ 3, numbersign ] };\n"
"    key <AE04> { [ 4, dollar ] };\n"
"    key <AE05> { [ 5, percent ] };\n"
"    key <AE06> { [ 6, asciicircum ] };\n"
"    key <AE07> { [ 7, ampersand ] };\n"
"    key <AE08> { [ 8, asterisk ] };\n"
"    key <AE09> { [ 9, parenleft ] };\n"
"    key <AE10> { [ 0, parenright ] };\n"
"    key <AE11> { [ minus, underscore ] };\n"
"    key <AE12> { [ equal, plus ] };\n"
"    key <BKSP> { [ BackSpace ] };\n"
"    key <TAB>  { [ Tab, ISO_Left_Tab ] };\n"
"    key <AD01> { [ q, Q ] };\n"
"    key <AD02> { [ w, W ] };\n"
"    key <AD03> { [ e, E ] };\n"
"    key <AD04> { [ r, R ] };\n"
"    key <AD05> { [ t, T ] };\n"
"    key <AD06> { [ y, Y ] };\n"
"    key <AD07> { [ u, U ] };\n"
"    key <AD08> { [ i, I ] };\n"
"    key <AD09> { [ o, O ] };\n"
"    key <AD10> { [ p, P ] };\n"
"    key <AD11> { [ bracketleft, braceleft ] };\n"
"    key <AD12> { [ bracketright, braceright ] };\n"
"    key <RTRN> { [ Return ] };\n"
"    key <LCTL> { [ Control_L ] };\n"
"    key <AC01> { [ a, A ] };\n"
"    key <AC02> { [ s, S ] };\n"
"    key <AC03> { [ d, D ] };\n"
"    key <AC04> { [ f, F ] };\n"
"    key <AC05> { [ g, G ] };\n"
"    key <AC06> { [ h, H ] };\n"
"    key <AC07> { [ j, J ] };\n"
"    key <AC08> { [ k, K ] };\n"
"    key <AC09> { [ l, L ] };\n"
"    key <AC10> { [ semicolon, colon ] };\n"
"    key <AC11> { [ apostrophe, quotedbl ] };\n"
"    key <TLDE> { [ grave, asciitilde ] };\n"
"    key <LFSH> { [ Shift_L ] };\n"
"    key <BKSL> { [ backslash, bar ] };\n"
"    key <AB01> { [ z, Z ] };\n"
"    key <AB02> { [ x, X ] };\n"
"    key <AB03> { [ c, C ] };\n"
"    key <AB04> { [ v, V ] };\n"
"    key <AB05> { [ b, B ] };\n"
"    key <AB06> { [ n, N ] };\n"
"    key <AB07> { [ m, M ] };\n"
"    key <AB08> { [ comma, less ] };\n"
"    key <AB09> { [ period, greater ] };\n"
"    key <AB10> { [ slash, question ] };\n"
"    key <RTSH> { [ Shift_R ] };\n"
"    key <KPMU> { [ KP_Multiply ] };\n"
"    key <LALT> { [ Alt_L ] };\n"
"    key <SPCE> { [ space ] };\n"
"    key <CAPS> { [ Caps_Lock ] };\n"
"    key <FK01> { [ F1 ] }; key <FK02> { [ F2 ] }; key <FK03> { [ F3 ] };\n"
"    key <FK04> { [ F4 ] }; key <FK05> { [ F5 ] }; key <FK06> { [ F6 ] };\n"
"    key <FK07> { [ F7 ] }; key <FK08> { [ F8 ] }; key <FK09> { [ F9 ] };\n"
"    key <FK10> { [ F10 ] }; key <FK11> { [ F11 ] }; key <FK12> { [ F12 ] };\n"
"    key <FK13> { [ F13 ] }; key <FK14> { [ F14 ] }; key <FK15> { [ F15 ] };\n"
"    key <FK16> { [ F16 ] }; key <FK17> { [ F17 ] }; key <FK18> { [ F18 ] };\n"
"    key <FK19> { [ F19 ] }; key <FK20> { [ F20 ] }; key <FK21> { [ F21 ] };\n"
"    key <FK22> { [ F22 ] }; key <FK23> { [ F23 ] }; key <FK24> { [ F24 ] };\n"
"    key <NMLK> { [ Num_Lock ] };\n"
"    key <SCLK> { [ Scroll_Lock ] };\n"
"    key <KP7>  { type=\"KEYPAD\", [ KP_Home, KP_7 ] };\n"
"    key <KP8>  { type=\"KEYPAD\", [ KP_Up, KP_8 ] };\n"
"    key <KP9>  { type=\"KEYPAD\", [ KP_Prior, KP_9 ] };\n"
"    key <KPSU> { [ KP_Subtract ] };\n"
"    key <KP4>  { type=\"KEYPAD\", [ KP_Left, KP_4 ] };\n"
"    key <KP5>  { type=\"KEYPAD\", [ KP_Begin, KP_5 ] };\n"
"    key <KP6>  { type=\"KEYPAD\", [ KP_Right, KP_6 ] };\n"
"    key <KPAD> { [ KP_Add ] };\n"
"    key <KP1>  { type=\"KEYPAD\", [ KP_End, KP_1 ] };\n"
"    key <KP2>  { type=\"KEYPAD\", [ KP_Down, KP_2 ] };\n"
"    key <KP3>  { type=\"KEYPAD\", [ KP_Next, KP_3 ] };\n"
"    key <KP0>  { type=\"KEYPAD\", [ KP_Insert, KP_0 ] };\n"
"    key <KPDL> { type=\"KEYPAD\", [ KP_Delete, KP_Decimal ] };\n"
"    key <LSGT> { [ less, greater ] };\n"
"    key <KPEN> { [ KP_Enter ] };\n"
"    key <RCTL> { [ Control_R ] };\n"
"    key <KPDV> { [ KP_Divide ] };\n"
"    key <PRSC> { [ Print ] };\n"
"    key <RALT> { [ Alt_R ] };\n"
"    key <HOME> { [ Home ] };\n"
"    key <UP>   { [ Up ] };\n"
"    key <PGUP> { [ Prior ] };\n"
"    key <LEFT> { [ Left ] };\n"
"    key <RGHT> { [ Right ] };\n"
"    key <END>  { [ End ] };\n"
"    key <DOWN> { [ Down ] };\n"
"    key <PGDN> { [ Next ] };\n"
"    key <INS>  { [ Insert ] };\n"
"    key <DELE> { [ Delete ] };\n"
"    key <MUTE> { [ XF86AudioMute ] };\n"
"    key <VOL-> { [ XF86AudioLowerVolume ] };\n"
"    key <VOL+> { [ XF86AudioRaiseVolume ] };\n"
"    key <KPEQ> { [ KP_Equal ] };\n"
"    key <PAUS> { [ Pause ] };\n"
"    key <KPCO> { [ KP_Separator ] };\n"
"    key <LWIN> { [ Super_L ] };\n"
"    key <RWIN> { [ Super_R ] };\n"
"    key <COMP> { [ Menu ] };\n"
"    modifier_map Shift   { <LFSH>, <RTSH> };\n"
"    modifier_map Lock    { <CAPS> };\n"
"    modifier_map Control { <LCTL>, <RCTL> };\n"
"    modifier_map Mod1    { <LALT>, <RALT> };\n"
"    modifier_map Mod2    { <NMLK> };\n"
"    modifier_map Mod4    { <LWIN>, <RWIN> };\n"
"};\n"
"};\n";

bool tr_input_key_bitset_get(const uint64_t bits[4], uint32_t keycode) {
    if (keycode >= 256) {
        return false;
    }
    return (bits[keycode >> 6] & (1ULL << (keycode & 63u))) != 0;
}

void tr_input_key_bitset_set(uint64_t bits[4], uint32_t keycode, bool down) {
    if (keycode >= 256) {
        return;
    }
    uint64_t mask = 1ULL << (keycode & 63u);
    if (down) {
        bits[keycode >> 6] |= mask;
    } else {
        bits[keycode >> 6] &= ~mask;
    }
}

static uint32_t dom_code_to_evdev(const char *code) {
    if (!code || !code[0]) {
        return 0;
    }

    /* Fast path: KeyA..KeyZ */
    if (strncmp(code, "Key", 3) == 0 && code[3] >= 'A' && code[3] <= 'Z' && code[4] == '\0') {
        static const uint16_t k_letters[26] = {
            30, 48, 46, 32, 18, 33, 34, 35, 23, 36, 37, 38, 50,
            49, 24, 25, 16, 19, 31, 20, 22, 47, 17, 45, 21, 44,
        };
        return k_letters[code[3] - 'A'];
    }

    /* Fast path: Digit0..Digit9 */
    if (strncmp(code, "Digit", 5) == 0 && code[5] >= '0' && code[5] <= '9' && code[6] == '\0') {
        return code[5] == '0' ? 11u : (uint32_t)(2 + (code[5] - '1'));
    }

    /* Fast path: Numpad0..Numpad9 */
    if (strncmp(code, "Numpad", 6) == 0 && code[6] >= '0' && code[6] <= '9' && code[7] == '\0') {
        static const uint16_t k_numpad[10] = {
            82, 79, 80, 81, 75, 76, 77, 71, 72, 73,
        };
        return k_numpad[code[6] - '0'];
    }

    /* Fast path: F1..F24 */
    if (code[0] == 'F' && code[1] >= '1' && code[1] <= '9') {
        int n = 0;
        if (code[2] == '\0') {
            n = code[1] - '0';
        } else if (code[2] >= '0' && code[2] <= '9' && code[3] == '\0') {
            n = (code[1] - '0') * 10 + (code[2] - '0');
        }
        if (n >= 1 && n <= 24) {
            static const uint16_t k_fkeys[24] = {
                59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 87, 88,
                183, 184, 185, 186, 187, 188, 189, 190, 191, 192, 193, 194,
            };
            return k_fkeys[n - 1];
        }
    }

    static const struct {
        const char *name;
        uint16_t keycode;
    } k_table[] = {
        {"Escape",            1},
        {"Minus",             12},
        {"Equal",             13},
        {"Backspace",         14},
        {"Tab",               15},
        {"BracketLeft",       26},
        {"BracketRight",      27},
        {"Enter",             28},
        {"ControlLeft",       29},
        {"Semicolon",         39},
        {"Quote",             40},
        {"Backquote",         41},
        {"ShiftLeft",         42},
        {"Backslash",         43},
        {"IntlHash",          43},
        {"Comma",             51},
        {"Period",            52},
        {"Slash",             53},
        {"ShiftRight",        54},
        {"NumpadMultiply",    55},
        {"AltLeft",           56},
        {"Space",             57},
        {"CapsLock",          58},
        {"NumLock",           69},
        {"ScrollLock",        70},
        {"NumpadSubtract",    74},
        {"NumpadAdd",         78},
        {"NumpadDecimal",     83},
        {"IntlBackslash",     86},
        {"IntlRo",            89},
        {"NumpadEnter",       96},
        {"ControlRight",      97},
        {"NumpadDivide",      98},
        {"PrintScreen",       99},
        {"AltRight",          100},
        {"Home",              102},
        {"ArrowUp",           103},
        {"PageUp",            104},
        {"ArrowLeft",         105},
        {"ArrowRight",        106},
        {"End",               107},
        {"ArrowDown",         108},
        {"PageDown",          109},
        {"Insert",            110},
        {"Delete",            111},
        {"AudioVolumeMute",   113},
        {"AudioVolumeDown",   114},
        {"AudioVolumeUp",     115},
        {"NumpadEqual",       117},
        {"Pause",             119},
        {"NumpadComma",       121},
        {"IntlYen",           124},
        {"MetaLeft",          125},
        {"MetaRight",         126},
        {"ContextMenu",       127},
        {"MediaTrackNext",    163},
        {"MediaPlayPause",    164},
        {"MediaTrackPrevious",165},
        {"MediaStop",         166},
    };

    for (size_t i = 0; i < sizeof(k_table) / sizeof(k_table[0]); ++i) {
        if (strcmp(code, k_table[i].name) == 0) {
            return k_table[i].keycode;
        }
    }
    return 0;
}

static bool is_modifier_keycode(uint32_t keycode) {
    return keycode == TR_KEY_LEFTSHIFT || keycode == TR_KEY_RIGHTSHIFT ||
           keycode == TR_KEY_LEFTCTRL  || keycode == TR_KEY_RIGHTCTRL  ||
           keycode == TR_KEY_LEFTALT   || keycode == TR_KEY_RIGHTALT   ||
           keycode == TR_KEY_LEFTMETA  || keycode == TR_KEY_RIGHTMETA;
}

static uint32_t compute_mods_depressed(const struct tr_input *in, uint8_t hint_mods,
                                       uint32_t event_keycode, bool down) {
    uint32_t m = 0;
    if (tr_input_key_bitset_get(in->pressed_keys, TR_KEY_LEFTSHIFT) ||
        tr_input_key_bitset_get(in->pressed_keys, TR_KEY_RIGHTSHIFT)) {
        m |= TR_XKB_MOD_SHIFT;
    }
    if (tr_input_key_bitset_get(in->pressed_keys, TR_KEY_LEFTCTRL) ||
        tr_input_key_bitset_get(in->pressed_keys, TR_KEY_RIGHTCTRL)) {
        m |= TR_XKB_MOD_CTRL;
    }
    if (tr_input_key_bitset_get(in->pressed_keys, TR_KEY_LEFTALT) ||
        tr_input_key_bitset_get(in->pressed_keys, TR_KEY_RIGHTALT)) {
        m |= TR_XKB_MOD_MOD1;
    }
    if (tr_input_key_bitset_get(in->pressed_keys, TR_KEY_LEFTMETA) ||
        tr_input_key_bitset_get(in->pressed_keys, TR_KEY_RIGHTMETA)) {
        m |= TR_XKB_MOD_MOD4;
    }

    /* Merge browser modifier hints for non-modifier key events */
    if (!is_modifier_keycode(event_keycode) || down) {
        if (hint_mods & TR_MOD_SHIFT) m |= TR_XKB_MOD_SHIFT;
        if (hint_mods & TR_MOD_CTRL)  m |= TR_XKB_MOD_CTRL;
        if (hint_mods & TR_MOD_ALT)   m |= TR_XKB_MOD_MOD1;
        if (hint_mods & TR_MOD_META)  m |= TR_XKB_MOD_MOD4;
    }
    return m;
}

int tr_input_upload_xkb_keymap(struct zwp_virtual_keyboard_v1 *vkbd) {
    const size_t size = sizeof(k_us_evdev_keymap); /* includes trailing NUL */
    int fd = memfd_create("tailremote-xkb-keymap", MFD_CLOEXEC);
    if (fd < 0) {
        return -1;
    }

    const char *p = k_us_evdev_keymap;
    size_t remaining = size;
    while (remaining > 0) {
        ssize_t n = write(fd, p, remaining);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            close(fd);
            return -1;
        }
        p += (size_t)n;
        remaining -= (size_t)n;
    }

    if (lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return -1;
    }

    zwp_virtual_keyboard_v1_keymap(vkbd, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                   fd, (uint32_t)size);
    close(fd);
    return 0;
}

void tr_input_key(tr_input_t *in, const char *dom_code, bool down, uint8_t mods) {
    if (!in || !dom_code) {
        return;
    }

    const uint32_t keycode = dom_code_to_evdev(dom_code);
    if (keycode == 0) {
        return;
    }

    pthread_mutex_lock(&in->lock);
    if (in->vkbd && in->display) {
        const uint32_t ts = tr_input_now_ms();
        tr_input_key_bitset_set(in->pressed_keys, keycode, down);

        if (down && keycode == TR_KEY_CAPSLOCK) {
            in->mods_locked ^= TR_XKB_MOD_LOCK;
        } else if (down && keycode == TR_KEY_NUMLOCK) {
            in->mods_locked ^= TR_XKB_MOD_MOD2;
        }

        const uint32_t new_depressed = compute_mods_depressed(in, mods, keycode, down);
        const bool is_mod = is_modifier_keycode(keycode);

        if (!is_mod && new_depressed != in->mods_depressed) {
            in->mods_depressed = new_depressed;
            zwp_virtual_keyboard_v1_modifiers(in->vkbd, in->mods_depressed, 0u,
                                              in->mods_locked, 0u);
        }

        zwp_virtual_keyboard_v1_key(
            in->vkbd,
            ts,
            keycode,
            down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);

        if (is_mod || keycode == TR_KEY_CAPSLOCK || keycode == TR_KEY_NUMLOCK) {
            in->mods_depressed = new_depressed;
            zwp_virtual_keyboard_v1_modifiers(in->vkbd, in->mods_depressed, 0u,
                                              in->mods_locked, 0u);
        }

        wl_display_flush(in->display);
    }
    pthread_mutex_unlock(&in->lock);
}

